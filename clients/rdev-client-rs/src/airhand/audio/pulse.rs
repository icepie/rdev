//! PulseAudio 环回采集：录下默认输出设备的"监视器"（monitor source），即系统正在播放的声音，
//! 不包括麦克风。PipeWire 桌面（pipewire-pulse）同样适用。
//!
//! 直接让服务器把格式转换为 48 kHz 立体声 float，不需要自己重采样。主循环由采集线程手动驱动，
//! 不额外开线程。

use std::cell::RefCell;
use std::rc::Rc;
use std::time::{Duration, Instant};

use super::AUDIO_SAMPLE_RATE;
use anyhow::{anyhow, bail, Context as _, Result};
use libpulse_binding as pa;
use pa::callbacks::ListResult;
use pa::context::{Context, FlagSet as ContextFlags, State as ContextState};
use pa::def::BufferAttr;
use pa::mainloop::standard::{IterateResult, Mainloop};
use pa::operation::State as OpState;
use pa::proplist::{properties, Proplist};
use pa::sample::{Format, Spec};
use pa::stream::{FlagSet as StreamFlags, Latency, PeekResult, State as StreamState, Stream};

const SPEC: Spec = Spec {
    format: Format::F32le,
    rate: AUDIO_SAMPLE_RATE,
    channels: 2,
};
/// 一帧（立体声 float）的字节数
const FRAME_BYTES: usize = 8;
/// 每 10 ms 交付一次数据
const FRAGMENT: u32 = AUDIO_SAMPLE_RATE / 100 * FRAME_BYTES as u32;
const TIMEOUT: Duration = Duration::from_secs(3);

/// libpulse 的错误。它的说明文字是按本机语言翻译的（libpulse 用 gettext），所以发给控制端的说明里
/// 只带错误码（见 `capture::wire_detail`），日志里照常是完整的说明。
#[derive(Debug)]
pub struct PulseError(pub pa::error::PAErr);

impl PulseError {
    pub fn code(&self) -> i32 {
        self.0 .0
    }
}

impl std::fmt::Display for PulseError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{} (PulseAudio error {})", self.0, self.code())
    }
}

impl std::error::Error for PulseError {}

/// 与声音服务器的连接。
struct Client {
    // 按声明顺序释放：context 必须先于 mainloop
    context: Context,
    mainloop: Mainloop,
    server: Option<String>,
}

struct Sink {
    index: u32,
    monitor: Option<String>,
}

impl Client {
    fn connect(name: &str) -> Result<Self> {
        let mainloop =
            Mainloop::new().ok_or_else(|| anyhow!("can't create the PulseAudio main loop"))?;
        let mut props =
            Proplist::new().ok_or_else(|| anyhow!("can't create the PulseAudio property list"))?;
        let _ = props.set_str(properties::APPLICATION_NAME, "AuroraOps");
        let mut context = Context::new_with_proplist(&mainloop, name, &props)
            .ok_or_else(|| anyhow!("can't create the PulseAudio context"))?;
        const CONNECT: &str = "can't connect to the sound server (is PulseAudio/PipeWire running?)";
        let server = pulse_server()?;
        context
            .connect(server.as_deref(), ContextFlags::NOAUTOSPAWN, None)
            .map_err(PulseError)
            .context(CONNECT)?;
        let mut me = Self {
            context,
            mainloop,
            server,
        };
        me.wait(|c| match c.context.get_state() {
            ContextState::Ready => Some(Ok(())),
            ContextState::Failed | ContextState::Terminated => Some(Err(anyhow::Error::new(
                PulseError(c.context.errno()),
            )
            .context(CONNECT))),
            _ => None,
        })?;
        Ok(me)
    }

    /// 处理已到达的消息，不阻塞。
    fn pump(&mut self) -> Result<()> {
        loop {
            match self.mainloop.iterate(false) {
                IterateResult::Success(0) => return Ok(()),
                IterateResult::Success(_) => {}
                IterateResult::Quit(_) => bail!("the PulseAudio main loop quit"),
                IterateResult::Err(e) => {
                    return Err(anyhow::Error::new(PulseError(e)).context("PulseAudio main loop"));
                }
            }
        }
    }

