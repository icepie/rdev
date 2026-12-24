//! Dual-transport Airhand tunnel for `rdev-client-rs`:
//! 1. **Primary**: Independent QUIC UDP 4433 (`quinn`, ALPN `rdev-airhand-v1`)
//!    with per-frame unidirectional video streams + control uni stream + Ack/Audio datagrams.
//! 2. **Automatic fallback**: WSS `/airhand-tunnel` if UDP 4433 is blocked.

use std::collections::HashMap;
use std::net::{SocketAddr, ToSocketAddrs};
use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::{anyhow, Context, Result};
use futures_util::{SinkExt, StreamExt};
use quinn::crypto::rustls::QuicClientConfig;
use serde_json::json;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::{mpsc, watch};
use tokio_tungstenite::tungstenite::Message;
use tracing::{info, warn};
use url::Url;

use crate::airhand::proto::{
    decode_ws_mux_frame, encode_quic_session_header, encode_ws_mux_frame, AIRHAND_ALPN,
    DATAGRAM_AUDIO, DATAGRAM_CONTROL, LANE_CONTROL, LANE_VIDEO_START, MEDIA_KIND_AUDIO,
    QUIC_HEADER_LEN, WS_FRAME_CLOSE, WS_FRAME_CONTROL_TEXT, WS_FRAME_DATAGRAM_AUD,
    WS_FRAME_DATAGRAM_CTRL, WS_FRAME_MEDIA_BINARY, WS_FRAME_OPEN,
};
use crate::config::Args;
use crate::module_runtime::spawn_tokio_thread;
use crate::version;
use crate::ws_redirect::connect_async_follow_redirects;

#[derive(Debug)]
struct SkipServerVerification;

impl rustls::client::danger::ServerCertVerifier for SkipServerVerification {
    fn verify_server_cert(
        &self,
        _end_entity: &rustls::pki_types::CertificateDer<'_>,
        _intermediates: &[rustls::pki_types::CertificateDer<'_>],
        _server_name: &rustls::pki_types::ServerName<'_>,
        _ocsp_response: &[u8],
        _now: rustls::pki_types::UnixTime,
    ) -> std::result::Result<rustls::client::danger::ServerCertVerified, rustls::Error> {
        Ok(rustls::client::danger::ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        _message: &[u8],
        _cert: &rustls::pki_types::CertificateDer<'_>,
        _dss: &rustls::DigitallySignedStruct,
    ) -> std::result::Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        Ok(rustls::client::danger::HandshakeSignatureValid::assertion())
    }

    fn verify_tls13_signature(
        &self,
        _message: &[u8],
        _cert: &rustls::pki_types::CertificateDer<'_>,
        _dss: &rustls::DigitallySignedStruct,
    ) -> std::result::Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        Ok(rustls::client::danger::HandshakeSignatureValid::assertion())
    }

    #[allow(deprecated)]
    fn supported_verify_schemes(&self) -> Vec<rustls::SignatureScheme> {
        rustls::crypto::ring::default_provider()
            .signature_verification_algorithms
            .supported_schemes()
    }
}

#[allow(deprecated)]
fn build_quic_client_config() -> Result<quinn::ClientConfig> {
    let mut tls = rustls::ClientConfig::builder_with_provider(Arc::new(
        rustls::crypto::ring::default_provider(),
    ))
    .with_protocol_versions(&[&rustls::version::TLS13])?
    .dangerous()
    .with_custom_certificate_verifier(Arc::new(SkipServerVerification))
    .with_no_client_auth();
    tls.alpn_protocols = vec![AIRHAND_ALPN.to_vec()];

    let mut transport = quinn::TransportConfig::default();
    transport.keep_alive_interval(Some(Duration::from_secs(15)));
    transport.max_idle_timeout(Some(Duration::from_secs(60).try_into()?));

    let mut cfg = quinn::ClientConfig::new(Arc::new(QuicClientConfig::try_from(tls)?));
    cfg.transport_config(Arc::new(transport));
    Ok(cfg)
}

fn server_endpoints(raw: &str) -> Vec<String> {
    raw.split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .collect()
}

