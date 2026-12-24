//! Local loopback Airhand WebSocket host (`127.0.0.1:1901` by default).
//!
//! Each connected WebSocket represents one active Airhand remote desktop session.

use std::net::SocketAddr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use anyhow::Result;
use futures_util::{SinkExt, StreamExt};
use serde_json::json;
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::Message;
use tracing::{info, warn};

use crate::airhand::capture::{
    read_host_clipboard, write_host_clipboard, DesktopInputEvent, RawDesktopBackend,
};
use crate::airhand::encoder::AirhandH264Encoder;
use crate::airhand::flow::FlowController;
use crate::airhand::proto::{
    decode_frame_ack, encode_cursor_packet, encode_video_packet, AirhandClientMsg,
    AirhandInputEvent, QualitySettings, VideoPacketHeader, CODEC_H264,
};
use crate::config::Args;

pub struct AirhandLocalService {
    bind_addr: SocketAddr,
    stop: Arc<AtomicBool>,
}

impl AirhandLocalService {
    pub fn bind_addr(&self) -> SocketAddr {
        self.bind_addr
    }
}

impl Drop for AirhandLocalService {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
    }
}

fn candidate_addrs(requested: SocketAddr) -> Vec<SocketAddr> {
    let mut out = vec![requested];
    for port in 1901..=1920 {
        if port != requested.port() {
            out.push(SocketAddr::new(requested.ip(), port));
        }
    }
    out
}

pub fn start(args: &Args) -> Option<AirhandLocalService> {
    if args.no_desktop || args.no_airhand {
        return None;
    }
    let requested: SocketAddr = args
        .airhand_local
        .trim()
        .parse()
        .ok()
        .unwrap_or_else(|| SocketAddr::from(([127, 0, 0, 1], 1901)));
    start_with_candidates(candidate_addrs(requested))
}

fn start_with_candidates(candidates: Vec<SocketAddr>) -> Option<AirhandLocalService> {
    let std_listener = candidates
        .into_iter()
        .find_map(|addr| std::net::TcpListener::bind(addr).ok())?;
    let bind_addr = std_listener.local_addr().ok()?;
    let _ = std_listener.set_nonblocking(true);
    let stop = Arc::new(AtomicBool::new(false));
    let stop_bg = Arc::clone(&stop);

    std::thread::Builder::new()
        .name("rdev-airhand-host".into())
        .spawn(move || {
            let rt = match tokio::runtime::Builder::new_multi_thread()
                .worker_threads(2)
                .enable_all()
                .build()
            {
                Ok(rt) => rt,
                Err(e) => {
                    warn!("airhand runtime init failed: {e}");
                    return;
                }
            };
            rt.block_on(async move {
                let listener = match TcpListener::from_std(std_listener) {
                    Ok(l) => l,
                    Err(e) => {
                        warn!("airhand listener failed: {e}");
                        return;
                    }
                };
                info!("Airhand desktop host listening on {bind_addr}");
                while !stop_bg.load(Ordering::Relaxed) {
                    match tokio::time::timeout(Duration::from_millis(500), listener.accept()).await
                    {
                        Ok(Ok((stream, _peer))) => {
                            let stop_sess = Arc::clone(&stop_bg);
                            tokio::spawn(async move {
                                if let Err(e) = handle_session_ws(stream, stop_sess).await {
                                    warn!("airhand local session ended: {e:#}");
                                }
                            });
                        }
                        Ok(Err(_)) => break,
                        Err(_) => continue,
                    }
                }
            });
        })
        .ok()?;

    Some(AirhandLocalService { bind_addr, stop })
}

enum SessionCmd {
    Quality(QualitySettings),
    ForceKeyframe,
    Display(String),
    Input(Vec<AirhandInputEvent>),
    Ack { seq: u32, capture_us: u64 },
}

