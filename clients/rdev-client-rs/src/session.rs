use anyhow::{anyhow, Context, Result};
#[cfg(not(windows))]
use std::io::Read;
use std::io::Write;
#[cfg(not(windows))]
use std::thread;
use std::{
    collections::HashMap,
    process::Stdio,
    sync::{Arc, Mutex},
};
use tokio::{
    io::{AsyncRead, AsyncReadExt, AsyncWriteExt},
    process::Command,
    sync::{mpsc, watch},
};
use tracing::warn;

use crate::{
    module_runtime::spawn_tokio_thread,
    protocol::{Message, MessageType, BIN_DATA, BIN_STDERR},
    sftp::run_sftp_session,
};

#[derive(Debug, Clone)]
#[allow(clippy::large_enum_variant)]
pub enum OutboundEvent {
    Message(Message),
    Binary {
        typ: u8,
        id: String,
        payload: Vec<u8>,
    },
    BinaryOffset {
        typ: u8,
        id: String,
        offset: i64,
        payload: Vec<u8>,
    },
}

#[derive(Debug)]
pub enum SessionInput {
    Data(Vec<u8>),
    StdinClose,
    Resize { rows: u16, cols: u16 },
    Close,
}

#[derive(Clone)]
struct SessionEntry {
    tx: mpsc::Sender<SessionInput>,
    close: watch::Sender<bool>,
}

#[derive(Clone, Default)]
pub struct SessionManager {
    sessions: Arc<Mutex<HashMap<String, SessionEntry>>>,
}

impl SessionManager {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn start(
        &self,
        msg: Message,
        shell: Option<String>,
        outbound: mpsc::Sender<OutboundEvent>,
    ) -> Result<()> {
        let session_id = msg.session_id.clone();
        if session_id.is_empty() {
            return Err(anyhow!("new_session missing sessionId"));
        }
        let (tx, rx) = mpsc::channel(1024);
        let (close_tx, close_rx) = watch::channel(false);
        {
            let mut sessions = self.sessions.lock().unwrap();
            if sessions.contains_key(&session_id) {
                return Err(anyhow!("session already exists"));
            }
            sessions.insert(
                session_id.clone(),
                SessionEntry {
                    tx,
                    close: close_tx,
                },
            );
        }
        let manager = self.clone();
        spawn_tokio_thread(format!("rdev-session-{session_id}"), async move {
            let result = if msg.subsystem == "sftp" {
                run_sftp(msg, rx, outbound.clone()).await
            } else if msg.pty {
                run_pty(msg, shell, rx, close_rx, outbound.clone()).await
            } else {
                run_exec(msg, shell, rx, close_rx, outbound.clone()).await
            };
            if let Err(err) = result {
                warn!("session {session_id} failed: {err:#}");
                let _ = outbound
                    .send(OutboundEvent::Binary {
                        typ: BIN_STDERR,
                        id: session_id.clone(),
                        payload: format!("rdev-client-rs: {err:#}\n").into_bytes(),
                    })
                    .await;
                send_close(&outbound, &session_id).await;
            }
            manager.remove(&session_id);
        });
        Ok(())
    }

    /// Returns false when the session's input queue overflowed and the session
    /// was torn down so callers can also release auxiliary state and notify peer.
    pub fn send_data_nowait(&self, session_id: &str, data: Vec<u8>) -> bool {
        let entry = self.sessions.lock().unwrap().get(session_id).cloned();
        if let Some(entry) = entry {
            match entry.tx.try_send(SessionInput::Data(data)) {
                Ok(()) => return true,
                Err(mpsc::error::TrySendError::Full(_)) => {
                    warn!("session {session_id} stdin queue full; closing stalled session");
                    self.close_nowait(session_id);
                    return false;
                }
                Err(mpsc::error::TrySendError::Closed(_)) => return true,
            }
        }
        true
    }

    pub async fn send_data(&self, session_id: &str, data: Vec<u8>) {
        let _ = self.send_data_nowait(session_id, data);
    }

    pub async fn send_data_reliable(&self, session_id: &str, data: Vec<u8>) -> Result<()> {
        let tx = self
            .sessions
            .lock()
            .unwrap()
            .get(session_id)
            .map(|entry| entry.tx.clone())
            .ok_or_else(|| anyhow!("session is closed"))?;
        tx.send(SessionInput::Data(data))
            .await
            .map_err(|_| anyhow!("session is closed"))
    }