fn resolve_quic_target(args: &Args) -> Result<(SocketAddr, String)> {
    let port = args.airhand_quic_port;
    if port == 0 {
        return Err(anyhow!("airhand QUIC disabled (port=0)"));
    }
    let mut last_err = anyhow!("no usable server endpoint for airhand QUIC");
    for ep in server_endpoints(&args.server) {
        let normalized = if ep.contains("://") {
            ep.clone()
        } else {
            format!("https://{ep}")
        };
        let Ok(parsed) = Url::parse(&normalized) else {
            continue;
        };
        let Some(host) = parsed.host_str() else {
            continue;
        };
        let host = host.trim_matches(|c| c == '[' || c == ']').to_string();
        match (host.as_str(), port).to_socket_addrs() {
            Ok(mut addrs) => {
                if let Some(addr) = addrs.next() {
                    return Ok((addr, host));
                }
            }
            Err(err) => last_err = err.into(),
        }
    }
    Err(last_err)
}

fn build_airhand_ws_url(args: &Args, device_id: &str) -> Result<Url> {
    let ws_ep = server_endpoints(&args.server)
        .into_iter()
        .find(|e| e.starts_with("ws://") || e.starts_with("wss://"))
        .ok_or_else(|| anyhow!("no ws:// or wss:// endpoint in {}", args.server))?;
    let mut url = Url::parse(&ws_ep).with_context(|| format!("parse server url {ws_ep}"))?;
    let base_path = url.path().trim_end_matches('/');
    let next_path = if let Some(prefix) = base_path.strip_suffix("/ws") {
        format!("{prefix}/airhand-tunnel")
    } else if base_path.is_empty() {
        "/airhand-tunnel".to_string()
    } else {
        format!("{base_path}/airhand-tunnel")
    };
    url.set_path(&next_path);
    url.set_query(None);
    {
        let mut pairs = url.query_pairs_mut();
        pairs.append_pair("device", device_id);
        pairs.append_pair("deviceIdentity", &args.device_identity);
        pairs.append_pair("reconnectProof", &args.reconnect_proof);
        pairs.append_pair("codecs", "h264");
        pairs.append_pair(
            "audio",
            if super::audio::supported() {
                "true"
            } else {
                "false"
            },
        );
    }
    Ok(url)
}

async fn write_len_prefixed<W: AsyncWriteExt + Unpin>(w: &mut W, payload: &[u8]) -> Result<()> {
    let len = (payload.len() as u32).to_le_bytes();
    w.write_all(&len).await?;
    if !payload.is_empty() {
        w.write_all(payload).await?;
    }
    Ok(())
}

async fn read_len_prefixed<R: AsyncReadExt + Unpin>(r: &mut R, max_len: usize) -> Result<Vec<u8>> {
    let mut hdr = [0u8; 4];
    r.read_exact(&mut hdr).await?;
    let len = u32::from_le_bytes(hdr) as usize;
    if len > max_len {
        return Err(anyhow!("frame too large: {len}"));
    }
    let mut buf = vec![0u8; len];
    if len > 0 {
        r.read_exact(&mut buf).await?;
    }
    Ok(buf)
}

struct TunnelWorker {
    stop_tx: watch::Sender<bool>,
    _thread: std::thread::JoinHandle<()>,
}

impl TunnelWorker {
    fn stop(self) {
        let _ = self.stop_tx.send(true);
        drop(self._thread);
    }
}

fn spawn_worker(args: Args, device_id: String, local_airhand_addr: SocketAddr) -> TunnelWorker {
    let (stop_tx, mut stop_rx) = watch::channel(false);
    let thread = spawn_tokio_thread("rdev-airhand-tunnel", async move {
        let mut backoff_secs = 2u64;
        loop {
            if *stop_rx.borrow() {
                break;
            }
            let started = Instant::now();
            tokio::select! {
                _ = run_once(&args, &device_id, local_airhand_addr) => {
                    if started.elapsed() > Duration::from_secs(20) {
                        backoff_secs = 2;
                    } else {
                        backoff_secs = (backoff_secs * 2).min(30);
                    }
                }
                _ = stop_rx.changed() => break,
            }
            tokio::select! {
                _ = tokio::time::sleep(Duration::from_secs(backoff_secs)) => {}
                _ = stop_rx.changed() => break,
            }
        }
    });
    TunnelWorker {
        stop_tx,
        _thread: thread,
    }
}

pub fn spawn_supervisor(
    args: Args,
    mut device_rx: watch::Receiver<Option<String>>,
    local_airhand_addr: Option<SocketAddr>,
) -> Option<std::thread::JoinHandle<()>> {
    if args.no_desktop || args.no_airhand {
        return None;
    }
    let local_addr = local_airhand_addr?;
    Some(spawn_tokio_thread(
        "rdev-airhand-tunnel-supervisor",
        async move {
            let mut current_device: Option<String> = None;
            let mut worker: Option<TunnelWorker> = None;
            loop {
                let next_device = device_rx.borrow().clone();
                if next_device != current_device {
                    current_device = next_device.clone();
                    if let Some(handle) = worker.take() {
                        handle.stop();
                    }
                    if let Some(device_id) = next_device {
                        worker = Some(spawn_worker(args.clone(), device_id, local_addr));
                    }
                }
                if device_rx.changed().await.is_err() {
                    break;
                }
            }
            if let Some(handle) = worker.take() {
                handle.stop();
            }
        },
    ))
}