async fn handle_session_ws(stream: TcpStream, global_stop: Arc<AtomicBool>) -> Result<()> {
    let _ = stream.set_nodelay(true);
    let ws = tokio_tungstenite::accept_async(stream).await?;
    let (mut ws_tx, mut ws_rx) = ws.split();

    let (out_tx, mut out_rx) = mpsc::channel::<Message>(128);
    let (cmd_tx, cmd_rx) = std::sync::mpsc::sync_channel::<SessionCmd>(256);
    let sess_stop = Arc::new(AtomicBool::new(false));

    let capture_stop = Arc::clone(&sess_stop);
    let capture_global_stop = Arc::clone(&global_stop);
    let capture_out = out_tx.clone();
    std::thread::Builder::new()
        .name("rdev-airhand-session".into())
        .spawn(move || {
            run_capture_loop(capture_stop, capture_global_stop, cmd_rx, capture_out);
        })?;

    let writer_stop = Arc::clone(&sess_stop);
    let writer = tokio::spawn(async move {
        while let Some(msg) = out_rx.recv().await {
            if ws_tx.send(msg).await.is_err() {
                break;
            }
        }
        writer_stop.store(true, Ordering::SeqCst);
    });

    let mut audio_subscription = None;
    while let Some(Ok(msg)) = ws_rx.next().await {
        if sess_stop.load(Ordering::Relaxed) || global_stop.load(Ordering::Relaxed) {
            break;
        }
        match msg {
            Message::Text(txt) => {
                if let Ok(parsed) = serde_json::from_str::<AirhandClientMsg>(txt.as_str()) {
                    match parsed {
                        AirhandClientMsg::Hello { quality, .. } => {
                            if let Some(q) = quality {
                                let _ = cmd_tx.try_send(SessionCmd::Quality(q));
                            }
                            let _ = cmd_tx.try_send(SessionCmd::ForceKeyframe);
                        }
                        AirhandClientMsg::Quality { quality } => {
                            let _ = cmd_tx.try_send(SessionCmd::Quality(quality));
                        }
                        AirhandClientMsg::Audio { enabled } => {
                            if enabled && audio_subscription.is_none() {
                                match super::audio::subscribe(out_tx.clone()) {
                                    Ok(subscription) => audio_subscription = Some(subscription),
                                    Err(e) => {
                                        let _ = out_tx.try_send(Message::Text(
                                            json!({
                                                "type": "audio",
                                                "state": "error",
                                                "message": e.to_string(),
                                            })
                                            .to_string()
                                            .into(),
                                        ));
                                    }
                                }
                            } else if !enabled {
                                audio_subscription = None;
                                let _ = out_tx.try_send(Message::Text(
                                    json!({"type": "audio", "state": "off"}).to_string().into(),
                                ));
                            }
                        }
                        AirhandClientMsg::Keyframe => {
                            let _ = cmd_tx.try_send(SessionCmd::ForceKeyframe);
                        }
                        AirhandClientMsg::Display { source, .. } => {
                            let _ = cmd_tx.try_send(SessionCmd::Display(source));
                        }
                        AirhandClientMsg::Input { events } => {
                            let _ = cmd_tx.try_send(SessionCmd::Input(events));
                        }
                        AirhandClientMsg::Clipboard { action, text } => {
                            let out = out_tx.clone();
                            tokio::spawn(async move {
                                if action == "set" || action == "write" {
                                    let _ = write_host_clipboard(&text).await;
                                } else if action == "get" || action == "read" {
                                    if let Ok(cur) = read_host_clipboard().await {
                                        let _ = out
                                            .send(Message::Text(
                                                json!({
                                                    "type": "clipboard",
                                                    "text": cur,
                                                })
                                                .to_string()
                                                .into(),
                                            ))
                                            .await;
                                    }
                                }
                            });
                        }
                        AirhandClientMsg::Ping { t } => {
                            let _ = out_tx.try_send(Message::Text(
                                json!({ "type": "pong", "t": t }).to_string().into(),
                            ));
                        }
                    }
                }
            }
            Message::Binary(bin) => {
                if let Some(ack) = decode_frame_ack(&bin) {
                    let _ = cmd_tx.try_send(SessionCmd::Ack {
                        seq: ack.seq,
                        capture_us: ack.capture_us,
                    });
                }
            }
            Message::Close(_) => break,
            _ => {}
        }
    }

    sess_stop.store(true, Ordering::SeqCst);
    drop(audio_subscription);
    drop(out_tx);
    let _ = writer.await;
    Ok(())
}

