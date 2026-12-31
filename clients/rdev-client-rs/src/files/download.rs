use anyhow::{anyhow, Result};
use sha2::{Digest, Sha256};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{Arc, LazyLock, Mutex},
    time::Instant,
};
use tokio::{
    fs::File,
    io::{AsyncReadExt, AsyncSeekExt},
    sync::mpsc,
};

use crate::{
    file_rtc::FileRtcManager,
    protocol::{Message, MessageType, BIN_FILE_DOWNLOAD_CHUNK, BIN_FILE_TRANSFER_END},
    session::OutboundEvent,
};

use super::util::{metadata_version, send_transfer_error, system_time_rfc3339, to_hex};
use super::{DownloadHandle, FileManager, FINGERPRINT_TTL, MAX_TRANSFER_SIZE};

#[derive(Clone, Debug)]
pub(super) struct DownloadFingerprint {
    size: u64,
    version: String,
    sha256: String,
    at: Instant,
}

impl FileManager {
    pub async fn download_start(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let task_id = msg.task_id.clone();
        if task_id.is_empty() || msg.path.is_empty() {
            return;
        }
        self.cancel(&task_id).await;
        let path = msg.path.clone();
        let rtc = if msg.rtc_type == "offer" {
            self.rtc()
        } else {
            None
        };
        let task = if let Some(rtc) = rtc.as_ref() {
            match rtc.start(msg.clone(), outbound.clone()) {
                Ok(task) => Some(task),
                Err(err) => {
                    send_transfer_error(&outbound, &task_id, Path::new(&path), err).await;
                    return;
                }
            }
        } else {
            None
        };
        let (start, started) = tokio::sync::oneshot::channel();
        let files = self.clone();
        let id = task_id.clone();
        let output = outbound.clone();
        let generation = Arc::new(());
        let current = generation.clone();
        let handle = tokio::spawn(async move {
            let _ = started.await;
            if let (Some(rtc), Some(task)) = (rtc, task) {
                download_rtc_wait(msg, output, rtc, task).await;
            } else {
                download_task(msg, output, None).await;
            }
            let mut downloads = files.downloads.lock().unwrap();
            if downloads
                .get(&id)
                .is_some_and(|entry| Arc::ptr_eq(&entry.generation, &current))
            {
                downloads.remove(&id);
            }
        });
        self.downloads.lock().unwrap().insert(
            task_id,
            DownloadHandle {
                handle,
                outbound,
                path,
                generation,
            },
        );
        let _ = start.send(());
    }
}

pub(super) static DOWNLOAD_FINGERPRINTS: LazyLock<Mutex<HashMap<PathBuf, DownloadFingerprint>>> =
    LazyLock::new(|| Mutex::new(HashMap::new()));

async fn hash_open_file(file: &mut File) -> Result<String> {
    let saved = file.seek(std::io::SeekFrom::Current(0)).await?;
    file.seek(std::io::SeekFrom::Start(0)).await?;
    let mut hash = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    loop {
        let n = file.read(&mut buffer).await?;
        if n == 0 {
            break;
        }
        hash.update(&buffer[..n]);
    }
    file.seek(std::io::SeekFrom::Start(saved)).await?;
    Ok(to_hex(&hash.finalize()))
}

