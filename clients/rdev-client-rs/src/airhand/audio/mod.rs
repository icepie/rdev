//! System-output capture and Opus packetization, adapted from Airhand (MIT, sqlpxc).
//! See LICENSE in this directory. Capture is shared by active listening sessions.

#[cfg(target_os = "linux")]
mod pulse;
#[cfg(windows)]
mod wasapi;
#[cfg(target_os = "linux")]
use pulse as backend;
#[cfg(windows)]
use wasapi as backend;

use super::proto::encode_audio_packet;
use anyhow::Result;
use serde_json::json;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, LazyLock, Mutex, Weak};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::Message;

const AUDIO_SAMPLE_RATE: u32 = 48_000;
const AUDIO_CHANNELS: u8 = 2;
const AUDIO_FRAME_MS: u32 = 20;
// Keep the entire packet small enough for a QUIC datagram.
const MAX_OPUS_PACKET: usize = 960;

pub const fn supported() -> bool {
    cfg!(any(windows, target_os = "linux"))
}

/// 每帧每声道的采样数（20 ms = 960）
pub const FRAME_SAMPLES: usize = (AUDIO_SAMPLE_RATE / 1000 * AUDIO_FRAME_MS) as usize;
const CHANNELS: usize = AUDIO_CHANNELS as usize;
/// 立体声 96 kbps：音乐也基本听不出损失，只占 1080p 视频码率的零头
const BITRATE: i32 = 96_000;
/// 峰值低于 -90 dBFS（16 位 PCM 的 1 LSB）视为静音。有些设备环回采集到的是系统音量调节之后的声音，
/// 音量调得很低时有效声音也可能只有 -70 dBFS 左右，所以阈值只排除数字静音/抖动噪声
const SILENCE_PEAK: f32 = 1.0 / 32768.0;
/// 声音停下后再多发 300 ms，说话的短暂停顿不会让控制端反复重新缓冲
const HANGOVER_FRAMES: u32 = 15;
/// 采集端这么久没有数据（没有任何程序在播放）就把缓冲里剩下的半帧补零发出去
const IDLE_FLUSH: Duration = Duration::from_millis(60);

// ───────────────────────────── 编码 ─────────────────────────────

/// 把 48 kHz 立体声交错 PCM 切成 20 ms 一帧编码为 Opus，并去掉静音段。
pub struct Packetizer {
    enc: opus::Encoder,
    /// 编码器前瞻：解码输出比输入晚这么久
    lookahead: Duration,
    pcm: Vec<f32>,
    /// `pcm[0]` 的采集时间
    t0: Option<Instant>,
    frame: Vec<f32>,
    out: Vec<u8>,
    /// 连续静音帧数
    quiet: u32,
    /// 当前是否在发包
    active: bool,
}

/// 每产生一个 Opus 包调用一次：`(包, 是否为静音后的第一包, 解码后第一个采样对应的采集时间)`
pub type Emit<'a> = dyn FnMut(&[u8], bool, Instant) + 'a;

fn frames_dur(frames: usize) -> Duration {
    Duration::from_secs_f64(frames as f64 / AUDIO_SAMPLE_RATE as f64)
}

impl Packetizer {
    pub fn new() -> Result<Self> {
        let mut enc = opus::Encoder::new(
            AUDIO_SAMPLE_RATE,
            opus::Channels::Stereo,
            opus::Application::Audio,
        )?;
        enc.set_bitrate(opus::Bitrate::Bits(BITRATE))?;
        enc.set_complexity(8)?;
        let lookahead = frames_dur(enc.get_lookahead()?.max(0) as usize);
        Ok(Self {
            enc,
            lookahead,
            pcm: Vec::with_capacity(FRAME_SAMPLES * CHANNELS * 4),
            t0: None,
            frame: vec![0.0; FRAME_SAMPLES * CHANNELS],
            // 编码器保证每包不超过这么大：加密之后正好放得进一个数据报（见 airhand_proto::media）
            out: vec![0; MAX_OPUS_PACKET],
            quiet: 0,
            active: false,
        })
    }