fn now_micros() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_micros() as u64)
        .unwrap_or(0)
}

fn fnv1a_sample_hash(rgb: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    let step = (rgb.len() / 4096).max(16);
    let mut i = 0usize;
    while i < rgb.len() {
        h ^= rgb[i] as u64;
        h = h.wrapping_mul(0x100000001b3);
        i += step;
    }
    h
}

fn run_capture_loop(
    stop: Arc<AtomicBool>,
    global_stop: Arc<AtomicBool>,
    cmd_rx: std::sync::mpsc::Receiver<SessionCmd>,
    out_tx: mpsc::Sender<Message>,
) {
    let mut backend = match RawDesktopBackend::open() {
        Ok(b) => b,
        Err(e) => {
            let _ = out_tx.blocking_send(Message::Text(
                json!({
                    "type": "error",
                    "message": format!("Airhand capture initialization failed: {e}"),
                })
                .to_string()
                .into(),
            ));
            return;
        }
    };

    let mut quality = QualitySettings::default();
    let mut source = String::from("auto");
    let mut encoder = AirhandH264Encoder::new(quality.bitrate_kbps, quality.fps);
    let mut flow = FlowController::new(quality.bitrate_kbps, quality.adaptive);

    let _ = out_tx.blocking_send(Message::Text(
        json!({
            "type": "hello",
            "codec": "h264",
            "codecs": ["h264"],
            "encoder": "openh264-screen",
            "displays": backend.sources(),
            "quality": quality,
        })
        .to_string()
        .into(),
    ));

    let init_cursor = encode_cursor_packet(true, false, 0, false, None);
    let _ = out_tx.try_send(Message::Binary(init_cursor.into()));

    let mut seq: u32 = 0;
    let mut force_keyframe = true;
    let mut last_hash: u64 = 0;
    let mut last_frame_sent = Instant::now() - Duration::from_secs(10);
    let mut last_stats_sent = Instant::now();
    let mut frames_in_window: u32 = 0;
    let mut last_bounds = (0i32, 0i32, 1920i32, 1080i32);
    let mut last_mouse_px = (960i32, 540i32);

    while !stop.load(Ordering::Relaxed) && !global_stop.load(Ordering::Relaxed) {
        let tick_start = Instant::now();

        while let Ok(cmd) = cmd_rx.try_recv() {
            match cmd {
                SessionCmd::Quality(q) => {
                    quality.fps = q.fps.clamp(10, 120);
                    quality.bitrate_kbps = q.bitrate_kbps.clamp(600, 50_000);
                    quality.max_short = q.max_short;
                    quality.adaptive = q.adaptive;
                    quality.draw_cursor = q.draw_cursor;
                    quality.video_paused = q.video_paused;
                    flow.set_target(quality.bitrate_kbps, quality.adaptive);
                    encoder.update_params(flow.current_bitrate_kbps(), quality.fps);
                    force_keyframe = true;
                }
                SessionCmd::ForceKeyframe => {
                    force_keyframe = true;
                }
                SessionCmd::Display(src) => {
                    source = src;
                    force_keyframe = true;
                    last_hash = 0;
                }
                SessionCmd::Ack {
                    seq: aseq,
                    capture_us,
                } => {
                    flow.on_ack(aseq, capture_us, now_micros());
                }
                SessionCmd::Input(events) => {
                    for ev in events {
                        dispatch_airhand_input(&mut backend, last_bounds, &mut last_mouse_px, ev);
                    }
                }
            }
        }

        if !quality.video_paused {
            if let Ok((rgb, bounds)) = backend.capture_rgb(&source) {
                last_bounds = bounds;
                let h = fnv1a_sample_hash(rgb.as_raw());
                let now_us = now_micros();
                let idle_keepalive = last_frame_sent.elapsed() >= Duration::from_secs(3);
                let changed = force_keyframe || h != last_hash || idle_keepalive;

                if changed && flow.can_send(now_us, force_keyframe) {
                    encoder.update_params(flow.current_bitrate_kbps(), quality.fps);
                    if let Ok(encoded) = encoder.encode_rgb(&rgb, quality.max_short, force_keyframe)
                    {
                        if !encoded.data.is_empty() {
                            seq = seq.wrapping_add(1);
                            let hdr = VideoPacketHeader {
                                seq,
                                stream: 0,
                                keyframe: encoded.keyframe,
                                codec: CODEC_H264,
                                width: encoded.width,
                                height: encoded.height,
                                capture_us: now_us,
                            };
                            let pkt = encode_video_packet(&hdr, &encoded.data);
                            let pkt_len = pkt.len();
                            match out_tx.try_send(Message::Binary(pkt.into())) {
                                Ok(()) => {
                                    flow.on_frame_sent(seq, pkt_len, now_us);
                                    last_hash = h;
                                    last_frame_sent = Instant::now();
                                    force_keyframe = false;
                                    frames_in_window += 1;
                                }
                                Err(mpsc::error::TrySendError::Closed(_)) => break,
                                Err(mpsc::error::TrySendError::Full(_)) => {
                                    force_keyframe = true;
                                }
                            }
                        }
                    }
                }
            }
        }

        if last_stats_sent.elapsed() >= Duration::from_secs(1) {
            let elapsed_s = last_stats_sent.elapsed().as_secs_f64().max(0.001);
            let fps_actual = (frames_in_window as f64 / elapsed_s).round() as u32;
            let _ = out_tx.try_send(Message::Text(
                json!({
                    "type": "stats",
                    "fps": fps_actual,
                    "bitrateKbps": flow.current_bitrate_kbps(),
                    "rttMs": (flow.rtt_ms() * 10.0).round() / 10.0,
                    "skipped": flow.skipped_frames(),
                    "codec": "h264",
                    "encoder": "openh264-screen",
                })
                .to_string()
                .into(),
            ));
            frames_in_window = 0;
            last_stats_sent = Instant::now();
        }

        let target_interval = Duration::from_micros(1_000_000 / quality.fps.clamp(10, 120) as u64);
        let spent = tick_start.elapsed();
        if spent < target_interval {
            std::thread::sleep((target_interval - spent).min(Duration::from_millis(25)));
        }
    }

    backend.release_all(last_bounds);
}