pub(super) async fn download_fingerprint(
    path: &Path,
    file: &mut File,
    meta: &std::fs::Metadata,
) -> Result<String> {
    let version = metadata_version(meta);
    let cache = &*DOWNLOAD_FINGERPRINTS;
    if let Some(cached) = cache.lock().unwrap().get(path) {
        if cached.size == meta.len()
            && cached.version == version
            && cached.at.elapsed() < FINGERPRINT_TTL
        {
            return Ok(cached.sha256.clone());
        }
    }
    let sha256 = hash_open_file(file).await?;
    let after = file.metadata().await?;
    if metadata_version(&after) != version {
        return Err(anyhow!("download source changed while hashing"));
    }
    {
        let mut entries = cache.lock().unwrap();
        entries.retain(|_, value| value.at.elapsed() < FINGERPRINT_TTL);
        while entries.len() >= 64 {
            let oldest = entries
                .iter()
                .min_by_key(|(_, value)| value.at)
                .map(|(path, _)| path.clone());
            if let Some(path) = oldest {
                entries.remove(&path);
            } else {
                break;
            }
        }
        entries.insert(
            path.to_path_buf(),
            DownloadFingerprint {
                size: meta.len(),
                version,
                sha256: sha256.clone(),
                at: Instant::now(),
            },
        );
    }
    Ok(sha256)
}

pub(super) async fn download_task(
    msg: Message,
    outbound: mpsc::Sender<OutboundEvent>,
    rtc: Option<FileRtcManager>,
) {
    download_task_inner(msg, outbound, rtc, None).await;
}

async fn download_task_inner(
    msg: Message,
    outbound: mpsc::Sender<OutboundEvent>,
    rtc: Option<FileRtcManager>,
    mut range_events: Option<&mut mpsc::Receiver<crate::file_rtc::FileRtcEvent>>,
) {
    let task_id = msg.task_id.clone();
    let path = PathBuf::from(&msg.path);
    let result = async {
        let mut file = File::open(&path).await?;
        let meta = file.metadata().await?;
        if meta.is_dir() {
            return Err(anyhow!("cannot download directory"));
        }
        let size = i64::try_from(meta.len()).map_err(|_| anyhow!("file is too large"))?;
        if msg.length < 0 || (msg.length > 0 && (msg.offset < 0 || msg.offset > size)) {
            return Err(anyhow!("invalid download range"));
        }
        let source_sha256 = download_fingerprint(&path, &mut file, &meta).await?;
        if !msg.sha256.is_empty() && msg.sha256 != source_sha256 {
            return Err(anyhow!("download source SHA-256 changed"));
        }
        if msg.length > MAX_TRANSFER_SIZE {
            return Err(anyhow!("download range too large"));
        }
        let mut offset = msg.offset.clamp(0, size);
        let length = if msg.length > 0 {
            (size - offset).min(msg.length)
        } else {
            size - offset
        };
        let mut segment_end = offset + length;
        file.seek(std::io::SeekFrom::Start(offset as u64)).await?;
        outbound
            .send(OutboundEvent::Message(Message {
                ty: Some(MessageType::FileDownloadStart),
                task_id: task_id.clone(),
                path: path.to_string_lossy().to_string(),
                name: path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("download")
                    .to_string(),
                size: meta.len() as i64,
                offset,
                length,
                mod_time: system_time_rfc3339(meta.modified().ok()),
                sha256: source_sha256.clone(),
                ..Default::default()
            }))
            .await
            .map_err(|_| anyhow!("transfer transport closed"))?;
        let mut buf = vec![0u8; crate::file_rtc::FILE_RTC_MAX_PAYLOAD];
        loop {
            let remaining = if msg.length > 0 {
                segment_end - offset
            } else {
                buf.len() as i64
            };
            if remaining == 0 {
                if offset < size && range_events.is_some() {
                    let current = file.metadata().await?;
                    if metadata_version(&current) != metadata_version(&meta) {
                        DOWNLOAD_FINGERPRINTS.lock().unwrap().remove(&path);
                        return Err(anyhow!("download source changed during transfer"));
                    }
                    let rtc = rtc.as_ref().ok_or_else(|| anyhow!("missing range RTC"))?;
                    // Arm before publishing the boundary, so an immediate ACK
                    // is accepted. The transport rejects ACKs at all other times.
                    rtc.wait_for_range_ack(&task_id, offset)?;
                    rtc.send_end(&task_id, offset).await?;
                    wait_download_range_ack(range_events.as_deref_mut().unwrap(), rtc, &task_id)
                        .await?;
                    segment_end = offset + (size - offset).min(msg.length);
                    continue;
                }
                break;
            }
            let capacity = buf.len().min(remaining as usize);
            let n = file.read(&mut buf[..capacity]).await?;
            if n == 0 {
                if msg.length > 0 && offset != segment_end {
                    return Err(anyhow!("file changed during range download"));
                }
                break;
            }
            if let Some(rtc) = rtc.as_ref() {
                rtc.send_offset(&task_id, BIN_FILE_DOWNLOAD_CHUNK, offset, &buf[..n])
                    .await?;
            } else {
                outbound
                    .send(OutboundEvent::BinaryOffset {
                        typ: BIN_FILE_DOWNLOAD_CHUNK,
                        id: task_id.clone(),
                        offset,
                        payload: buf[..n].to_vec(),
                    })
                    .await
                    .map_err(|_| anyhow!("transfer transport closed"))?;
            }
            offset += n as i64;
        }
        let current = file.metadata().await?;
        if metadata_version(&current) != metadata_version(&meta) {
            DOWNLOAD_FINGERPRINTS.lock().unwrap().remove(&path);
            return Err(anyhow!("download source changed during transfer"));
        }
        if let Some(rtc) = rtc.as_ref() {
            rtc.send_end(&task_id, offset).await?;
            rtc.drain(&task_id).await?;
            rtc.completed(&task_id);
        } else {
            outbound
                .send(OutboundEvent::BinaryOffset {
                    typ: BIN_FILE_TRANSFER_END,
                    id: task_id.clone(),
                    offset,
                    payload: Vec::new(),
                })
                .await
                .map_err(|_| anyhow!("transfer transport closed"))?;
        }
        outbound
            .send(OutboundEvent::Message(Message {
                ty: Some(MessageType::FileTransferEnd),
                task_id: task_id.clone(),
                path: path.to_string_lossy().to_string(),
                size: meta.len() as i64,
                offset,
                success: true,
                sha256: source_sha256,
                ..Default::default()
            }))
            .await
            .ok();
        Ok::<_, anyhow::Error>(())
    }
    .await;
    if let Err(err) = result {
        if let Some(rtc) = rtc {
            rtc.remove(&task_id);
        }
        send_transfer_error(&outbound, &task_id, &path, err).await;
    }
}

