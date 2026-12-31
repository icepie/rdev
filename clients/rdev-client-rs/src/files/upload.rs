use anyhow::{anyhow, Result};
use std::{
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicU64, AtomicU8, Ordering},
        Arc, OnceLock,
    },
};
use tokio::{
    fs::{self, OpenOptions},
    io::{AsyncSeekExt, AsyncWriteExt},
    sync::mpsc,
};

use crate::{
    file_rtc::FileRtcManager,
    protocol::{self, Message, MessageType, BIN_FILE_UPLOAD_ACK},
    session::OutboundEvent,
};

use super::ops::default_path;
use super::util::{hash_file, hash_prefix, send_transfer_error, validate_hash};
use super::{
    FileManager, UploadState, UploadTask, MAX_CHUNK_SIZE, MAX_TRANSFER_SIZE, UPLOAD_ACTIVE,
    UPLOAD_COMMITTING, UPLOAD_FINISHED,
};

impl FileManager {
    pub(super) fn upload_task(&self, task_id: &str) -> Option<Arc<UploadTask>> {
        self.uploads.lock().unwrap().tasks.get(task_id).cloned()
    }

    fn release_upload(&self, task_id: &str, task: &Arc<UploadTask>) {
        let mut registry = self.uploads.lock().unwrap();
        if registry
            .tasks
            .get(task_id)
            .is_some_and(|current| Arc::ptr_eq(current, task))
        {
            registry.tasks.remove(task_id);
            if let Some(target) = task.target.get() {
                registry.targets.remove(target);
            }
        }
    }

    pub(super) async fn stop_upload(&self, task_id: &str, task: &Arc<UploadTask>) {
        task.cancel();
        let mut io = task.io.lock().await;
        if let Some(mut state) = io.take() {
            // Cancel also implements pause: preserve all acknowledged bytes.
            let _ = state.file.flush().await;
        }
        self.release_upload(task_id, task);
    }

    #[cfg(test)]
    async fn pause_upload(&self, task_id: &str, finalizing: bool) {
        let pause = self
            .upload_pause
            .lock()
            .unwrap()
            .as_ref()
            .filter(|(id, phase, _)| id == task_id && *phase == finalizing)
            .map(|(_, _, pause)| pause.clone());
        if let Some(pause) = pause {
            pause.entered.notify_one();
            pause.resume.notified().await;
        }
    }

    pub async fn upload_start(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let task_id = msg.task_id.clone();
        if task_id.is_empty() {
            return;
        }
        if msg.rtc_type == "offer" {
            let rtc = self.rtc();
            let result = rtc
                .as_ref()
                .ok_or_else(|| anyhow!("file RTC unavailable"))
                .and_then(|rtc| rtc.start(msg.clone(), outbound.clone()));
            match result {
                Ok(task) => {
                    let files = self.clone();
                    tokio::spawn(async move {
                        files
                            .upload_start_rtc(msg, outbound, rtc.unwrap(), task)
                            .await;
                    });
                }
                Err(err) => {
                    send_transfer_error(&outbound, &task_id, &upload_target(&msg), err).await
                }
            }
            return;
        }
        let path = upload_target(&msg);
        let result = self
            .open_upload(
                &task_id,
                path.clone(),
                msg.size,
                &msg.sha256,
                msg.restart,
                None,
            )
            .await;
        match result {
            Ok((offset, prefix_sha256)) => {
                let _ = outbound
                    .send(OutboundEvent::Message(Message {
                        ty: Some(MessageType::FileUploadReady),
                        task_id,
                        path: path.to_string_lossy().to_string(),
                        offset,
                        size: msg.size,
                        sha256: msg.sha256,
                        prefix_sha256,
                        ..Default::default()
                    }))
                    .await;
            }
            Err(err) => send_transfer_error(&outbound, &task_id, &path, err).await,
        }
    }