    pub fn close_nowait(&self, session_id: &str) {
        let entry = self.sessions.lock().unwrap().remove(session_id);
        if let Some(entry) = entry {
            let _ = entry.close.send(true);
            let _ = entry.tx.try_send(SessionInput::Close);
        }
    }

    pub fn close_all_nowait(&self) {
        let sessions = std::mem::take(&mut *self.sessions.lock().unwrap());
        for (_, entry) in sessions {
            let _ = entry.close.send(true);
            let _ = entry.tx.try_send(SessionInput::Close);
        }
    }

    pub async fn stdin_close(&self, session_id: &str) {
        let entry = self.sessions.lock().unwrap().get(session_id).cloned();
        if let Some(entry) = entry {
            let _ = entry.tx.try_send(SessionInput::StdinClose);
        }
    }

    pub async fn resize(&self, session_id: &str, rows: u16, cols: u16) {
        let entry = self.sessions.lock().unwrap().get(session_id).cloned();
        if let Some(entry) = entry {
            let _ = entry.tx.try_send(SessionInput::Resize { rows, cols });
        }
    }

    pub async fn close(&self, session_id: &str) {
        self.close_nowait(session_id);
    }

    pub async fn close_all(&self) {
        self.close_all_nowait();
    }

    fn remove(&self, session_id: &str) {
        self.sessions.lock().unwrap().remove(session_id);
    }
}

async fn run_exec(
    msg: Message,
    shell: Option<String>,
    mut rx: mpsc::Receiver<SessionInput>,
    mut close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    let session_id = msg.session_id.clone();
    let mut cmd = shell_command(shell, &msg.command);
    cmd.envs(parse_env(&msg.env));
    cmd.stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let mut child = cmd
        .spawn()
        .with_context(|| format!("spawn command {:?}", msg.command))?;
    let mut stdin = Some(child.stdin.take().context("child stdin unavailable")?);
    let stdout = child.stdout.take().context("child stdout unavailable")?;
    let stderr = child.stderr.take().context("child stderr unavailable")?;
    let decode_terminal_output = cfg!(windows) && msg.pty;

    let stdout_task = pipe_async_reader(
        session_id.clone(),
        BIN_DATA,
        &outbound,
        stdout,
        decode_terminal_output,
    );
    let stderr_task = pipe_async_reader(
        session_id.clone(),
        BIN_STDERR,
        &outbound,
        stderr,
        decode_terminal_output,
    );

    let exit_code = loop {
        if *close_rx.borrow() {
            let _ = child.kill().await;
            drop(stdin.take());
            break child.wait().await.ok().and_then(|s| s.code()).unwrap_or(-1);
        }
        tokio::select! {
            biased;
            _ = close_rx.changed() => {
                let _ = child.kill().await;
                drop(stdin.take());
                break child.wait().await.ok().and_then(|s| s.code()).unwrap_or(-1);
            }
            status = child.wait() => {
                drop(stdin.take());
                break status?.code().unwrap_or(-1);
            }
            input = rx.recv() => {
                match input {
                    Some(SessionInput::Data(data)) => {
                        let write_failed = if let Some(input) = stdin.as_mut() {
                            input.write_all(&data).await.is_err()
                        } else {
                            false
                        };
                        if write_failed {
                            drop(stdin.take());
                        }
                    }
                    Some(SessionInput::StdinClose) => {
                        drop(stdin.take());
                    }
                    Some(SessionInput::Resize { .. }) => {}
                    Some(SessionInput::Close) | None => {
                        let _ = child.kill().await;
                        drop(stdin.take());
                        break child.wait().await.ok().and_then(|s| s.code()).unwrap_or(-1);
                    }
                }
            }
        }
    };

    let _ = tokio::time::timeout(std::time::Duration::from_secs(2), async {
        let _ = stdout_task.await;
        let _ = stderr_task.await;
    })
    .await;
    send_exit_and_close(&outbound, &session_id, exit_code).await;
    Ok(())
}

