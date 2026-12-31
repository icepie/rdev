use sha2::{Digest, Sha256};
use std::{future::Future, path::Path, sync::Arc, time::Duration};
use tokio::{
    fs::{self, File},
    sync::mpsc,
};

use crate::{
    protocol::{
        Message, MessageType, BIN_FILE_DOWNLOAD_CHUNK, BIN_FILE_TRANSFER_END, BIN_FILE_UPLOAD_ACK,
    },
    session::OutboundEvent,
};

use super::download::{download_fingerprint, download_task, DOWNLOAD_FINGERPRINTS};
use super::upload::part_path_for;
use super::util::{hash_file, to_hex};
use super::{FileManager, UploadPause};

#[tokio::test]
async fn directory_snapshot_refreshes_and_mutations_invalidate() {
    let dir = tempfile::tempdir().unwrap();
    fs::write(dir.path().join("a"), b"a").await.unwrap();
    fs::write(dir.path().join("b"), b"b").await.unwrap();
    let manager = FileManager::new();
    let (first, total) = manager.list_page(dir.path(), 0, 1).await.unwrap();
    assert_eq!(total, 2);
    assert_eq!(first[0].name, "a");
    let (second, _) = manager.list_page(dir.path(), 1, 1).await.unwrap();
    assert_eq!(second[0].name, "b");
    assert_eq!(manager.listings.lock().unwrap().len(), 1);
    manager.invalidate_listings();
    assert!(manager.listings.lock().unwrap().is_empty());
    fs::write(dir.path().join("c"), b"c").await.unwrap();
    let (_, total) = manager.list_page(dir.path(), 0, 1).await.unwrap();
    assert_eq!(total, 3);
}

#[tokio::test]
async fn only_one_task_can_own_a_destination_and_cancel_releases_it() {
    let manager = FileManager::new();
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("file");
    let (a, b) = tokio::join!(
        manager.open_upload(
            "a",
            target.clone(),
            10,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            None
        ),
        manager.open_upload(
            "b",
            target.clone(),
            10,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            None
        )
    );
    assert_ne!(a.is_ok(), b.is_ok());
    let owner = if a.is_ok() { "a" } else { "b" };
    manager.cancel(owner).await;
    manager
        .open_upload(
            "next",
            target,
            10,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            None,
        )
        .await
        .unwrap();
    manager.close_all().await;
}
#[tokio::test]
async fn canceled_direct_start_does_not_create_partial_file() {
    let manager = FileManager::new();
    let (closed, generation) = tokio::sync::watch::channel(false);
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("canceled");
    closed.send_replace(true);
    let result = manager
        .open_upload(
            "canceled-task",
            target,
            10,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            Some(generation),
        )
        .await;
    assert!(result.is_err());
    assert_eq!(std::fs::read_dir(dir.path()).unwrap().count(), 0);
}

#[tokio::test]
#[cfg(unix)]
async fn directory_alias_cannot_bypass_upload_ownership() {
    let manager = FileManager::new();
    let dir = tempfile::tempdir().unwrap();
    fs::create_dir(dir.path().join("actual")).await.unwrap();
    std::os::unix::fs::symlink(dir.path().join("actual"), dir.path().join("alias")).unwrap();
    manager
        .open_upload(
            "a",
            dir.path().join("actual/file"),
            1,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            None,
        )
        .await
        .unwrap();
    assert!(manager
        .open_upload(
            "b",
            dir.path().join("alias/file"),
            1,
            "0000000000000000000000000000000000000000000000000000000000000000",
            false,
            None
        )
        .await
        .is_err());
    manager.close_all().await;
}
#[test]
fn no_replace_rename_preserves_destination() {
    let dir = tempfile::tempdir().unwrap();
    let a = dir.path().join("a");
    let b = dir.path().join("b");
    std::fs::write(&a, b"source").unwrap();
    std::fs::write(&b, b"keep").unwrap();
    assert!(crate::file_rename::no_replace(&a, &b).is_err());
    assert_eq!(std::fs::read(&b).unwrap(), b"keep");
    std::fs::remove_file(&b).unwrap();
    crate::file_rename::no_replace(&a, &b).unwrap();
    assert!(!a.exists());
    assert_eq!(std::fs::read(&b).unwrap(), b"source");
}

