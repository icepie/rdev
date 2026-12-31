use anyhow::{anyhow, Result};
use sha2::{Digest, Sha256};
use std::{path::Path, time::SystemTime};
use tokio::{fs::File, io::AsyncReadExt, sync::mpsc};

use crate::{
    protocol::{Message, MessageType},
    session::OutboundEvent,
};

#[cfg(unix)]
pub(super) fn metadata_version(meta: &std::fs::Metadata) -> String {
    use std::os::unix::fs::MetadataExt;
    format!(
        "{}:{}:{}:{}:{}:{}",
        meta.dev(),
        meta.ino(),
        meta.ctime(),
        meta.ctime_nsec(),
        meta.len(),
        meta.mtime_nsec()
    )
}

// Non-Unix std metadata has no portable inode or change-time API; use size and
// modification time as the strongest stable version information available.
#[cfg(not(unix))]
pub(super) fn metadata_version(meta: &std::fs::Metadata) -> String {
    format!("{}:{:?}", meta.len(), meta.modified().ok())
}

pub(super) fn to_hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

pub(super) fn validate_hash(value: &str) -> Result<String> {
    if value.len() != 64
        || !value
            .bytes()
            .all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase())
    {
        return Err(anyhow!(
            "sha256 must be 64 lowercase hexadecimal characters"
        ));
    }
    Ok(value.to_owned())
}

pub(super) async fn hash_file(path: &Path) -> Result<String> {
    let mut file = File::open(path).await?;
    let mut hash = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    loop {
        let n = file.read(&mut buffer).await?;
        if n == 0 {
            break;
        }
        hash.update(&buffer[..n]);
    }
    Ok(to_hex(&hash.finalize()))
}

pub(super) async fn hash_prefix(path: &Path, length: i64) -> Result<String> {
    let mut file = File::open(path).await?;
    let mut remaining = u64::try_from(length).map_err(|_| anyhow!("invalid prefix length"))?;
    let mut hash = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    while remaining > 0 {
        let capacity = buffer.len().min(remaining as usize);
        let n = file.read(&mut buffer[..capacity]).await?;
        if n == 0 {
            return Err(anyhow!("partial file shorter than resume offset"));
        }
        hash.update(&buffer[..n]);
        remaining -= n as u64;
    }
    Ok(to_hex(&hash.finalize()))
}

pub(super) fn system_time_rfc3339(time: Option<SystemTime>) -> String {
    time.and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok())
        .and_then(|d| chrono::DateTime::from_timestamp(d.as_secs() as i64, d.subsec_nanos()))
        .map(|dt| dt.to_rfc3339())
        .unwrap_or_default()
}

pub(super) async fn send_transfer_error(
    outbound: &mpsc::Sender<OutboundEvent>,
    task_id: &str,
    path: &Path,
    err: anyhow::Error,
) {
    let _ = outbound
        .send(OutboundEvent::Message(Message {
            ty: Some(MessageType::FileTransferError),
            task_id: task_id.to_string(),
            path: path.to_string_lossy().to_string(),
            error: err.to_string(),
            ..Default::default()
        }))
        .await;
}