async fn run_once(args: &Args, device_id: &str, local_airhand_addr: SocketAddr) {
    match connect_quic_once(args, device_id, local_airhand_addr).await {
        Ok(()) => {}
        Err(quic_err) => {
            warn!("airhand QUIC unavailable ({quic_err:#}); trying WS fallback");
            if let Err(ws_err) = connect_ws_fallback_once(args, device_id, local_airhand_addr).await
            {
                warn!("airhand WS fallback disconnected: {ws_err:#}");
            }
        }
    }
}

async fn connect_quic_once(
    args: &Args,
    device_id: &str,
    local_airhand_addr: SocketAddr,
) -> Result<()> {
    let (target_addr, server_name) = resolve_quic_target(args)?;
    let bind_addr: SocketAddr = if target_addr.is_ipv6() {
        "[::]:0".parse()?
    } else {
        "0.0.0.0:0".parse()?
    };
    let mut endpoint = quinn::Endpoint::client(bind_addr)?;
    endpoint.set_default_client_config(build_quic_client_config()?);

    let conn = tokio::time::timeout(
        Duration::from_secs(5),
        endpoint.connect(target_addr, &server_name)?,
    )
    .await
    .context("airhand QUIC connect timeout")??;

    let (mut sig_tx, mut sig_rx) = conn.open_bi().await?;
    let auth_payload = json!({
        "type": "auth",
        "deviceId": device_id,
        "deviceIdentity": args.device_identity,
        "reconnectProof": args.reconnect_proof,
        "codecs": ["h264"],
        "audio": super::audio::supported(),
        "version": version::client_version(),
    })
    .to_string();
    write_len_prefixed(&mut sig_tx, auth_payload.as_bytes()).await?;
    let ack_raw = tokio::time::timeout(
        Duration::from_secs(5),
        read_len_prefixed(&mut sig_rx, 64 * 1024),
    )
    .await
    .context("airhand QUIC auth ack timeout")??;
    let ack_val: serde_json::Value = serde_json::from_slice(&ack_raw)?;
    if ack_val.get("type").and_then(|v| v.as_str()) != Some("auth_ok") {
        return Err(anyhow!(
            "airhand QUIC auth rejected: {}",
            String::from_utf8_lossy(&ack_raw)
        ));
    }
    info!("Airhand QUIC connected to {target_addr} (local={local_airhand_addr})");

    let sessions: Arc<tokio::sync::Mutex<HashMap<u64, mpsc::Sender<Message>>>> =
        Arc::new(tokio::sync::Mutex::new(HashMap::new()));

    let conn_uni = conn.clone();
    let sessions_uni = Arc::clone(&sessions);
    let uni_task = tokio::spawn(async move {
        while let Ok(mut recv) = conn_uni.accept_uni().await {
            let sessions_map = Arc::clone(&sessions_uni);
            tokio::spawn(async move {
                let mut hdr = [0u8; QUIC_HEADER_LEN];
                if recv.read_exact(&mut hdr).await.is_err() {
                    return;
                }
                let sid = u64::from_le_bytes(hdr[..8].try_into().unwrap());
                let lane = hdr[8];
                if lane != LANE_CONTROL {
                    return;
                }
                while let Ok(payload) = read_len_prefixed(&mut recv, 2 * 1024 * 1024).await {
                    let tx_opt = sessions_map.lock().await.get(&sid).cloned();
                    if let Some(tx) = tx_opt {
                        if let Ok(text) = String::from_utf8(payload) {
                            let _ = tx.send(Message::Text(text.into())).await;
                        }
                    } else {
                        break;
                    }
                }
            });
        }
    });

    let conn_dg = conn.clone();
    let sessions_dg = Arc::clone(&sessions);
    let dg_task = tokio::spawn(async move {
        while let Ok(dg) = conn_dg.read_datagram().await {
            if dg.len() <= QUIC_HEADER_LEN {
                continue;
            }
            let sid = u64::from_le_bytes(dg[..8].try_into().unwrap());
            let kind = dg[8];
            if kind == DATAGRAM_CONTROL {
                let tx_opt = sessions_dg.lock().await.get(&sid).cloned();
                if let Some(tx) = tx_opt {
                    let _ = tx.try_send(Message::Binary(dg[QUIC_HEADER_LEN..].to_vec().into()));
                }
            }
        }
    });

    loop {
        let raw = match read_len_prefixed(&mut sig_rx, 64 * 1024).await {
            Ok(b) => b,
            Err(_) => break,
        };
        let msg: serde_json::Value = match serde_json::from_slice(&raw) {
            Ok(v) => v,
            Err(_) => continue,
        };
        let mtype = msg.get("type").and_then(|v| v.as_str()).unwrap_or("");
        let sid = msg.get("sessionId").and_then(|v| v.as_u64()).unwrap_or(0);
        if sid == 0 {
            continue;
        }
        match mtype {
            "open" => {
                let (to_local_tx, to_local_rx) = mpsc::channel::<Message>(128);
                sessions.lock().await.insert(sid, to_local_tx);
                let conn_s = conn.clone();
                let sessions_s = Arc::clone(&sessions);
                tokio::spawn(async move {
                    let _ = bridge_quic_session(sid, conn_s, local_airhand_addr, to_local_rx).await;
                    sessions_s.lock().await.remove(&sid);
                });
            }
            "close" => {
                sessions.lock().await.remove(&sid);
            }
            _ => {}
        }
    }

    uni_task.abort();
    dg_task.abort();
    sessions.lock().await.clear();
    conn.close(0u32.into(), b"bye");
    Ok(())
}