#[tokio::test]
async fn ranged_download_rejects_changed_source_hash() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("changed-range");
    fs::write(&path, b"original").await.unwrap();
    let old_hash = hash_file(&path).await.unwrap();
    fs::write(&path, b"different source").await.unwrap();
    let (tx, mut rx) = mpsc::channel(4);
    download_task(
        Message {
            task_id: "changed-range".into(),
            path: path.to_string_lossy().into_owned(),
            offset: 0,
            length: 4,
            sha256: old_hash,
            ..Default::default()
        },
        tx,
        None,
    )
    .await;
    let Some(OutboundEvent::Message(error)) = rx.recv().await else {
        panic!("missing source-change error")
    };
    assert_eq!(error.ty, Some(MessageType::FileTransferError));
    assert_eq!(error.error, "download source SHA-256 changed");
    assert!(rx.recv().await.is_none());
}

#[tokio::test]
async fn download_fingerprint_cache_is_bounded() {
    let dir = tempfile::tempdir().unwrap();
    for index in 0..70 {
        let path = dir.path().join(format!("fingerprint-{index}"));
        fs::write(&path, [index as u8]).await.unwrap();
        let mut file = File::open(&path).await.unwrap();
        let meta = file.metadata().await.unwrap();
        download_fingerprint(&path, &mut file, &meta).await.unwrap();
    }
    assert!(DOWNLOAD_FINGERPRINTS.lock().unwrap().len() <= 64);
}

#[tokio::test]
async fn ranged_download_bounds_metadata_payload_and_terminal_offset() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("ranges");
    let data = vec![42u8; 40_000];
    fs::write(&path, &data).await.unwrap();
    for (offset, requested, expected) in [(123, 20_000, 20_000), (39_990, 500, 10), (40_000, 1, 0)]
    {
        let (tx, mut rx) = mpsc::channel(16);
        download_task(
            Message {
                task_id: "range".to_owned(),
                path: path.to_string_lossy().into_owned(),
                offset,
                length: requested,
                ..Default::default()
            },
            tx,
            None,
        )
        .await;
        let Some(OutboundEvent::Message(start)) = rx.recv().await else {
            panic!("missing start")
        };
        assert_eq!(start.ty, Some(MessageType::FileDownloadStart));
        assert_eq!(
            (start.size, start.offset, start.length),
            (40_000, offset, expected)
        );
        let mut next = offset;
        let mut received = Vec::new();
        let mut ended = false;
        while let Some(event) = rx.recv().await {
            match event {
                OutboundEvent::BinaryOffset {
                    typ,
                    offset: at,
                    payload,
                    ..
                } => {
                    assert_eq!(at, next);
                    assert!(!ended);
                    if typ == BIN_FILE_DOWNLOAD_CHUNK {
                        next += payload.len() as i64;
                        received.extend(payload);
                    } else {
                        assert_eq!(typ, BIN_FILE_TRANSFER_END);
                        assert!(payload.is_empty());
                        ended = true;
                    }
                }
                OutboundEvent::Message(end) => {
                    assert!(ended);
                    assert_eq!(end.ty, Some(MessageType::FileTransferEnd));
                    assert!(end.success);
                    assert_eq!(end.offset, offset + expected);
                }
                _ => panic!("unexpected transfer event"),
            }
        }
        assert!(ended);
        assert_eq!(
            received,
            data[offset as usize..(offset + expected) as usize]
        );
    }
}

