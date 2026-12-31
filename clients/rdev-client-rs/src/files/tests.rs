use sha2::{Digest, Sha256};
use std::{path::PathBuf, time::SystemTime};
use tokio::{fs, sync::mpsc};

use crate::{
    protocol::{Message, MessageType},
    session::OutboundEvent,
};

use super::upload::{part_path_for, upload_target, write_sidecar, Sidecar};
use super::util::{system_time_rfc3339, to_hex};
use super::FileManager;

#[tokio::test]
async fn mutation_refuses_overwrite_and_requires_recursive_delete() {
    let dir = tempfile::tempdir().unwrap();
    let a = dir.path().join("a");
    let b = dir.path().join("b");
    fs::write(&a, b"keep").await.unwrap();
    fs::write(&b, b"existing").await.unwrap();
    let manager = FileManager::new();
    let (tx, mut rx) = mpsc::channel(1);
    manager
        .mutate(
            Message {
                ty: Some(MessageType::FileRename),
                path: a.to_string_lossy().into_owned(),
                file_path: b.to_string_lossy().into_owned(),
                ..Default::default()
            },
            tx.clone(),
        )
        .await;
    match rx.recv().await.unwrap() {
        OutboundEvent::Message(m) => assert!(!m.success),
        _ => panic!("wrong response"),
    }
    fs::remove_file(&b).await.unwrap();
    manager
        .mutate(
            Message {
                ty: Some(MessageType::FileRename),
                path: a.to_string_lossy().into_owned(),
                file_path: b.to_string_lossy().into_owned(),
                ..Default::default()
            },
            tx.clone(),
        )
        .await;
    match rx.recv().await.unwrap() {
        OutboundEvent::Message(m) => assert!(m.success, "{}", m.error),
        _ => panic!("wrong response"),
    }
    assert_eq!(fs::read(&b).await.unwrap(), b"keep");
    let nested = dir.path().join("nested");
    fs::create_dir(&nested).await.unwrap();
    fs::write(nested.join("child"), b"data").await.unwrap();
    for recursive in [false, true] {
        manager
            .mutate(
                Message {
                    ty: Some(MessageType::FileDelete),
                    path: nested.to_string_lossy().into_owned(),
                    success: recursive,
                    ..Default::default()
                },
                tx.clone(),
            )
            .await;
        match rx.recv().await.unwrap() {
            OutboundEvent::Message(m) => assert_eq!(m.success, recursive, "{}", m.error),
            _ => panic!("wrong response"),
        }
    }
}

#[tokio::test]
async fn mkdir_preserves_empty_directories_and_reports_conflicts() {
    let dir = tempfile::tempdir().unwrap();
    let nested = dir.path().join("nested/empty");
    let file = dir.path().join("existing-file");
    fs::write(&file, b"keep").await.unwrap();
    let manager = FileManager::new();
    let (tx, mut rx) = mpsc::channel(1);
    for (path, success) in [
        (nested.clone(), true),
        (nested.clone(), true),
        (file.clone(), false),
        (file.join("child"), false),
        (PathBuf::new(), false),
    ] {
        manager
            .mkdir(
                Message {
                    request_id: "mkdir-1".into(),
                    path: path.to_string_lossy().into_owned(),
                    ..Default::default()
                },
                tx.clone(),
            )
            .await;
        let Some(OutboundEvent::Message(response)) = rx.recv().await else {
            panic!("missing response")
        };
        let wire = serde_json::to_value(&response).unwrap();
        assert_eq!(wire["type"], "file_mkdir_result");
        assert_eq!(response.request_id, "mkdir-1");
        assert_eq!(response.success, success);
        assert_eq!(response.error.is_empty(), success);
    }
    assert!(nested.is_dir());
    assert_eq!(fs::read(file).await.unwrap(), b"keep");
}

#[tokio::test]
async fn directory_pages_are_stable_and_report_total() {
    let dir = tempfile::tempdir().unwrap();
    fs::create_dir(dir.path().join("z-dir")).await.unwrap();
    for name in ["b", "a", "c"] {
        fs::write(dir.path().join(name), b"").await.unwrap();
    }
    let manager = FileManager::new();
    let (tx, mut rx) = mpsc::channel(1);
    for (offset, names, truncated) in [
        (0, vec!["z-dir", "a"], true),
        (2, vec!["b", "c"], false),
        (3, vec!["c"], false),
        (4, vec![], false),
        (i64::MAX, vec![], false),
        (-1, vec!["z-dir", "a"], true),
    ] {
        manager
            .list(
                Message {
                    request_id: "page".into(),
                    path: dir.path().to_string_lossy().into_owned(),
                    offset,
                    size: 2,
                    ..Default::default()
                },
                tx.clone(),
            )
            .await;
        let Some(OutboundEvent::Message(response)) = rx.recv().await else {
            panic!("missing page")
        };
        assert_eq!(
            response
                .file_entries
                .iter()
                .map(|e| e.name.as_str())
                .collect::<Vec<_>>(),
            names
        );
        assert_eq!(response.truncated, truncated);
        assert_eq!(response.offset, offset.max(0));
        assert_eq!(response.file_mode, 4);
        assert_eq!(response.size, 2);
        let wire = serde_json::to_value(response).unwrap();
        assert_eq!(wire["fileMode"], 4);
    }
}

