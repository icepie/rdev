use anyhow::{anyhow, Result};
use std::{
    path::{Path, PathBuf},
    sync::{atomic::Ordering, Arc},
    time::Instant,
};
use tokio::{
    fs::{self, OpenOptions},
    sync::mpsc,
};

use crate::{
    protocol::{FileEntry, Message, MessageType},
    session::OutboundEvent,
};

use super::util::system_time_rfc3339;
use super::{DirectorySnapshot, FileManager, DIRECTORY_CACHE_BYTES, DIRECTORY_CACHE_TTL};

impl FileManager {
    pub async fn mutate(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let create = matches!(msg.ty, Some(MessageType::FileCreate));
        let rename = matches!(msg.ty, Some(MessageType::FileRename));
        let result: Result<()> = async {
            if msg.path.trim().is_empty() {
                return Err(anyhow!("path is required"));
            }
            let path = std::path::absolute(&msg.path)?;
            // Canonical parent resolves '..' without following a final symlink.
            let parent = path
                .parent()
                .ok_or_else(|| anyhow!("cannot modify a filesystem root"))?;
            let parent = fs::canonicalize(parent).await?;
            let name = path.file_name().ok_or_else(|| anyhow!("invalid path"))?;
            let path = parent.join(name);
            if create {
                OpenOptions::new()
                    .write(true)
                    .create_new(true)
                    .open(&path)
                    .await?;
            } else if rename {
                if msg.file_path.trim().is_empty() {
                    return Err(anyhow!("destination is required"));
                }
                match fs::symlink_metadata(&msg.file_path).await {
                    Ok(_) => return Err(anyhow!("destination already exists")),
                    Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
                    Err(e) => return Err(e.into()),
                }
                crate::file_rename::no_replace(&path, Path::new(&msg.file_path))?;
            } else {
                let meta = fs::symlink_metadata(&path).await?;
                if meta.is_dir() {
                    if msg.success {
                        fs::remove_dir_all(&path).await?;
                    } else {
                        fs::remove_dir(&path).await?;
                    }
                } else {
                    fs::remove_file(&path).await?;
                }
            }
            Ok(())
        }
        .await;
        self.invalidate_listings();
        let response = Message {
            ty: Some(if create {
                MessageType::FileCreateResult
            } else if rename {
                MessageType::FileRenameResult
            } else {
                MessageType::FileDeleteResult
            }),
            request_id: msg.request_id,
            path: msg.path,
            success: result.is_ok(),
            error: result.err().map(|e| e.to_string()).unwrap_or_default(),
            ..Default::default()
        };
        let _ = outbound.send(OutboundEvent::Message(response)).await;
    }