#[tokio::test]
async fn invalid_download_ranges_never_emit_data() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("ranges");
    fs::write(&path, b"abc").await.unwrap();
    for (offset, length) in [(-1, 1), (4, 1), (0, -1)] {
        let (tx, mut rx) = mpsc::channel(4);
        download_task(
            Message {
                task_id: "range".to_owned(),
                path: path.to_string_lossy().into_owned(),
                offset,
                length,
                ..Default::default()
            },
            tx,
            None,
        )
        .await;
        let Some(OutboundEvent::Message(error)) = rx.recv().await else {
            panic!("missing error")
        };
        assert_eq!(error.ty, Some(MessageType::FileTransferError));
        assert_eq!(error.error, "invalid download range");
        assert!(rx.recv().await.is_none());
    }
}

fn upload_message(id: &str, path: &Path, bytes: &[u8]) -> Message {
    Message {
        task_id: id.into(),
        path: path.to_string_lossy().into_owned(),
        size: bytes.len() as i64,
        sha256: to_hex(&Sha256::digest(bytes)),
        ..Default::default()
    }
}

async fn receive(rx: &mut mpsc::Receiver<OutboundEvent>) -> OutboundEvent {
    tokio::time::timeout(Duration::from_secs(5), rx.recv())
        .await
        .unwrap()
        .unwrap()
}

async fn ready(
    manager: &FileManager,
    msg: Message,
    tx: &mpsc::Sender<OutboundEvent>,
    rx: &mut mpsc::Receiver<OutboundEvent>,
) {
    let id = msg.task_id.clone();
    manager.upload_start(msg, tx.clone()).await;
    assert!(matches!(receive(rx).await, OutboundEvent::Message(msg)
        if msg.ty == Some(MessageType::FileUploadReady) && msg.task_id == id));
}

async fn chunk(
    manager: &FileManager,
    id: &str,
    offset: i64,
    bytes: &[u8],
    tx: &mpsc::Sender<OutboundEvent>,
    rx: &mut mpsc::Receiver<OutboundEvent>,
) {
    manager
        .upload_chunk(id, offset, bytes.to_vec(), tx.clone())
        .await;
    assert!(
        matches!(receive(rx).await, OutboundEvent::BinaryOffset { typ: BIN_FILE_UPLOAD_ACK, id: ack_id, offset: next, .. }
        if ack_id == id && next == offset + bytes.len() as i64)
    );
}

fn pause(manager: &FileManager, id: &str, finalizing: bool) -> Arc<UploadPause> {
    let pause = Arc::new(UploadPause::default());
    *manager.upload_pause.lock().unwrap() = Some((id.into(), finalizing, pause.clone()));
    pause
}

async fn poll_pending(future: std::pin::Pin<&mut impl Future>) {
    let mut future = future;
    std::future::poll_fn(|cx| {
        assert!(future.as_mut().poll(cx).is_pending());
        std::task::Poll::Ready(())
    })
    .await;
}