    /// 驱动主循环直到 `done` 给出结果，最多等 [`TIMEOUT`]。
    fn wait<T>(&mut self, mut done: impl FnMut(&mut Self) -> Option<Result<T>>) -> Result<T> {
        let deadline = Instant::now() + TIMEOUT;
        loop {
            self.pump()?;
            if let Some(r) = done(self) {
                return r;
            }
            if Instant::now() > deadline {
                bail!("the sound server didn't respond in time");
            }
            std::thread::sleep(Duration::from_millis(2));
        }
    }

    fn default_sink(&mut self) -> Result<String> {
        let out = Rc::new(RefCell::new(None));
        let o = out.clone();
        let op = self.context.introspect().get_server_info(move |i| {
            *o.borrow_mut() = i.default_sink_name.as_ref().map(|s| s.to_string());
        });
        self.wait(|_| (op.get_state() != OpState::Running).then_some(Ok(())))?;
        out.take()
            .ok_or_else(|| anyhow!("no default audio output device"))
    }

    fn sink_info(&mut self, sink: &str) -> Result<Sink> {
        let out = Rc::new(RefCell::new(None));
        let o = out.clone();
        let op = self
            .context
            .introspect()
            .get_sink_info_by_name(sink, move |r| {
                if let ListResult::Item(i) = r {
                    *o.borrow_mut() = Some(Sink {
                        index: i.index,
                        monitor: i.monitor_source_name.as_ref().map(|s| s.to_string()),
                    });
                }
            });
        self.wait(|_| (op.get_state() != OpState::Running).then_some(Ok(())))?;
        out.take()
            .ok_or_else(|| anyhow!("audio output device {sink} not found"))
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        self.context.disconnect();
    }
}

impl Client {
    fn record(&mut self, monitor: &str) -> Result<Stream> {
        let mut stream = Stream::new(&mut self.context, "Airhand audio capture", &SPEC, None)
            .ok_or_else(|| anyhow!("can't create the capture stream"))?;
        let attr = BufferAttr {
            maxlength: u32::MAX,
            tlength: u32::MAX,
            prebuf: u32::MAX,
            minreq: u32::MAX,
            fragsize: FRAGMENT,
        };
        // DONT_MOVE：设备没了就让流失败（由上层重新打开默认设备），而不是被挪到麦克风之类的设备上
        let flags = StreamFlags::ADJUST_LATENCY
            | StreamFlags::AUTO_TIMING_UPDATE
            | StreamFlags::INTERPOLATE_TIMING
            | StreamFlags::DONT_MOVE;
        stream
            .connect_record(Some(monitor), Some(&attr), flags)
            .map_err(PulseError)
            .context("can't open audio capture")?;
        Ok(stream)
    }
}

pub struct Loopback {
    // 按声明顺序释放：stream 必须先于 client
    stream: Stream,
    client: Client,
    sink: String,
    index: u32,
}

impl Loopback {
    pub fn open() -> Result<Self> {
        let mut client = Client::connect("Airhand audio capture")?;
        let sink = client.default_sink()?;
        let info = client.sink_info(&sink)?;
        let monitor = info
            .monitor
            .ok_or_else(|| anyhow!("audio output device {sink} has no monitor source"))?;
        let stream = client.record(&monitor)?;
        let mut me = Self {
            stream,
            client,
            sink,
            index: info.index,
        };
        me.client.wait(|_| match me.stream.get_state() {
            StreamState::Ready => Some(Ok(())),
            StreamState::Failed | StreamState::Terminated => {
                Some(Err(anyhow!("can't open audio capture")))
            }
            _ => None,
        })?;
        Ok(me)
    }