async fn check_upload_resume(disconnect: bool) {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("resumed.bin");
    let part = dir.path().join("resumed.bin.rdevpart");
    let manager = FileManager::new();
    let (tx, mut rx) = mpsc::channel(16);
    let digest = "bef57ec7f53a6d40beb640a780a639c83bc29ac8a9816f1fc6c5c6dcd93c4721";
    let start = |id: &str| Message {
        task_id: id.into(),
        path: path.to_string_lossy().into_owned(),
        size: 6,
        sha256: digest.to_owned(),
        ..Default::default()
    };
    manager.upload_start(start("first"), tx.clone()).await;
    assert!(matches!(rx.recv().await, Some(OutboundEvent::Message(msg))
        if msg.ty == Some(MessageType::FileUploadReady) && msg.offset == 0));
    manager
        .upload_chunk("first", 0, b"abc".to_vec(), tx.clone())
        .await;
    assert!(matches!(
        rx.recv().await,
        Some(OutboundEvent::BinaryOffset { offset: 3, .. })
    ));
    if disconnect {
        manager.close_all().await;
    } else {
        manager.cancel("first").await;
    }
    assert!(manager.uploads.lock().unwrap().tasks.is_empty());
    assert_eq!(fs::read(&part).await.unwrap(), b"abc");
    assert!(!path.exists());

    manager.upload_start(start("resumed"), tx.clone()).await;
    assert!(matches!(rx.recv().await, Some(OutboundEvent::Message(msg))
        if msg.ty == Some(MessageType::FileUploadReady) && msg.offset == 3));
    // Late duplicate cancellation of the old generation cannot touch it.
    manager.cancel("first").await;
    manager
        .upload_chunk("resumed", 3, b"def".to_vec(), tx.clone())
        .await;
    assert!(matches!(
        rx.recv().await,
        Some(OutboundEvent::BinaryOffset { offset: 6, .. })
    ));
    manager.upload_end(start("resumed"), tx).await;
    assert!(matches!(rx.recv().await, Some(OutboundEvent::Message(msg))
        if msg.ty == Some(MessageType::FileTransferEnd) && msg.success));
    assert_eq!(fs::read(&path).await.unwrap(), b"abcdef");
    assert!(!part.exists());
}

#[tokio::test]
async fn changed_upload_source_resets_old_partial_before_resume() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("changed.bin");
    let part = part_path_for(&path);
    let meta = PathBuf::from(format!("{}.meta", part.to_string_lossy()));
    let old_hash = to_hex(&Sha256::digest(b"OLD!"));
    let new_hash = to_hex(&Sha256::digest(b"bbbbbbbb"));
    fs::write(&part, b"OLD!").await.unwrap();
    write_sidecar(
        &meta,
        &Sidecar {
            sha256: old_hash,
            size: 4,
        },
    )
    .await
    .unwrap();

    let manager = FileManager::new();
    let (tx, mut rx) = mpsc::channel(8);
    manager
        .upload_start(
            Message {
                task_id: "new-source".into(),
                path: path.to_string_lossy().into_owned(),
                size: 8,
                sha256: new_hash.clone(),
                ..Default::default()
            },
            tx.clone(),
        )
        .await;
    let Some(OutboundEvent::Message(ready)) = rx.recv().await else {
        panic!("missing ready")
    };
    assert_eq!(ready.offset, 0);
    assert_eq!(ready.sha256, new_hash);
    assert_eq!(ready.prefix_sha256, to_hex(&Sha256::digest(b"")));
    manager
        .upload_chunk("new-source", 0, b"bbbbbbbb".to_vec(), tx.clone())
        .await;
    let _ = rx.recv().await;
    manager
        .upload_end(
            Message {
                task_id: "new-source".into(),
                ..Default::default()
            },
            tx.clone(),
        )
        .await;
    let Some(OutboundEvent::Message(end)) = rx.recv().await else {
        panic!("missing end")
    };
    assert!(end.success, "{}", end.error);
    assert_eq!(end.sha256, new_hash);
    assert_eq!(fs::read(path).await.unwrap(), b"bbbbbbbb");
}

#[tokio::test]
async fn upload_resumes_after_pause_with_new_task_id() {
    check_upload_resume(false).await;
}

#[tokio::test]
async fn upload_resumes_after_transport_disconnect() {
    check_upload_resume(true).await;
}

#[test]
fn upload_target_prefers_absolute_path() {
    let msg = Message {
        path: "/tmp/direct.txt".into(),
        parent_path: "/tmp/base".into(),
        name: "ignored.txt".into(),
        ..Default::default()
    };
    assert_eq!(upload_target(&msg), PathBuf::from("/tmp/direct.txt"));
}

#[test]
fn system_time_is_rfc3339() {
    let ts = SystemTime::UNIX_EPOCH + std::time::Duration::from_secs(1_700_000_000);
    let formatted = system_time_rfc3339(Some(ts));
    assert!(formatted.contains('T'));
    assert!(formatted.ends_with("+00:00"));
}