fn pipe_async_reader<R>(
    session_id: String,
    typ: u8,
    outbound: &mpsc::Sender<OutboundEvent>,
    mut reader: R,
    decode_terminal_output: bool,
) -> tokio::task::JoinHandle<()>
where
    R: AsyncRead + Unpin + Send + 'static,
{
    let outbound = outbound.clone();
    tokio::spawn(async move {
        let mut buf = vec![0u8; 32 * 1024];
        let mut pending: Vec<u8> = Vec::new();
        loop {
            match reader.read(&mut buf).await {
                Ok(0) => {
                    if !pending.is_empty() {
                        let payload = terminal_output_payload(&pending, decode_terminal_output);
                        let _ = outbound
                            .send(OutboundEvent::Binary {
                                typ,
                                id: session_id.clone(),
                                payload,
                            })
                            .await;
                    }
                    break;
                }
                Ok(n) => {
                    let payload = if decode_terminal_output {
                        pending.extend_from_slice(&buf[..n]);
                        let split = split_trailing_incomplete_utf8(&pending);
                        let chunk = &pending[..split];
                        let out = if chunk.is_empty() {
                            Vec::new()
                        } else {
                            terminal_output_payload(chunk, true)
                        };
                        pending.drain(..split);
                        out
                    } else {
                        buf[..n].to_vec()
                    };
                    if payload.is_empty() {
                        continue;
                    }
                    if outbound
                        .send(OutboundEvent::Binary {
                            typ,
                            id: session_id.clone(),
                            payload,
                        })
                        .await
                        .is_err()
                    {
                        break;
                    }
                }
                Err(_) => break,
            }
        }
    })
}

/// If `bytes` is valid UTF-8 followed by 1..3 bytes of an incomplete UTF-8
/// sequence at the end, returns the index where the incomplete tail starts so
/// it can be carried over to the next read.
fn split_trailing_incomplete_utf8(bytes: &[u8]) -> usize {
    match std::str::from_utf8(bytes) {
        Ok(_) => bytes.len(),
        Err(err) if err.error_len().is_none() => err.valid_up_to(),
        Err(_) => bytes.len(),
    }
}

fn terminal_output_payload(bytes: &[u8], decode_terminal_output: bool) -> Vec<u8> {
    if !decode_terminal_output {
        return bytes.to_vec();
    }
    decode_terminal_output_bytes(bytes).into_bytes()
}

fn decode_terminal_output_bytes(bytes: &[u8]) -> String {
    if let Ok(output) = std::str::from_utf8(bytes) {
        return output.to_string();
    }
    decode_windows_oem_output(bytes)
}

#[cfg(windows)]
fn decode_windows_oem_output(bytes: &[u8]) -> String {
    use windows_sys::Win32::Globalization::{GetOEMCP, MultiByteToWideChar, MB_ERR_INVALID_CHARS};

    if bytes.is_empty() {
        return String::new();
    }
    unsafe {
        let code_page = GetOEMCP();
        let src_len = bytes.len().min(i32::MAX as usize) as i32;
        let src = bytes.as_ptr();
        let mut flags = MB_ERR_INVALID_CHARS;
        let mut wide_len =
            MultiByteToWideChar(code_page, flags, src, src_len, std::ptr::null_mut(), 0);
        if wide_len <= 0 {
            flags = 0;
            wide_len = MultiByteToWideChar(code_page, flags, src, src_len, std::ptr::null_mut(), 0);
        }
        if wide_len <= 0 {
            return String::from_utf8_lossy(bytes).to_string();
        }
        let mut wide = vec![0u16; wide_len as usize];
        let written =
            MultiByteToWideChar(code_page, flags, src, src_len, wide.as_mut_ptr(), wide_len);
        if written <= 0 {
            return String::from_utf8_lossy(bytes).to_string();
        }
        String::from_utf16_lossy(&wide[..written as usize])
    }
}

#[cfg(not(windows))]
fn decode_windows_oem_output(bytes: &[u8]) -> String {
    String::from_utf8_lossy(bytes).to_string()
}

async fn run_sftp(
    msg: Message,
    rx: mpsc::Receiver<SessionInput>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    let session_id = msg.session_id.clone();
    run_sftp_session(msg.session_id, rx, outbound.clone()).await?;
    send_exit_and_close(&outbound, &session_id, 0).await;
    Ok(())
}

async fn run_pty(
    msg: Message,
    shell: Option<String>,
    rx: mpsc::Receiver<SessionInput>,
    close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    run_pty_platform(msg, shell, rx, close_rx, outbound).await
}