async fn next_local_message<S>(
    socket: &mut tokio_tungstenite::WebSocketStream<S>,
    commands: &mut mpsc::Receiver<Message>,
) -> Option<Message>
where
    S: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin,
{
    loop {
        tokio::select! {
            command = commands.recv() => {
                let message = command?;
                socket.send(message).await.ok()?;
            }
            message = socket.next() => return message?.ok(),
        }
    }
}

async fn bridge_quic_session(
    sid: u64,
    conn: quinn::Connection,
    local_airhand_addr: SocketAddr,
    mut from_server_rx: mpsc::Receiver<Message>,
) -> Result<()> {
    let url = format!("ws://{local_airhand_addr}");
    let (mut local_ws, _) = tokio_tungstenite::connect_async(&url).await?;

    let mut ctrl_uni = conn.open_uni().await?;
    ctrl_uni
        .write_all(&encode_quic_session_header(sid, LANE_CONTROL))
        .await?;

    while let Some(msg) = next_local_message(&mut local_ws, &mut from_server_rx).await {
        match msg {
            Message::Text(txt) => {
                if write_len_prefixed(&mut ctrl_uni, txt.as_bytes())
                    .await
                    .is_err()
                {
                    break;
                }
            }
            Message::Binary(bin) if bin.first() == Some(&MEDIA_KIND_AUDIO) => {
                let mut datagram = Vec::with_capacity(QUIC_HEADER_LEN + bin.len());
                datagram.extend_from_slice(&encode_quic_session_header(sid, DATAGRAM_AUDIO));
                datagram.extend_from_slice(&bin);
                let _ = conn.send_datagram(datagram.into());
            }
            Message::Binary(bin) => {
                let conn_f = conn.clone();
                tokio::spawn(async move {
                    if let Ok(mut uni) = conn_f.open_uni().await {
                        let stream_idx = if bin.len() >= 13 && bin[0] == 1 {
                            bin[12].min(3)
                        } else {
                            0
                        };
                        let hdr = encode_quic_session_header(sid, LANE_VIDEO_START + stream_idx);
                        if uni.write_all(&hdr).await.is_ok()
                            && write_len_prefixed(&mut uni, &bin).await.is_ok()
                        {
                            let _ = uni.finish();
                        }
                    }
                });
            }
            Message::Close(_) => break,
            _ => {}
        }
    }

    let _ = ctrl_uni.finish();
    Ok(())
}