    pub async fn mkdir(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let result = if msg.path.trim().is_empty() {
            Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "missing directory path",
            ))
        } else {
            fs::create_dir_all(&msg.path).await
        };
        self.invalidate_listings();
        let response = Message {
            ty: Some(MessageType::FileMkdirResult),
            request_id: msg.request_id,
            path: msg.path,
            success: result.is_ok(),
            error: result.err().map(|e| e.to_string()).unwrap_or_default(),
            ..Default::default()
        };
        let _ = outbound.send(OutboundEvent::Message(response)).await;
    }

    pub async fn list(&self, msg: Message, outbound: mpsc::Sender<OutboundEvent>) {
        let request_id = msg.request_id.clone();
        let path = default_path(&msg.path);
        let limit = if msg.size <= 0 {
            200
        } else {
            msg.size.min(2000)
        };
        let offset = msg.offset.max(0);
        let result = self.list_page(&path, offset, limit as usize).await;
        let response = match result {
            Ok((entries, total)) => Message {
                ty: Some(MessageType::FileListResult),
                request_id,
                path: path.to_string_lossy().to_string(),
                parent_path: parent_path(&path).to_string_lossy().to_string(),
                home_path: home_path()
                    .unwrap_or_default()
                    .to_string_lossy()
                    .to_string(),
                truncated: offset + (entries.len() as i64) < total as i64,
                file_entries: entries,
                offset,
                size: limit,
                file_mode: total as i32,
                ..Default::default()
            },
            Err(err) => Message {
                ty: Some(MessageType::FileListResult),
                request_id,
                path: path.to_string_lossy().to_string(),
                error: err.to_string(),
                ..Default::default()
            },
        };
        let _ = outbound.send(OutboundEvent::Message(response)).await;
    }

    pub(super) async fn list_page(
        &self,
        path: &Path,
        offset: i64,
        limit: usize,
    ) -> Result<(Vec<FileEntry>, usize)> {
        let path = fs::canonicalize(path).await?;
        let generation = self.listing_generation.load(Ordering::Relaxed);
        let modified = fs::metadata(&path).await?.modified().ok();
        let cached = {
            let mut cache = self.listings.lock().unwrap();
            cache.retain(|_, entry| entry.at.elapsed() < DIRECTORY_CACHE_TTL);
            if offset > 0 {
                cache
                    .get(&path)
                    .filter(|entry| entry.modified == modified)
                    .map(|entry| entry.entries.clone())
            } else {
                None
            }
        };
        let entries = if let Some(entries) = cached {
            entries
        } else {
            let entries = Arc::new(read_entries(&path).await?);
            let bytes = entries
                .iter()
                .map(|e| {
                    e.name.len()
                        + e.path.len()
                        + e.mod_time.len()
                        + std::mem::size_of::<FileEntry>()
                })
                .sum::<usize>();
            let unchanged = fs::metadata(&path).await?.modified().ok() == modified;
            let mut cache = self.listings.lock().unwrap();
            cache.remove(&path);
            if unchanged
                && generation == self.listing_generation.load(Ordering::Relaxed)
                && bytes <= DIRECTORY_CACHE_BYTES
            {
                while cache.len() >= 8
                    || cache.values().map(|e| e.bytes).sum::<usize>() + bytes
                        > DIRECTORY_CACHE_BYTES
                {
                    let oldest = cache
                        .iter()
                        .min_by_key(|(_, e)| e.at)
                        .map(|(p, _)| p.clone());
                    if let Some(oldest) = oldest {
                        cache.remove(&oldest);
                    } else {
                        break;
                    }
                }
                cache.insert(
                    path,
                    DirectorySnapshot {
                        entries: entries.clone(),
                        modified,
                        at: Instant::now(),
                        bytes,
                    },
                );
            }
            entries
        };
        let start = (offset.max(0) as usize).min(entries.len());
        let end = start.saturating_add(limit).min(entries.len());
        Ok((entries[start..end].to_vec(), entries.len()))
    }
}

async fn read_entries(path: &Path) -> Result<Vec<FileEntry>> {
    let mut read_dir = fs::read_dir(path).await?;
    let mut entries = Vec::new();
    while let Some(ent) = read_dir.next_entry().await? {
        let meta = ent.metadata().await?;
        entries.push(FileEntry {
            name: ent.file_name().to_string_lossy().to_string(),
            path: ent.path().to_string_lossy().to_string(),
            is_dir: meta.is_dir(),
            size: meta.len() as i64,
            mod_time: system_time_rfc3339(meta.modified().ok()),
        });
    }
    entries
        .sort_by_cached_key(|entry| (!entry.is_dir, entry.name.to_lowercase(), entry.name.clone()));
    Ok(entries)
}

pub(super) fn default_path(path: &str) -> PathBuf {
    if !path.is_empty() {
        return PathBuf::from(path);
    }
    home_path().unwrap_or_else(|| std::env::current_dir().unwrap_or_else(|_| PathBuf::from(".")))
}

fn home_path() -> Option<PathBuf> {
    std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(PathBuf::from)
}

fn parent_path(path: &Path) -> PathBuf {
    path.parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| path.to_path_buf())
}