    /// 追加一段 PCM，`captured` 为这段数据第一个采样的采集时间（没有时按"刚刚采集完"估算）。
    pub fn push(&mut self, pcm: &[f32], captured: Option<Instant>, emit: &mut Emit) -> Result<()> {
        let held = self.pcm.len() / CHANNELS;
        match captured {
            // 以最新的时间戳为准重新对齐，误差不会累积
            Some(t) => self.t0 = Some(t.checked_sub(frames_dur(held)).unwrap_or(t)),
            None if self.t0.is_none() => {
                let now = Instant::now();
                self.t0 = Some(
                    now.checked_sub(frames_dur(held + pcm.len() / CHANNELS))
                        .unwrap_or(now),
                );
            }
            None => {}
        }
        self.pcm.extend_from_slice(pcm);
        let t0 = self.t0.unwrap_or_else(Instant::now);
        let n = FRAME_SAMPLES * CHANNELS;
        let mut off = 0;
        let mut result = Ok(());
        while self.pcm.len() - off >= n {
            self.frame.copy_from_slice(&self.pcm[off..off + n]);
            let t = t0 + frames_dur(off / CHANNELS);
            off += n;
            if let Err(e) = self.encode_frame(t, emit) {
                result = Err(e);
                break;
            }
        }
        self.pcm.drain(..off);
        self.t0 = Some(t0 + frames_dur(off / CHANNELS));
        result
    }

    /// 采集端暂时没有数据：把剩下的半帧补零发出去，再补一帧静音把编码器前瞻里的尾音送出，然后停止发包。
    pub fn flush(&mut self, emit: &mut Emit) -> Result<()> {
        let mut t = self.t0.take().unwrap_or_else(Instant::now);
        if !self.pcm.is_empty() {
            self.frame.fill(0.0);
            self.frame[..self.pcm.len()].copy_from_slice(&self.pcm);
            self.pcm.clear();
            self.encode_frame(t, emit)?;
            t += frames_dur(FRAME_SAMPLES);
        }
        if self.active {
            self.frame.fill(0.0);
            self.encode_frame(t, emit)?;
        }
        self.active = false;
        self.quiet = 0;
        Ok(())
    }

    /// `captured`：这一帧第一个输入采样的采集时间
    fn encode_frame(&mut self, captured: Instant, emit: &mut Emit) -> Result<()> {
        let loud = self.frame.iter().any(|s| s.abs() > SILENCE_PEAK);
        self.quiet = if loud {
            0
        } else {
            self.quiet.saturating_add(1)
        };
        let mut start = false;
        if !self.active {
            if !loud {
                return Ok(());
            }
            self.active = true;
            start = true;
        } else if self.quiet > HANGOVER_FRAMES {
            self.active = false;
            return Ok(());
        }
        let len = self.enc.encode_float(&self.frame, &mut self.out)?;
        // 解码输出比输入晚一个前瞻：解码后第一个采样对应的是更早的输入
        emit(
            &self.out[..len],
            start,
            captured.checked_sub(self.lookahead).unwrap_or(captured),
        );
        Ok(())
    }
}

struct Subscriber {
    id: u64,
    tx: mpsc::Sender<Message>,
    fresh: bool,
}

struct Shared {
    subscribers: Mutex<Vec<Subscriber>>,
    stop: AtomicBool,
    status: Mutex<(String, String)>,
}

static HUB: LazyLock<Mutex<Weak<Shared>>> = LazyLock::new(|| Mutex::new(Weak::new()));
static NEXT_SUB: AtomicU64 = AtomicU64::new(1);

pub struct AudioSubscription {
    shared: Arc<Shared>,
    id: u64,
}

impl Drop for AudioSubscription {
    fn drop(&mut self) {
        let mut hub = HUB.lock().unwrap();
        let mut subscribers = self.shared.subscribers.lock().unwrap();
        subscribers.retain(|sub| sub.id != self.id);
        if subscribers.is_empty() {
            self.shared.stop.store(true, Ordering::Release);
            if std::ptr::eq(hub.as_ptr(), Arc::as_ptr(&self.shared)) {
                *hub = Weak::new();
            }
        }
    }
}

fn status_message(state: &str, detail: &str) -> Message {
    Message::Text(
        json!({ "type": "audio", "state": state, "message": detail })
            .to_string()
            .into(),
    )
}

