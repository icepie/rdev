#[cfg(test)]
mod concurrency_tests;
mod download;
mod ops;
#[cfg(test)]
mod tests;
mod upload;
mod util;

use anyhow::{anyhow, Result};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicU64, AtomicU8, Ordering},
        Arc, Mutex, OnceLock,
    },
    time::{Duration, Instant, SystemTime},
};
use tokio::{fs::File, sync::mpsc, task::JoinHandle};

use crate::{protocol::FileEntry, session::OutboundEvent};
use util::send_transfer_error;

#[derive(Debug)]
struct UploadState {
    path: PathBuf,
    part_path: PathBuf,
    meta_path: PathBuf,
    file: File,
    size: i64,
    offset: i64,
    sha256: String,
}

const UPLOAD_ACTIVE: u8 = 0;
const UPLOAD_CANCELED: u8 = 1;
const UPLOAD_COMMITTING: u8 = 2;
const UPLOAD_FINISHED: u8 = 3;

#[derive(Debug)]
struct UploadTask {
    io: tokio::sync::Mutex<Option<UploadState>>,
    phase: AtomicU8,
    target: OnceLock<PathBuf>,
    rtc_closed: Option<tokio::sync::watch::Receiver<bool>>,
}

impl UploadTask {
    fn check_active(&self) -> Result<()> {
        if self.phase.load(Ordering::Acquire) != UPLOAD_ACTIVE
            || self
                .rtc_closed
                .as_ref()
                .is_some_and(|closed| *closed.borrow())
        {
            return Err(anyhow!("upload canceled"));
        }
        Ok(())
    }

    fn cancel(&self) {
        // A rename already committed to its destination wins over cancellation.
        let _ = self.phase.compare_exchange(
            UPLOAD_ACTIVE,
            UPLOAD_CANCELED,
            Ordering::AcqRel,
            Ordering::Acquire,
        );
    }
}

#[derive(Default)]
struct UploadRegistry {
    tasks: HashMap<String, Arc<UploadTask>>,
    targets: HashMap<PathBuf, Arc<UploadTask>>,
}

#[cfg(test)]
#[derive(Default)]
struct UploadPause {
    entered: tokio::sync::Notify,
    resume: tokio::sync::Notify,
}

#[cfg(test)]
type UploadPauseConfig = Option<(String, bool, Arc<UploadPause>)>;

const MAX_TRANSFER_SIZE: i64 = 8 * 1024 * 1024 * 1024;
const MAX_CHUNK_SIZE: usize = 16 * 1024 * 1024;
const FINGERPRINT_TTL: Duration = Duration::from_secs(30);

#[derive(Clone)]
pub struct FileManager {
    uploads: Arc<Mutex<UploadRegistry>>,
    #[cfg(test)]
    upload_pause: Arc<Mutex<UploadPauseConfig>>,
    downloads: Arc<Mutex<HashMap<String, DownloadHandle>>>,
    listings: Arc<Mutex<HashMap<PathBuf, DirectorySnapshot>>>,
    listing_generation: Arc<AtomicU64>,
    rtc: Arc<Mutex<Option<crate::file_rtc::FileRtcManager>>>,
}

struct DirectorySnapshot {
    entries: Arc<Vec<FileEntry>>,
    modified: Option<SystemTime>,
    at: Instant,
    bytes: usize,
}
const DIRECTORY_CACHE_BYTES: usize = 32 * 1024 * 1024;
const DIRECTORY_CACHE_TTL: Duration = Duration::from_secs(10);

#[derive(Debug)]
struct DownloadHandle {
    handle: JoinHandle<()>,
    outbound: mpsc::Sender<OutboundEvent>,
    path: String,
    generation: Arc<()>,
}

impl Default for FileManager {
    fn default() -> Self {
        Self::new()
    }
}

impl FileManager {
    fn invalidate_listings(&self) {
        let mut cache = self.listings.lock().unwrap();
        self.listing_generation.fetch_add(1, Ordering::Relaxed);
        cache.clear();
    }

    pub fn new() -> Self {
        Self {
            uploads: Arc::new(Mutex::new(UploadRegistry::default())),
            #[cfg(test)]
            upload_pause: Arc::new(Mutex::new(None)),
            downloads: Arc::new(Mutex::new(HashMap::new())),
            listings: Arc::new(Mutex::new(HashMap::new())),
            listing_generation: Arc::new(AtomicU64::new(0)),
            rtc: Arc::new(Mutex::new(None)),
        }
    }
    pub fn attach_rtc(&self, rtc: crate::file_rtc::FileRtcManager) {
        *self.rtc.lock().unwrap() = Some(rtc);
    }
    fn rtc(&self) -> Option<crate::file_rtc::FileRtcManager> {
        self.rtc.lock().unwrap().clone()
    }

    pub async fn cancel(&self, task_id: &str) {
        if task_id.is_empty() {
            return;
        }
        if let Some(rtc) = self.rtc() {
            rtc.remove(task_id);
        }
        if let Some(upload) = self.upload_task(task_id) {
            self.stop_upload(task_id, &upload).await;
        }
        let download = self.downloads.lock().unwrap().remove(task_id);
        if let Some(download) = download {
            download.handle.abort();
            send_transfer_error(
                &download.outbound,
                task_id,
                Path::new(&download.path),
                anyhow!("transfer canceled"),
            )
            .await;
        }
    }

    pub async fn close_all(&self) {
        if let Some(rtc) = self.rtc() {
            rtc.close_all();
        }
        let uploads: Vec<_> = {
            let registry = self.uploads.lock().unwrap();
            registry
                .tasks
                .iter()
                .map(|(id, task)| {
                    task.cancel();
                    (id.clone(), task.clone())
                })
                .collect()
        };
        for (id, task) in uploads {
            self.stop_upload(&id, &task).await;
        }
        let downloads: Vec<_> = self
            .downloads
            .lock()
            .unwrap()
            .drain()
            .map(|(_, h)| h)
            .collect();
        for download in downloads {
            download.handle.abort();
        }
    }
}