async fn wait_download_range_ack(
    events: &mut mpsc::Receiver<crate::file_rtc::FileRtcEvent>,
    rtc: &FileRtcManager,
    task_id: &str,
) -> Result<()> {
    let mut closed = rtc.cancellation(task_id)?;
    tokio::select! {
        biased;
        _ = closed.wait_for(|closed| *closed) => Err(anyhow!("file RTC closed")),
        event = events.recv() => {
            event.ok_or_else(|| anyhow!("file RTC closed"))?;
            // The session already checked exact framing, offset, and ACK phase.
            rtc.resume_range(task_id)
        }
    }
}

async fn download_rtc_wait(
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
    let id = msg.task_id.clone();
    if crate::file_rtc::range_ack_enabled(&msg) {
        let operation = async {
            if open.await.is_ok() {
                download_task_inner(msg, outbound, Some(rtc.clone()), Some(&mut events)).await;
            } else {
                rtc.remove(&id);
            }
        };
        tokio::select! {
            biased;
            _ = closed.wait_for(|closed| *closed) => {},
            _ = operation => {},
        }
        return;
    }
    let operation = async {
        if open.await.is_ok() {
            download_task(msg, outbound, Some(rtc.clone())).await;
        } else {
            rtc.remove(&id);
        }
    };
    tokio::select! {
        biased;
        _ = closed.wait_for(|closed| *closed) => {},
        _ = operation => {},
        // Download peers may not submit upload frames.
        _ = events.recv() => { rtc.remove(&id); }
    }
}