pub fn subscribe(tx: mpsc::Sender<Message>) -> Result<AudioSubscription> {
    anyhow::ensure!(
        supported(),
        "audio capture isn't available on this platform"
    );
    let mut hub = HUB.lock().unwrap();
    let id = NEXT_SUB.fetch_add(1, Ordering::Relaxed);
    let subscriber = Subscriber {
        id,
        tx,
        fresh: true,
    };
    if let Some(shared) = hub.upgrade() {
        if !shared.stop.load(Ordering::Acquire) {
            let mut subscribers = shared.subscribers.lock().unwrap();
            let status = shared.status.lock().unwrap();
            let _ = subscriber.tx.try_send(status_message(&status.0, &status.1));
            subscribers.push(subscriber);
            drop(status);
            drop(subscribers);
            return Ok(AudioSubscription { shared, id });
        }
    }
    let _ = subscriber.tx.try_send(status_message("starting", ""));
    let shared = Arc::new(Shared {
        subscribers: Mutex::new(vec![subscriber]),
        stop: AtomicBool::new(false),
        status: Mutex::new(("starting".into(), String::new())),
    });
    let thread_shared = shared.clone();
    std::thread::Builder::new()
        .name("rdev-airhand-audio".into())
        .spawn(move || capture_loop(thread_shared))?;
    *hub = Arc::downgrade(&shared);
    Ok(AudioSubscription { shared, id })
}

fn set_status(shared: &Shared, state: &str, detail: &str) {
    let subscribers = shared.subscribers.lock().unwrap();
    let mut status = shared.status.lock().unwrap();
    if status.0 == state && status.1 == detail {
        return;
    }
    *status = (state.into(), detail.into());
    for sub in subscribers.iter() {
        let _ = sub.tx.try_send(status_message(state, detail));
    }
}

fn broadcast(shared: &Shared, seq: u32, data: &[u8], start: bool, captured: Instant) {
    let age = Instant::now().saturating_duration_since(captured);
    let capture_us = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .saturating_sub(age)
        .as_micros() as u64;
    for sub in shared.subscribers.lock().unwrap().iter_mut() {
        let packet = encode_audio_packet(seq, start || sub.fresh, capture_us, data);
        if sub.tx.try_send(Message::Binary(packet.into())).is_ok() {
            sub.fresh = false;
        }
    }
}

#[cfg(not(any(windows, target_os = "linux")))]
fn capture_loop(shared: Arc<Shared>) {
    set_status(&shared, "error", "System audio is unavailable");
}

#[cfg(any(windows, target_os = "linux"))]
fn capture_loop(shared: Arc<Shared>) {
    let mut packetizer = match Packetizer::new() {
        Ok(p) => p,
        Err(e) => {
            set_status(&shared, "error", &e.to_string());
            return;
        }
    };
    let mut seq = 0u32;
    let mut emit = |data: &[u8], start: bool, captured: Instant| {
        seq = seq.wrapping_add(1);
        broadcast(&shared, seq, data, start, captured);
    };
    let mut capture = None;
    let mut pcm = Vec::new();
    let mut last_check = Instant::now();
    let mut last_data = Instant::now();
    let mut flushed = true;
    while !shared.stop.load(Ordering::Acquire) {
        let loopback = match capture.as_mut() {
            Some(c) => c,
            None => match backend::Loopback::open() {
                Ok(c) => {
                    set_status(&shared, "ready", "");
                    last_check = Instant::now();
                    capture.insert(c)
                }
                Err(e) => {
                    set_status(&shared, "error", &format!("{e:#}"));
                    for _ in 0..20 {
                        if shared.stop.load(Ordering::Acquire) {
                            break;
                        }
                        std::thread::sleep(Duration::from_millis(100));
                    }
                    continue;
                }
            },
        };
        pcm.clear();
        let (mut lost, captured) = match loopback.read(&mut pcm) {
            Ok(t) => (false, t),
            Err(e) => {
                set_status(&shared, "error", &format!("{e:#}"));
                (true, None)
            }
        };
        if !lost && last_check.elapsed() > Duration::from_secs(1) {
            last_check = Instant::now();
            lost = loopback.default_changed();
        }
        if !pcm.is_empty() {
            last_data = Instant::now();
            flushed = false;
            if let Err(e) = packetizer.push(&pcm, captured, &mut emit) {
                set_status(&shared, "error", &e.to_string());
            }
        }
        if lost || (!flushed && last_data.elapsed() > IDLE_FLUSH) {
            flushed = true;
            let _ = packetizer.flush(&mut emit);
        }
        if lost {
            capture = None;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}