#[tokio::test]
async fn queued_chunks_serialize_per_task_without_copying_or_losing_bytes() {
    tokio::time::timeout(Duration::from_secs(5), async {
        let manager = FileManager::new();
        let dir = tempfile::tempdir().unwrap();
        let target = dir.path().join("queued");
        let (tx, mut rx) = mpsc::channel(8);
        let start = upload_message("queued", &target, b"abcdef");
        ready(&manager, start.clone(), &tx, &mut rx).await;
        let task = manager.upload_task("queued").unwrap();
        let io = task.io.lock().await;
        let mut first = Box::pin(manager.upload_chunk("queued", 0, b"abc".to_vec(), tx.clone()));
        let mut second = Box::pin(manager.upload_chunk("queued", 3, b"def".to_vec(), tx.clone()));
        poll_pending(first.as_mut()).await;
        poll_pending(second.as_mut()).await;
        drop(io);
        tokio::join!(first, second);
        for expected in [3, 6] {
            assert!(
                matches!(receive(&mut rx).await, OutboundEvent::BinaryOffset {
                typ: BIN_FILE_UPLOAD_ACK, offset, ..
            } if offset == expected)
            );
        }
        manager.upload_end(start, tx).await;
        assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
            if msg.ty == Some(MessageType::FileTransferEnd) && msg.success));
        assert_eq!(fs::read(target).await.unwrap(), b"abcdef");
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn unrelated_uploads_progress_while_finalize_keeps_target_exclusive() {
    tokio::time::timeout(Duration::from_secs(5), async {
        let manager = FileManager::new();
        let dir = tempfile::tempdir().unwrap();
        let target = dir.path().join("slow");
        let (tx, mut rx) = mpsc::channel(16);
        let start = upload_message("slow", &target, b"abc");
        ready(&manager, start.clone(), &tx, &mut rx).await;
        chunk(&manager, "slow", 0, b"abc", &tx, &mut rx).await;
        let pause = pause(&manager, "slow", true);
        let end = tokio::spawn({
            let manager = manager.clone(); let tx = tx.clone();
            async move { manager.upload_end(start, tx).await }
        });
        pause.entered.notified().await;
        manager.upload_start(upload_message("conflict", &target, b"xxx"), tx.clone()).await;
        assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
            if msg.ty == Some(MessageType::FileTransferError) && msg.task_id == "conflict"));
        #[cfg(unix)]
        {
            let alias = dir.path().join("alias");
            std::os::unix::fs::symlink(dir.path(), &alias).unwrap();
            manager.upload_start(upload_message("alias-conflict", &alias.join("slow"), b"xxx"), tx.clone()).await;
            assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
                if msg.ty == Some(MessageType::FileTransferError) && msg.task_id == "alias-conflict"));
        }
        for id in ["other-a", "other-b"] {
            let path = dir.path().join(id);
            let msg = upload_message(id, &path, b"other");
            ready(&manager, msg.clone(), &tx, &mut rx).await;
            chunk(&manager, id, 0, b"other", &tx, &mut rx).await;
            manager.upload_end(msg, tx.clone()).await;
            assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
                if msg.ty == Some(MessageType::FileTransferEnd) && msg.success && msg.task_id == id));
            assert_eq!(fs::read(path).await.unwrap(), b"other");
        }
        assert!(!target.exists());
        pause.resume.notify_one();
        end.await.unwrap();
        assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
            if msg.ty == Some(MessageType::FileTransferEnd) && msg.success && msg.task_id == "slow"));
        assert_eq!(fs::read(target).await.unwrap(), b"abc");
    }).await.unwrap();
}

async fn cancel_during_finalize(disconnect: bool) {
    let manager = FileManager::new();
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("target");
    fs::write(&target, b"original").await.unwrap();
    let (tx, mut rx) = mpsc::channel(16);
    let start = upload_message("old", &target, b"abc");
    ready(&manager, start.clone(), &tx, &mut rx).await;
    chunk(&manager, "old", 0, b"abc", &tx, &mut rx).await;
    let pause = pause(&manager, "old", true);
    let end = tokio::spawn({
        let manager = manager.clone();
        let tx = tx.clone();
        async move { manager.upload_end(start, tx).await }
    });
    pause.entered.notified().await;
    let mut stop = Box::pin(async {
        if disconnect {
            manager.close_all().await
        } else {
            manager.cancel("old").await
        }
    });
    poll_pending(stop.as_mut()).await;
    manager
        .upload_start(upload_message("blocked", &target, b"new"), tx.clone())
        .await;
    assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
        if msg.ty == Some(MessageType::FileTransferError) && msg.task_id == "blocked"));
    pause.resume.notify_one();
    stop.await;
    end.await.unwrap();
    assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
        if msg.ty == Some(MessageType::FileTransferError) && msg.task_id == "old"));
    assert_eq!(fs::read(&target).await.unwrap(), b"original");
    assert_eq!(fs::read(part_path_for(&target)).await.unwrap(), b"abc");
    // Same ID can be safely reused; stale owners cannot release its target.
    *manager.upload_pause.lock().unwrap() = None;
    let next = upload_message("old", &target, b"new");
    ready(&manager, next.clone(), &tx, &mut rx).await;
    chunk(&manager, "old", 0, b"new", &tx, &mut rx).await;
    manager.upload_end(next, tx.clone()).await;
    assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
        if msg.ty == Some(MessageType::FileTransferEnd) && msg.success));
    assert_eq!(fs::read(target).await.unwrap(), b"new");
}