    /// 读出当前已采集的全部数据（48 kHz 立体声交错 float），追加到 `out`。没有数据时立即返回。
    ///
    /// 返回追加的第一个采样的采集时间（按流的延迟推算；服务器还没给出时序信息时为 `None`）。
    pub fn read(&mut self, out: &mut Vec<f32>) -> Result<Option<Instant>> {
        self.client.pump()?;
        if self.client.context.get_state() != ContextState::Ready {
            bail!("lost connection to the sound server");
        }
        if self.stream.get_state() != StreamState::Ready {
            bail!("the capture stream ended (output device removed?)");
        }
        // 录音流的延迟 = 读指针处的采样从被采集到现在过了多久
        let first = match self.stream.readable_size() {
            Some(n) if n > 0 => match self.stream.get_latency() {
                Ok(Latency::Positive(us)) => {
                    Instant::now().checked_sub(Duration::from_micros(us.0))
                }
                Ok(_) => Some(Instant::now()),
                Err(_) => None,
            },
            _ => None,
        };
        read_pcm(&mut self.stream, out)?;
        Ok(first)
    }

    /// 默认输出设备是否已经换了（或者没了）。
    pub fn default_changed(&mut self) -> bool {
        pulse_server().map_or(true, |server| server != self.client.server)
            || self.client.default_sink().map_or(true, |s| s != self.sink)
            || self
                .client
                .sink_info(&self.sink)
                .map_or(true, |s| s.index != self.index)
    }
}

fn read_pcm(stream: &mut Stream, out: &mut Vec<f32>) -> Result<()> {
    loop {
        match stream
            .peek()
            .map_err(PulseError)
            .context("reading audio failed")?
        {
            PeekResult::Empty => return Ok(()),
            PeekResult::Hole(n) => out.resize(out.len() + n / 4, 0.0),
            PeekResult::Data(d) => out.extend(
                d.chunks_exact(4)
                    .map(|s| f32::from_le_bytes(s.try_into().unwrap())),
            ),
        }
        stream
            .discard()
            .map_err(PulseError)
            .context("reading audio failed")?;
    }
}

// A system daemon runs as root, but the graphical user owns the sound server.
// Only select an active local graphical session matching the captured display.
fn pulse_server() -> Result<Option<String>> {
    if let Ok(server) = std::env::var("PULSE_SERVER") {
        if !server.is_empty() {
            return Ok(Some(server));
        }
    }
    if unsafe { libc::geteuid() } != 0 {
        return Ok(None);
    }
    let sessions = std::process::Command::new("loginctl")
        .args(["list-sessions", "--no-legend", "--no-pager"])
        .output()?;
    anyhow::ensure!(
        sessions.status.success(),
        "cannot identify desktop audio session"
    );
    let display = std::env::var("DISPLAY").unwrap_or_default();
    for line in String::from_utf8_lossy(&sessions.stdout).lines() {
        let Some(id) = line.split_whitespace().next() else {
            continue;
        };
        let output = std::process::Command::new("loginctl")
            .args([
                "show-session",
                id,
                "-p",
                "Active",
                "-p",
                "Remote",
                "-p",
                "Type",
                "-p",
                "Display",
                "-p",
                "User",
            ])
            .output()?;
        if !output.status.success() {
            continue;
        }
        let properties = String::from_utf8_lossy(&output.stdout);
        let get = |key: &str| {
            properties
                .lines()
                .filter_map(|line| line.split_once('='))
                .find_map(|(k, v)| (k == key).then_some(v))
                .unwrap_or("")
        };
        if get("Active") != "yes" || get("Remote") != "no" {
            continue;
        }
        if !(get("Type") == "x11"
            && (display.is_empty() || get("Display") == display.split('.').next().unwrap_or(""))
            || get("Type") == "wayland" && std::env::var_os("WAYLAND_DISPLAY").is_some())
        {
            continue;
        }
        let Ok(uid) = get("User").parse::<u32>() else {
            continue;
        };
        let socket = format!("/run/user/{uid}/pulse/native");
        if std::path::Path::new(&socket).exists() {
            return Ok(Some(format!("unix:{socket}")));
        }
    }
    bail!("no active graphical session with a PulseAudio/PipeWire server")
}