fn dispatch_airhand_input(
    backend: &mut RawDesktopBackend,
    bounds: (i32, i32, i32, i32),
    last_mouse_px: &mut (i32, i32),
    ev: AirhandInputEvent,
) {
    let (_, _, bw, bh) = bounds;
    let w = bw.max(1);
    let h = bh.max(1);
    match ev {
        AirhandInputEvent::MouseMove { x, y, .. } => {
            let px = ((x.clamp(0.0, 1.0)) * ((w - 1).max(1) as f64)).round() as i32;
            let py = ((y.clamp(0.0, 1.0)) * ((h - 1).max(1) as f64)).round() as i32;
            *last_mouse_px = (px, py);
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: "mouse_move".into(),
                    x: px,
                    y: py,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::MouseDelta { dx, dy } => {
            let px = (last_mouse_px.0 + dx).clamp(0, w - 1);
            let py = (last_mouse_px.1 + dy).clamp(0, h - 1);
            *last_mouse_px = (px, py);
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: "mouse_move".into(),
                    x: px,
                    y: py,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::MouseButton { button, down } => {
            let btn = match button.as_str() {
                "right" => 2,
                "middle" => 1,
                _ => 0,
            };
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: if down { "mouse_down" } else { "mouse_up" }.into(),
                    x: last_mouse_px.0,
                    y: last_mouse_px.1,
                    button: btn,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::Wheel { dx, dy } => {
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: "wheel".into(),
                    x: last_mouse_px.0,
                    y: last_mouse_px.1,
                    delta_x: dx,
                    delta_y: dy,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::Key { code, key, down } => {
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: if down { "key_down" } else { "key_up" }.into(),
                    code,
                    key,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::Text { text } => {
            backend.inject_input(
                bounds,
                &DesktopInputEvent {
                    ev_type: "text".into(),
                    text,
                    ..Default::default()
                },
            );
        }
        AirhandInputEvent::ReleaseAll => {
            backend.release_all(bounds);
        }
    }
}