#[cfg(windows)]
async fn run_pty_platform(
    msg: Message,
    shell: Option<String>,
    rx: mpsc::Receiver<SessionInput>,
    close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    let shell_for_winpty = shell.clone();
    let shell_for_pipe = shell.clone();
    if crate::winpty::is_legacy_windows() {
        match run_winpty_pty(msg.clone(), shell, rx, close_rx.clone(), outbound.clone()).await {
            Ok(()) => Ok(()),
            Err((msg, rx, err)) => {
                warn!("WinPTY terminal start failed, falling back to pipe shell: {err:#}");
                run_exec(msg, shell_for_pipe, rx, close_rx, outbound).await
            }
        }
    } else {
        match run_conpty_pty(msg.clone(), shell, rx, close_rx.clone(), outbound.clone()).await {
            Ok(()) => Ok(()),
            Err((msg, rx, err)) => {
                warn!("ConPTY terminal start failed ({err:#}), trying WinPTY fallback");
                match run_winpty_pty(
                    msg,
                    shell_for_winpty,
                    rx,
                    close_rx.clone(),
                    outbound.clone(),
                )
                .await
                {
                    Ok(()) => Ok(()),
                    Err((msg, rx, winpty_err)) => {
                        warn!(
                            "WinPTY fallback failed ({winpty_err:#}), falling back to pipe shell"
                        );
                        run_exec(msg, shell_for_pipe, rx, close_rx, outbound).await
                    }
                }
            }
        }
    }
}