    async fn upload_start_rtc(
        &self,
        msg: Message,
        outbound: mpsc::Sender<OutboundEvent>,
        rtc: FileRtcManager,
        task: crate::file_rtc::FileRtcTask,
    ) {
        let crate::file_rtc::FileRtcTask {
            open,
            mut events,
            mut closed,
        } = task;
        let generation = closed.clone();
        let operation = async {
            tokio::select! {
                biased;
                _ = closed.wait_for(|closed| *closed) => return Ok(()),
                result = open => { result.map_err(|_| anyhow!("file RTC negotiation closed"))?; }
            }
            let path = upload_target(&msg);
            let (offset, prefix_sha256) = self
                .open_upload(
                    &msg.task_id,
                    path.clone(),
                    msg.size,
                    &msg.sha256,
                    msg.restart,
                    Some(generation.clone()),
                )
                .await?;
            tokio::select! {
                biased;
                _ = closed.wait_for(|closed| *closed) => return Ok(()),
                _ = outbound.send(OutboundEvent::Message(Message {
                    ty: Some(MessageType::FileUploadReady), task_id: msg.task_id.clone(),
                    path: path.to_string_lossy().to_string(), offset, size: msg.size,
                    sha256: msg.sha256.clone(), prefix_sha256, ..Default::default()
                })) => {}
            }
            loop {
                let event = tokio::select! {
                    biased;
                    _ = closed.wait_for(|closed| *closed) => break,
                    event = events.recv() => match event { Some(event) => event, None => break },
                };
                match event {
                    crate::file_rtc::FileRtcEvent::Binary(raw) => {
                        match protocol::decode_bin_frame_offset(&raw) {
                            Ok((typ, id, at, data))
                                if typ == crate::protocol::BIN_FILE_UPLOAD_CHUNK
                                    && (id.is_empty() || id == msg.task_id) =>
                            {
                                self.upload_chunk_inner(
                                    &msg.task_id,
                                    at,
                                    data,
                                    outbound.clone(),
                                    Some((rtc.clone(), generation.clone())),
                                )
                                .await
                            }
                            _ => {
                                rtc.remove_if_current(&msg.task_id, &generation);
                                break;
                            }
                        }
                    }
                }
            }
            Ok::<_, anyhow::Error>(())
        };
        // Never drop an in-flight filesystem future on RTC cancellation: its
        // task retains destination ownership until all I/O has settled.
        let result = operation.await;
        rtc.remove_if_current(&msg.task_id, &generation);
        if let Some(upload) = self.upload_task(&msg.task_id).filter(|up| {
            up.rtc_closed
                .as_ref()
                .is_some_and(|owner| owner.same_channel(&generation))
        }) {
            self.stop_upload(&msg.task_id, &upload).await;
        }
        if let Err(err) = result {
            send_transfer_error(&outbound, &msg.task_id, &upload_target(&msg), err).await;
        }
    }

    pub async fn upload_chunk(
        &self,
        task_id: &str,
        offset: i64,
        data: Vec<u8>,
        outbound: mpsc::Sender<OutboundEvent>,
    ) {
        self.upload_chunk_inner(task_id, offset, data, outbound, None)
            .await;
    }
    async fn upload_chunk_inner(
        &self,
        task_id: &str,
        offset: i64,
        data: Vec<u8>,
        outbound: mpsc::Sender<OutboundEvent>,
        rtc: Option<(FileRtcManager, tokio::sync::watch::Receiver<bool>)>,
    ) {
        if data.is_empty() || data.len() > MAX_CHUNK_SIZE {
            send_transfer_error(
                &outbound,
                task_id,
                Path::new(""),
                anyhow!("invalid upload chunk size"),
            )
            .await;
            return;
        }
        let Some(task) = self.upload_task(task_id) else {
            send_transfer_error(
                &outbound,
                task_id,
                Path::new(""),
                anyhow!("upload not found"),
            )
            .await;
            return;
        };
        if rtc.as_ref().is_some_and(|(_, generation)| {
            *generation.borrow()
                || !task
                    .rtc_closed
                    .as_ref()
                    .is_some_and(|owner| owner.same_channel(generation))
        }) {
            return;
        }
        let mut io = task.io.lock().await;
        let result = async {
            task.check_active()?;
            let state = io.as_mut().ok_or_else(|| anyhow!("upload not found"))?;
            if offset != state.offset {
                return Err(anyhow!("unexpected offset {offset}, want {}", state.offset));
            }
            let next = state
                .offset
                .checked_add(data.len() as i64)
                .ok_or_else(|| anyhow!("upload size overflow"))?;
            if next > state.size {
                return Err(anyhow!("upload exceeds declared size"));
            }
            state.file.write_all(&data).await?;
            state.offset = next;
            task.check_active()?;
            Ok::<_, anyhow::Error>(next)
        }
        .await;
        let mut failed_path = None;
        if result.is_err() {
            task.cancel();
            if let Some(mut state) = io.take() {
                let _ = state.file.flush().await;
                failed_path = Some(state.path);
            }
            self.release_upload(task_id, &task);
        }
        drop(io);
        match result {
            Ok(next) => {
                if let Some((rtc, generation)) = rtc {
                    if !*generation.borrow() && rtc.acknowledge(task_id, next).is_err() {
                        rtc.remove_if_current(task_id, &generation);
                    }
                } else {
                    let _ = outbound
                        .send(OutboundEvent::BinaryOffset {
                            typ: BIN_FILE_UPLOAD_ACK,
                            id: task_id.to_string(),
                            offset: next,
                            payload: Vec::new(),
                        })
                        .await;
                }
            }
            Err(err) => {
                if let Some((rtc, generation)) = rtc {
                    rtc.remove_if_current(task_id, &generation);
                }
                send_transfer_error(
                    &outbound,
                    task_id,
                    failed_path.as_deref().unwrap_or_else(|| Path::new("")),
                    err,
                )
                .await;
            }
        }
    }