#[tokio::test]
async fn pause_during_finalize_preserves_partial_and_cannot_overwrite_replacement() {
    tokio::time::timeout(Duration::from_secs(5), cancel_during_finalize(false))
        .await
        .unwrap();
}

#[tokio::test]
async fn disconnect_during_finalize_preserves_partial_and_cannot_overwrite_replacement() {
    tokio::time::timeout(Duration::from_secs(5), cancel_during_finalize(true))
        .await
        .unwrap();
}

#[tokio::test]
async fn cancel_and_close_all_stop_pending_starts_before_open() {
    tokio::time::timeout(Duration::from_secs(5), async {
        for disconnect in [false, true] {
            let manager = FileManager::new();
            let dir = tempfile::tempdir().unwrap();
            let target = dir.path().join("pending");
            let (tx, mut rx) = mpsc::channel(8);
            let pause = pause(&manager, "old", false);
            let start = tokio::spawn({
                let manager = manager.clone();
                let target = target.clone();
                async move {
                    manager
                        .upload_start(upload_message("old", &target, b"a"), tx)
                        .await
                }
            });
            pause.entered.notified().await;
            let mut stop = Box::pin(async {
                if disconnect {
                    manager.close_all().await
                } else {
                    manager.cancel("old").await
                }
            });
            poll_pending(stop.as_mut()).await;
            pause.resume.notify_one();
            stop.await;
            start.await.unwrap();
            assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
                if msg.ty == Some(MessageType::FileTransferError)));
            assert!(!target.exists());
            assert!(!part_path_for(&target).exists());
            assert!(manager.uploads.lock().unwrap().tasks.is_empty());
        }
    })
    .await
    .unwrap();
}

#[tokio::test]
async fn canceled_rtc_generation_cannot_open_or_stop_replacement() {
    tokio::time::timeout(Duration::from_secs(5), async {
        let manager = FileManager::new();
        let dir = tempfile::tempdir().unwrap();
        let target = dir.path().join("rtc");
        let (closed, generation) = tokio::sync::watch::channel(false);
        let pause = pause(&manager, "rtc", false);
        let start = tokio::spawn({
            let manager = manager.clone();
            let target = target.clone();
            let generation = generation.clone();
            async move {
                manager
                    .open_upload(
                        "rtc",
                        target,
                        1,
                        &to_hex(&Sha256::digest(b"a")),
                        false,
                        Some(generation),
                    )
                    .await
            }
        });
        pause.entered.notified().await;
        let old = manager.upload_task("rtc").unwrap();
        closed.send_replace(true);
        pause.resume.notify_one();
        assert!(start.await.unwrap().is_err());
        assert!(!part_path_for(&target).exists());
        *manager.upload_pause.lock().unwrap() = None;
        let (tx, mut rx) = mpsc::channel(8);
        let replacement = upload_message("rtc", &target, b"b");
        ready(&manager, replacement.clone(), &tx, &mut rx).await;
        manager.stop_upload("rtc", &old).await;
        chunk(&manager, "rtc", 0, b"b", &tx, &mut rx).await;
        manager.upload_end(replacement, tx).await;
        assert!(matches!(receive(&mut rx).await, OutboundEvent::Message(msg)
            if msg.ty == Some(MessageType::FileTransferEnd) && msg.success));
        assert_eq!(fs::read(target).await.unwrap(), b"b");
    })
    .await
    .unwrap();
}