#[cfg(windows)]
async fn run_conpty_pty(
    msg: Message,
    shell: Option<String>,
    mut rx: mpsc::Receiver<SessionInput>,
    mut close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> std::result::Result<(), (Message, mpsc::Receiver<SessionInput>, anyhow::Error)> {
    use portable_pty::{native_pty_system, CommandBuilder, PtySize};

    let session_id = msg.session_id.clone();
    let result = (|| -> Result<_> {
        let pty_system = native_pty_system();
        let pair = pty_system.openpty(PtySize {
            rows: nonzero(msg.rows, 24),
            cols: nonzero(msg.cols, 80),
            pixel_width: 0,
            pixel_height: 0,
        })?;
        let mut builder = if msg.command.is_empty() {
            CommandBuilder::new(default_shell(shell))
        } else {
            let mut b = CommandBuilder::new(default_shell(shell));
            b.arg("/c");
            b.arg(&msg.command);
            b
        };
        for (k, v) in parse_env(&msg.env) {
            builder.env(k, v);
        }
        if !msg.term.is_empty() {
            builder.env("TERM", msg.term.clone());
        }

        let child = pair.slave.spawn_command(builder)?;
        drop(pair.slave);
        let reader = pair.master.try_clone_reader()?;
        let writer = pair.master.take_writer()?;
        Ok((pair.master, child, writer, reader))
    })();

    let (master, mut child, mut writer, reader) = match result {
        Ok(parts) => parts,
        Err(err) => return Err((msg, rx, err)),
    };
    tracing::info!("Windows PTY started via ConPTY/portable-pty");
    let read_done = pipe_blocking_reader(session_id.clone(), BIN_DATA, &outbound, reader);
    let (write_tx, write_rx) = std::sync::mpsc::sync_channel::<Vec<u8>>(64);
    std::thread::spawn(move || {
        while let Ok(data) = write_rx.recv() {
            if writer.write_all(&data).is_err() || writer.flush().is_err() {
                break;
            }
        }
    });

    let mut tick = tokio::time::interval(std::time::Duration::from_millis(100));
    let exit_code = loop {
        if *close_rx.borrow() {
            let _ = child.kill();
            break -1;
        }
        tokio::select! {
            biased;
            _ = close_rx.changed() => {
                let _ = child.kill();
                break -1;
            }
            _ = tick.tick() => {
                match child.try_wait() {
                    Ok(Some(status)) => break status.exit_code() as i32,
                    Ok(None) => {}
                    Err(err) => {
                        warn!("ConPTY exit status failed: {err:#}");
                        break -1;
                    }
                }
            }
            input = rx.recv() => {
                match input {
                    Some(SessionInput::Data(data)) => {
                        if write_tx.try_send(data).is_err() {
                            warn!("ConPTY stdin writer stalled for {session_id}; closing session");
                            let _ = child.kill();
                            break -1;
                        }
                    }
                    Some(SessionInput::StdinClose) => {}
                    Some(SessionInput::Close) | None => {
                        let _ = child.kill();
                        break -1;
                    }
                    Some(SessionInput::Resize { rows, cols }) => {
                        let _ = master.resize(PtySize {
                            rows: nonzero(rows, 24),
                            cols: nonzero(cols, 80),
                            pixel_width: 0,
                            pixel_height: 0,
                        });
                    }
                }
            }
        }
    };
    drop(write_tx);
    drop(master);
    let _ = tokio::time::timeout(std::time::Duration::from_millis(500), read_done).await;
    send_exit_and_close(&outbound, &session_id, exit_code).await;
    Ok(())
}

#[cfg(windows)]
async fn run_winpty_pty(
    msg: Message,
    shell: Option<String>,
    mut rx: mpsc::Receiver<SessionInput>,
    mut close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> std::result::Result<(), (Message, mpsc::Receiver<SessionInput>, anyhow::Error)> {
    let session_id = msg.session_id.clone();
    let shell = default_shell(shell);
    let command = if msg.command.is_empty() {
        None
    } else {
        Some(msg.command.clone())
    };
    let mut env = parse_env(&msg.env);
    if !msg.term.is_empty() {
        env.push(("TERM".to_string(), msg.term.clone()));
    }
    let pty = match crate::winpty::spawn(
        &shell,
        command.as_deref(),
        &env,
        nonzero(msg.cols, 80) as i32,
        nonzero(msg.rows, 24) as i32,
    ) {
        Ok(pty) => pty,
        Err(err) => return Err((msg, rx, err)),
    };
    tracing::info!("Windows PTY started via winpty");

    let pty = Arc::new(pty);
    let output = match pty.take_output() {
        Some(output) => output,
        None => return Err((msg, rx, anyhow!("winpty output pipe unavailable"))),
    };
    let read_done = pipe_blocking_reader(session_id.clone(), BIN_DATA, &outbound, output);
    let (write_tx, write_rx) = std::sync::mpsc::sync_channel::<Vec<u8>>(64);
    let writer_pty = pty.clone();
    std::thread::spawn(move || {
        while let Ok(data) = write_rx.recv() {
            if writer_pty.write(&data).is_err() {
                break;
            }
        }
    });

    let mut tick = tokio::time::interval(std::time::Duration::from_millis(100));
    let exit_code = loop {
        if *close_rx.borrow() {
            pty.terminate();
            break -1;
        }
        tokio::select! {
            biased;
            _ = close_rx.changed() => {
                pty.terminate();
                break -1;
            }
            _ = tick.tick() => {
                match pty.exit_status() {
                    Ok(Some(code)) => break code,
                    Ok(None) => {}
                    Err(err) => {
                        warn!("winpty exit status failed: {err:#}");
                        break -1;
                    }
                }
            }
            input = rx.recv() => {
                match input {
                    Some(SessionInput::Data(data)) => {
                        if write_tx.try_send(data).is_err() {
                            warn!("winpty stdin writer stalled for {session_id}; closing session");
                            pty.terminate();
                            break -1;
                        }
                    }
                    Some(SessionInput::StdinClose) => {}
                    Some(SessionInput::Close) | None => {
                        pty.terminate();
                        break -1;
                    }
                    Some(SessionInput::Resize { rows, cols }) => {
                        let _ = pty.resize(nonzero(cols, 80) as i32, nonzero(rows, 24) as i32);
                    }
                }
            }
        }
    };
    drop(write_tx);
    let _ = tokio::time::timeout(std::time::Duration::from_millis(500), read_done).await;
    send_exit_and_close(&outbound, &session_id, exit_code).await;
    Ok(())
}

#[cfg(windows)]
fn pipe_blocking_reader<R>(
    session_id: String,
    typ: u8,
    outbound: &mpsc::Sender<OutboundEvent>,
    mut reader: R,
) -> tokio::sync::oneshot::Receiver<()>
where
    R: std::io::Read + Send + 'static,
{
    let outbound = outbound.clone();
    let (done_tx, done_rx) = tokio::sync::oneshot::channel();
    std::thread::spawn(move || {
        let mut buf = vec![0u8; 32 * 1024];
        loop {
            match reader.read(&mut buf) {
                Ok(0) => break,
                Ok(n) => {
                    if outbound
                        .blocking_send(OutboundEvent::Binary {
                            typ,
                            id: session_id.clone(),
                            payload: buf[..n].to_vec(),
                        })
                        .is_err()
                    {
                        break;
                    }
                }
                Err(_) => break,
            }
        }
        let _ = done_tx.send(());
    });
    done_rx
}

#[cfg(not(windows))]
async fn run_pty_platform(
    msg: Message,
    shell: Option<String>,
    mut rx: mpsc::Receiver<SessionInput>,
    mut close_rx: watch::Receiver<bool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    let session_id = msg.session_id.clone();
    let (control_tx, control_rx) = std::sync::mpsc::sync_channel::<SessionInput>(256);
    let closed_flag = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let (done_tx, done_rx) = tokio::sync::oneshot::channel::<i32>();
    let outbound_for_thread = outbound.clone();
    let closed_for_thread = closed_flag.clone();

    thread::spawn(move || {
        let code = run_pty_blocking(
            msg,
            shell,
            control_rx,
            closed_for_thread,
            outbound_for_thread,
        )
        .unwrap_or_else(|err| {
            warn!("pty session failed: {err:#}");
            -1
        });
        let _ = done_tx.send(code);
    });

    let mut done_rx = done_rx;
    loop {
        if *close_rx.borrow() {
            closed_flag.store(true, std::sync::atomic::Ordering::Release);
            let _ = control_tx.try_send(SessionInput::Close);
            break;
        }
        tokio::select! {
            biased;
            _ = close_rx.changed() => {
                closed_flag.store(true, std::sync::atomic::Ordering::Release);
                let _ = control_tx.try_send(SessionInput::Close);
                break;
            }
            code = &mut done_rx => {
                send_exit_and_close(&outbound, &session_id, code.unwrap_or(-1)).await;
                return Ok(());
            }
            input = rx.recv() => {
                match input {
                    Some(SessionInput::Close) | None => {
                        closed_flag.store(true, std::sync::atomic::Ordering::Release);
                        let _ = control_tx.try_send(SessionInput::Close);
                        break;
                    }
                    Some(input) => {
                        if control_tx.try_send(input).is_err() {
                            warn!("pty control queue full for {session_id}; closing session");
                            closed_flag.store(true, std::sync::atomic::Ordering::Release);
                            break;
                        }
                    }
                }
            }
        }
    }
    drop(control_tx);
    let code = tokio::time::timeout(std::time::Duration::from_secs(2), done_rx)
        .await
        .ok()
        .and_then(|res| res.ok())
        .unwrap_or(-1);
    send_exit_and_close(&outbound, &session_id, code).await;
    Ok(())
}

#[cfg(not(windows))]
fn kill_pty_child_group(child: &mut Box<dyn portable_pty::Child + Send + Sync>) {
    if let Some(pid) = child.process_id() {
        if pid > 0 {
            unsafe {
                let _ = libc::kill(-(pid as libc::pid_t), libc::SIGKILL);
            }
        }
    }
    let _ = child.kill();
}

#[cfg(not(windows))]
fn run_pty_blocking(
    msg: Message,
    shell: Option<String>,
    control_rx: std::sync::mpsc::Receiver<SessionInput>,
    closed_flag: Arc<std::sync::atomic::AtomicBool>,
    outbound: mpsc::Sender<OutboundEvent>,
) -> Result<i32> {
    use portable_pty::{native_pty_system, CommandBuilder, PtySize};
    let pty_system = native_pty_system();
    let pair = pty_system.openpty(PtySize {
        rows: nonzero(msg.rows, 24),
        cols: nonzero(msg.cols, 80),
        pixel_width: 0,
        pixel_height: 0,
    })?;
    let mut builder = if msg.command.is_empty() {
        CommandBuilder::new(default_shell(shell))
    } else {
        let mut b = CommandBuilder::new(default_shell(shell));
        b.arg("-c");
        b.arg(&msg.command);
        b
    };
    for (k, v) in parse_env(&msg.env) {
        builder.env(k, v);
    }
    if !msg.term.is_empty() {
        builder.env("TERM", msg.term);
    }

    let mut child = pair.slave.spawn_command(builder)?;
    drop(pair.slave);
    let mut reader = pair.master.try_clone_reader()?;
    let mut writer = pair.master.take_writer()?;
    let master = pair.master;
    let session_id = msg.session_id.clone();
    let outbound_read = outbound.clone();
    let (read_done_tx, read_done_rx) = std::sync::mpsc::channel::<()>();
    thread::spawn(move || {
        let mut buf = vec![0u8; 32 * 1024];
        loop {
            match reader.read(&mut buf) {
                Ok(0) => break,
                Ok(n) => {
                    if outbound_read
                        .blocking_send(OutboundEvent::Binary {
                            typ: BIN_DATA,
                            id: session_id.clone(),
                            payload: buf[..n].to_vec(),
                        })
                        .is_err()
                    {
                        break;
                    }
                }
                Err(_) => break,
            }
        }
        let _ = read_done_tx.send(());
    });

    // Dedicated writer thread prevents a stopped child from blocking Resize/Close.
    let (write_tx, write_rx) = std::sync::mpsc::sync_channel::<Vec<u8>>(64);
    thread::spawn(move || {
        while let Ok(data) = write_rx.recv() {
            if writer.write_all(&data).is_err() || writer.flush().is_err() {
                break;
            }
        }
    });

    use std::sync::mpsc::RecvTimeoutError;
    let mut exit_code: Option<i32> = None;
    loop {
        if closed_flag.load(std::sync::atomic::Ordering::Acquire) {
            kill_pty_child_group(&mut child);
            break;
        }
        match control_rx.recv_timeout(std::time::Duration::from_millis(50)) {
            Ok(SessionInput::Data(data)) => {
                if write_tx.try_send(data).is_err() {
                    warn!(
                        "pty stdin writer stalled for {}; closing session",
                        msg.session_id
                    );
                    kill_pty_child_group(&mut child);
                    break;
                }
            }
            Ok(SessionInput::StdinClose) => {
                // Interactive PTYs do not close on half-close stdin; keep running.
            }
            Ok(SessionInput::Close) => {
                kill_pty_child_group(&mut child);
                break;
            }
            Ok(SessionInput::Resize { rows, cols }) => {
                let _ = master.resize(PtySize {
                    rows: nonzero(rows, 24),
                    cols: nonzero(cols, 80),
                    pixel_width: 0,
                    pixel_height: 0,
                });
            }
            Err(RecvTimeoutError::Timeout) => {
                if let Some(status) = child.try_wait()? {
                    exit_code = Some(status.exit_code() as i32);
                    break;
                }
            }
            Err(RecvTimeoutError::Disconnected) => {
                kill_pty_child_group(&mut child);
                break;
            }
        }
    }

    drop(write_tx);
    let code = match exit_code {
        Some(code) => code,
        None => child.wait().map(|s| s.exit_code() as i32).unwrap_or(-1),
    };
    let _ = read_done_rx.recv_timeout(std::time::Duration::from_millis(500));
    drop(master);
    Ok(code)
}

fn shell_command(shell: Option<String>, command: &str) -> Command {
    let shell = default_shell(shell);
    let mut cmd = Command::new(shell);
    if !command.is_empty() {
        if cfg!(windows) {
            cmd.arg("/c");
        } else {
            cmd.arg("-c");
        }
        cmd.arg(command);
    }
    cmd
}

fn default_shell(shell: Option<String>) -> String {
    if let Some(shell) = shell.filter(|s| !s.is_empty()) {
        return shell;
    }
    if let Ok(shell) = std::env::var(if cfg!(windows) { "COMSPEC" } else { "SHELL" }) {
        // A stale or non-executable $SHELL must not break every session.
        if !shell.is_empty() && (cfg!(windows) || is_executable(std::path::Path::new(&shell))) {
            return shell;
        }
    }
    if cfg!(windows) {
        return "cmd.exe".into();
    }
    if cfg!(target_os = "android") {
        if let Some(shell) = termux_shell(std::env::var("PREFIX").ok().as_deref()) {
            return shell;
        }
        if is_executable(std::path::Path::new("/system/bin/sh")) {
            return "/system/bin/sh".into();
        }
    }
    for fallback in ["/bin/bash", "/bin/sh"] {
        if is_executable(std::path::Path::new(fallback)) {
            return fallback.into();
        }
    }
    "/bin/sh".into()
}

/// A shell candidate must exist, be a file, and carry an execute bit.
fn is_executable(path: &std::path::Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        match std::fs::metadata(path) {
            Ok(meta) => meta.is_file() && meta.permissions().mode() & 0o111 != 0,
            Err(_) => false,
        }
    }
    #[cfg(not(unix))]
    {
        path.is_file()
    }
}

/// Termux has no /bin/sh; its prefix holds the real shell.
fn termux_shell(prefix: Option<&str>) -> Option<String> {
    let prefix = prefix.filter(|p| !p.is_empty())?;
    for name in ["bash", "sh"] {
        let candidate = std::path::Path::new(prefix).join("bin").join(name);
        if is_executable(&candidate) {
            return Some(candidate.to_string_lossy().into_owned());
        }
    }
    None
}

fn parse_env(env: &[String]) -> Vec<(String, String)> {
    env.iter()
        .filter_map(|item| {
            item.split_once('=')
                .map(|(k, v)| (k.to_string(), v.to_string()))
        })
        .collect()
}

fn nonzero(value: u16, fallback: u16) -> u16 {
    if value == 0 {
        fallback
    } else {
        value
    }
}

async fn send_exit_and_close(
    outbound: &mpsc::Sender<OutboundEvent>,
    session_id: &str,
    exit_code: i32,
) {
    let _ = outbound
        .send(OutboundEvent::Message(Message {
            ty: Some(MessageType::ExitCode),
            session_id: session_id.to_string(),
            exit_code,
            ..Default::default()
        }))
        .await;
    send_close(outbound, session_id).await;
}

async fn send_close(outbound: &mpsc::Sender<OutboundEvent>, session_id: &str) {
    let _ = outbound
        .send(OutboundEvent::Message(Message {
            ty: Some(MessageType::Close),
            session_id: session_id.to_string(),
            ..Default::default()
        }))
        .await;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn termux_shell_requires_an_execute_bit() {
        let prefix = std::env::temp_dir().join(format!("rdev-termux-bit-{}", std::process::id()));
        let bin = prefix.join("bin");
        std::fs::create_dir_all(&bin).unwrap();
        let prefix = prefix.to_string_lossy().into_owned();
        let sh = bin.join("sh");
        std::fs::write(&sh, b"#!/bin/sh\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&sh, std::fs::Permissions::from_mode(0o644)).unwrap();
            assert_eq!(
                termux_shell(Some(&prefix)),
                None,
                "non-executable shell must be skipped"
            );
            std::fs::set_permissions(&sh, std::fs::Permissions::from_mode(0o755)).unwrap();
            assert_eq!(
                termux_shell(Some(&prefix)),
                Some(sh.to_string_lossy().into_owned())
            );
        }
        std::fs::remove_dir_all(bin.parent().unwrap()).unwrap();
    }

    #[test]
    fn termux_shell_prefers_bash_then_sh() {
        let prefix = std::env::temp_dir().join(format!("rdev-termux-pref-{}", std::process::id()));
        let bin = prefix.join("bin");
        std::fs::create_dir_all(&bin).unwrap();
        let prefix = prefix.to_string_lossy().into_owned();
        assert_eq!(termux_shell(Some(&prefix)), None);
        std::fs::write(bin.join("sh"), b"#!/bin/sh\n").unwrap();
        let mut sh = std::fs::metadata(bin.join("sh")).unwrap().permissions();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            sh.set_mode(0o755);
            std::fs::set_permissions(bin.join("sh"), sh).unwrap();
        }
        assert_eq!(
            termux_shell(Some(&prefix)),
            Some(bin.join("sh").to_string_lossy().into_owned())
        );
        std::fs::write(bin.join("bash"), b"#!/bin/sh\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mut bash = std::fs::metadata(bin.join("bash")).unwrap().permissions();
            bash.set_mode(0o755);
            std::fs::set_permissions(bin.join("bash"), bash).unwrap();
        }
        assert_eq!(
            termux_shell(Some(&prefix)),
            Some(bin.join("bash").to_string_lossy().into_owned())
        );
        assert_eq!(termux_shell(Some("")), None);
        assert_eq!(termux_shell(None), None);
        std::fs::remove_dir_all(bin.parent().unwrap()).unwrap();
    }

    #[test]
    fn parses_env_pairs() {
        assert_eq!(
            parse_env(&["A=1".into(), "BAD".into(), "B=two=2".into()]),
            vec![("A".into(), "1".into()), ("B".into(), "two=2".into())]
        );
    }

    #[test]
    fn default_shell_is_non_empty() {
        assert!(!default_shell(None).is_empty());
    }
}