    pub async fn upload_end(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let task_id = msg.task_id.clone();
        let Some(task) = self.upload_task(&task_id) else {
            send_transfer_error(
                &outbound,
                &task_id,
                Path::new(&msg.path),
                anyhow!("upload not found"),
            )
            .await;
            return;
        };
        let mut io = task.io.lock().await;
        let Some(state) = io.take() else {
            drop(io);
            send_transfer_error(
                &outbound,
                &task_id,
                Path::new(&msg.path),
                anyhow!("upload not found"),
            )
            .await;
            return;
        };
        let UploadState {
            mut file,
            path,
            part_path,
            meta_path,
            size,
            offset,
            sha256,
        } = state;
        let result = async {
            // Even on cancellation flush before releasing the target reservation.
            file.flush().await?;
            task.check_active()?;
            file.sync_all().await?;
            drop(file);
            if offset != size {
                return Err(anyhow!("size mismatch: wrote {} of {}", offset, size));
            }
            #[cfg(test)]
            self.pause_upload(&task_id, true).await;
            let actual = hash_file(&part_path).await?;
            task.check_active()?;
            if actual != sha256 {
                let _ = fs::remove_file(&meta_path).await;
                return Err(anyhow!("upload SHA-256 mismatch"));
            }
            // Linearize cancellation against commit without holding any shared
            // lock over rename. Occupancy remains reserved until rename settles.
            task.phase
                .compare_exchange(
                    UPLOAD_ACTIVE,
                    UPLOAD_COMMITTING,
                    Ordering::AcqRel,
                    Ordering::Acquire,
                )
                .map_err(|_| anyhow!("upload canceled"))?;
            fs::rename(&part_path, &path).await?;
            let _ = fs::remove_file(&meta_path).await;
            Ok::<_, anyhow::Error>(())
        }
        .await;
        task.phase.store(UPLOAD_FINISHED, Ordering::Release);
        // Complete only this RTC generation before making the task ID reusable.
        if let (Some(rtc), Some(generation)) = (self.rtc(), task.rtc_closed.as_ref()) {
            if result.is_ok() && !*generation.borrow() {
                rtc.completed(&task_id);
            } else {
                rtc.remove_if_current(&task_id, generation);
            }
        }
        self.release_upload(&task_id, &task);
        drop(io);
        self.invalidate_listings();
        match result {
            Ok(()) => {
                let _ = outbound
                    .send(OutboundEvent::Message(Message {
                        ty: Some(MessageType::FileTransferEnd),
                        task_id,
                        path: path.to_string_lossy().to_string(),
                        size: offset,
                        success: true,
                        sha256,
                        ..Default::default()
                    }))
                    .await;
            }
            Err(err) => send_transfer_error(&outbound, &task_id, &path, err).await,
        }
    }