async fn connect_ws_fallback_once(
    args: &Args,
    device_id: &str,
    local_airhand_addr: SocketAddr,
) -> Result<()> {
    let ws_url = build_airhand_ws_url(args, device_id)?;
    info!(
        "connecting Airhand WS fallback to {}://{}{}; local={local_airhand_addr}",
        ws_url.scheme(),
        ws_url.host_str().unwrap_or("unknown"),
        ws_url.path()
    );
    let (ws_stream, _) = tokio::time::timeout(
        Duration::from_secs(12),
        connect_async_follow_redirects(ws_url.as_str(), 5),
    )
    .await
    .context("airhand WS fallback connect timeout")?
    .context("connect airhand WS fallback")?;

    let (mut ws_tx, mut ws_rx) = ws_stream.split();
    let (out_tx, mut out_rx) = mpsc::channel::<Message>(256);

    let writer = tokio::spawn(async move {
        while let Some(msg) = out_rx.recv().await {
            if ws_tx.send(msg).await.is_err() {
                break;
            }
        }
    });

    let mut sessions: HashMap<u64, mpsc::Sender<Message>> = HashMap::new();
    while let Some(Ok(msg)) = ws_rx.next().await {
        match msg {
            Message::Binary(bin) => {
                let Some((ft, sid, payload)) = decode_ws_mux_frame(&bin) else {
                    continue;
                };
                match ft {
                    WS_FRAME_OPEN => {
                        let (to_local_tx, mut to_local_rx) = mpsc::channel::<Message>(128);
                        sessions.insert(sid, to_local_tx);
                        let out_s = out_tx.clone();
                        tokio::spawn(async move {
                            let url = format!("ws://{local_airhand_addr}");
                            let Ok((mut local_ws, _)) =
                                tokio_tungstenite::connect_async(&url).await
                            else {
                                let _ = out_s
                                    .send(Message::Binary(
                                        encode_ws_mux_frame(WS_FRAME_CLOSE, sid, &[]).into(),
                                    ))
                                    .await;
                                return;
                            };
                            while let Some(m) =
                                next_local_message(&mut local_ws, &mut to_local_rx).await
                            {
                                match m {
                                    Message::Text(t) => {
                                        if out_s
                                            .send(Message::Binary(
                                                encode_ws_mux_frame(
                                                    WS_FRAME_CONTROL_TEXT,
                                                    sid,
                                                    t.as_bytes(),
                                                )
                                                .into(),
                                            ))
                                            .await
                                            .is_err()
                                        {
                                            break;
                                        }
                                    }
                                    Message::Binary(b) => {
                                        let ft = if b.first() == Some(&MEDIA_KIND_AUDIO) {
                                            WS_FRAME_DATAGRAM_AUD
                                        } else {
                                            WS_FRAME_MEDIA_BINARY
                                        };
                                        let _ = out_s.try_send(Message::Binary(
                                            encode_ws_mux_frame(ft, sid, &b).into(),
                                        ));
                                    }
                                    Message::Close(_) => break,
                                    _ => {}
                                }
                            }
                            let _ = out_s
                                .send(Message::Binary(
                                    encode_ws_mux_frame(WS_FRAME_CLOSE, sid, &[]).into(),
                                ))
                                .await;
                        });
                    }
                    WS_FRAME_CONTROL_TEXT => {
                        if let Some(tx) = sessions.get(&sid) {
                            if let Ok(text) = String::from_utf8(payload.to_vec()) {
                                let _ = tx.try_send(Message::Text(text.into()));
                            }
                        }
                    }
                    WS_FRAME_DATAGRAM_CTRL => {
                        if let Some(tx) = sessions.get(&sid) {
                            let _ = tx.try_send(Message::Binary(payload.to_vec().into()));
                        }
                    }
                    WS_FRAME_CLOSE => {
                        sessions.remove(&sid);
                    }
                    _ => {}
                }
            }
            Message::Ping(p) => {
                let _ = out_tx.try_send(Message::Pong(p));
            }
            Message::Close(_) => break,
            _ => {}
        }
    }

    sessions.clear();
    drop(out_tx);
    let _ = writer.await;
    Ok(())
}

#[cfg(test)]
mod session_tests {
    use super::*;
    use tokio_tungstenite::{tungstenite::protocol::Role, WebSocketStream};

    #[tokio::test]
    async fn closing_session_releases_idle_capture_socket() {
        let (a, b) = tokio::io::duplex(1024);
        let mut bridge = WebSocketStream::from_raw_socket(a, Role::Client, None).await;
        let mut capture = WebSocketStream::from_raw_socket(b, Role::Server, None).await;
        let (tx, mut rx) = mpsc::channel(1);
        let task = tokio::spawn(async move {
            while next_local_message(&mut bridge, &mut rx).await.is_some() {}
        });
        tokio::time::timeout(Duration::from_secs(2), async {
            tx.send(Message::Text("hello".into())).await.unwrap();
            assert_eq!(
                capture.next().await.unwrap().unwrap().to_text().unwrap(),
                "hello"
            );
            drop(tx);
            task.await.unwrap();
            assert!(!matches!(capture.next().await, Some(Ok(_))));
        })
        .await
        .expect("an idle local capture socket must not outlive the session");
    }
}