    pub(super) async fn open_upload(
        &self,
        task_id: &str,
        path: PathBuf,
        size: i64,
        expected_sha256: &str,
        restart: bool,
        rtc_closed: Option<tokio::sync::watch::Receiver<bool>>,
    ) -> Result<(i64, String)> {
        if !(0..=MAX_TRANSFER_SIZE).contains(&size) {
            return Err(anyhow!("invalid upload size"));
        }
        let expected_sha256 = validate_hash(expected_sha256)?;
        let task = Arc::new(UploadTask {
            io: tokio::sync::Mutex::new(None),
            phase: AtomicU8::new(UPLOAD_ACTIVE),
            target: OnceLock::new(),
            rtc_closed,
        });
        task.check_active()?;
        // Reserve the task before the first await so cancel/close_all also see
        // starts still resolving their canonical destination.
        let mut io = task.io.try_lock().expect("new upload has no I/O owner");
        {
            let mut registry = self.uploads.lock().unwrap();
            if registry.tasks.contains_key(task_id) {
                return Err(anyhow!(
                    "upload already active for this task or destination"
                ));
            }
            registry.tasks.insert(task_id.to_string(), task.clone());
        }
        let result = async {
            #[cfg(test)]
            self.pause_upload(task_id, false).await;
            task.check_active()?;
            let absolute = std::path::absolute(&path)?;
            let parent = absolute.parent().ok_or_else(|| anyhow!("missing parent"))?;
            fs::create_dir_all(parent).await?;
            let path = fs::canonicalize(parent).await?.join(
                absolute
                    .file_name()
                    .ok_or_else(|| anyhow!("missing filename"))?,
            );
            let key = if cfg!(windows) {
                PathBuf::from(path.to_string_lossy().to_lowercase())
            } else {
                path.clone()
            };
            {
                let mut registry = self.uploads.lock().unwrap();
                task.check_active()?;
                if registry.targets.contains_key(&key) {
                    return Err(anyhow!(
                        "upload already active for this task or destination"
                    ));
                }
                task.target.set(key.clone()).unwrap();
                registry.targets.insert(key, task.clone());
            }
            let part_path = part_path_for(&path);
            let meta_path = PathBuf::from(format!("{}.meta", part_path.to_string_lossy()));
            let file = OpenOptions::new()
                .create(true)
                .truncate(false)
                .read(true)
                .write(true)
                .open(&part_path)
                .await?;
            // Keep the handle in the task throughout setup and error cleanup.
            *io = Some(UploadState {
                path,
                part_path,
                meta_path,
                file,
                size,
                offset: 0,
                sha256: expected_sha256,
            });
            let state = io.as_mut().unwrap();
            task.check_active()?;
            let mut offset = state.file.metadata().await?.len();
            let binding = match fs::metadata(&state.meta_path).await {
                Ok(meta) if meta.len() <= 4096 => fs::read(&state.meta_path)
                    .await
                    .ok()
                    .and_then(|raw| serde_json::from_slice::<Sidecar>(&raw).ok()),
                _ => None,
            };
            let resume = !restart
                && binding
                    .as_ref()
                    .is_some_and(|b| b.sha256 == state.sha256 && b.size == size)
                && offset <= size as u64;
            if !resume {
                state.file.set_len(0).await?;
                offset = 0;
            }
            write_sidecar(
                &state.meta_path,
                &Sidecar {
                    sha256: state.sha256.clone(),
                    size,
                },
            )
            .await?;
            state.file.seek(std::io::SeekFrom::Start(offset)).await?;
            state.offset = offset as i64;
            let prefix = hash_prefix(&state.part_path, state.offset).await?;
            task.check_active()?;
            Ok((state.offset, prefix))
        }
        .await;
        if result.is_err() {
            task.cancel();
            if let Some(mut state) = io.take() {
                let _ = state.file.flush().await;
            }
            self.release_upload(task_id, &task);
        }
        result
    }
}

#[derive(serde::Serialize, serde::Deserialize)]
pub(super) struct Sidecar {
    pub(super) sha256: String,
    pub(super) size: i64,
}

pub(super) fn part_path_for(path: &Path) -> PathBuf {
    PathBuf::from(format!("{}.rdevpart", path.to_string_lossy()))
}

pub(super) async fn write_sidecar(path: &Path, sidecar: &Sidecar) -> Result<()> {
    static NEXT: AtomicU64 = AtomicU64::new(0);
    let temp = path.with_extension(format!(
        "meta.tmp.{}.{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temp)
        .await?;
    file.write_all(&serde_json::to_vec(sidecar)?).await?;
    file.sync_all().await?;
    drop(file);
    if let Err(error) = fs::rename(&temp, path).await {
        let _ = fs::remove_file(&temp).await;
        return Err(error.into());
    }
    Ok(())
}

pub(super) fn upload_target(msg: &Message) -> PathBuf {
    if !msg.path.is_empty() {
        return PathBuf::from(&msg.path);
    }
    let parent = if msg.parent_path.is_empty() {
        default_path("")
    } else {
        PathBuf::from(&msg.parent_path)
    };
    if msg.name.is_empty() {
        parent
    } else {
        parent.join(Path::new(&msg.name).file_name().unwrap_or_default())
    }
}
