use std::sync::{
    atomic::{AtomicBool, Ordering},
    Arc,
};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use anyhow::{Context, Result};
use clap::Parser;
use futures_util::{SinkExt, StreamExt};
use rdev_client_rs::{
    config::Args,
    desktop, desktop_env,
    fileput::FilePutManager,
    files::FileManager,
    forward::ForwardManager,
    gpu_tunnel,
    gui::{self, ClientStatusSnapshot, ConnectionState, GuiCommand, GuiLaunch, LogRing},
    identity::{self, new_instance_id},
    module_runtime::{spawn_runtime, ModuleRuntime},
    protocol::{
        self, Message, MessageType, BIN_DATA, BIN_FILE_CHUNK, BIN_FILE_END, BIN_FILE_PUT,
        BIN_FILE_START, BIN_TCP_DATA,
    },
    rdev_desktop_service,
    session::{OutboundEvent, SessionManager},
    stream_frame, updater, version,
    ws_redirect::connect_async_follow_redirects_resolved,
};
use tokio::io::{AsyncRead, AsyncWrite, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::sync::mpsc;
use tokio::sync::watch;
use tokio_kcp::{KcpConfig, KcpNoDelayConfig, KcpStream};
use tokio_tungstenite::tungstenite::Message as WsMessage;
use tracing::{debug, info, warn};
use tracing_subscriber::{prelude::*, EnvFilter};
use url::Url;

trait AsyncReadWrite: AsyncRead + AsyncWrite {}
impl<T: AsyncRead + AsyncWrite + ?Sized> AsyncReadWrite for T {}

struct ClientRuntime<'a> {
    args: &'a Args,
    server_host: &'a str,
    desktop_enabled: bool,
    gpu_tunnel_device_tx: &'a watch::Sender<Option<String>>,
    connect_printed: Arc<AtomicBool>,
    tunnel_base: &'a TunnelBase,
    rtc: &'a rdev_client_rs::desktop_rtc::DesktopRtcManager,
    file_rtc: &'a rdev_client_rs::file_rtc::FileRtcManager,
    terminal_rtc: &'a rdev_client_rs::terminal_rtc::TerminalRtcManager,
    telemetry: &'a rdev_client_rs::telemetry::TelemetryRunner,
}
struct DesktopRtcCleanup(rdev_client_rs::desktop_rtc::DesktopRtcManager);

impl Drop for DesktopRtcCleanup {
    fn drop(&mut self) {
        self.0.close_all();
    }
}

struct FileRtcCleanup(rdev_client_rs::file_rtc::FileRtcManager);

impl Drop for FileRtcCleanup {
    fn drop(&mut self) {
        self.0.close_all();
    }
}
struct TerminalRtcCleanup(rdev_client_rs::terminal_rtc::TerminalRtcManager);

impl Drop for TerminalRtcCleanup {
    fn drop(&mut self) {
        self.0.close_all();
    }
}

/// TunnelBase tracks how tcp tunnel dial-backs reach the server: the ws(s)
/// scheme+host of the current control connection when it is a WebSocket
/// (proven reachable, TLS state matches), otherwise the httpHost advertised
/// in the register reply for tcp/kcp control links.
#[derive(Default)]
struct TunnelBase {
    inner: std::sync::Mutex<TunnelBaseState>,
}

#[derive(Default)]
struct TunnelBaseState {
    ws_base: String,
    http_host: String,
}

impl TunnelBase {
    fn set_ws_base(&self, base: String) {
        self.inner.lock().unwrap().ws_base = base;
    }

    fn set_http_host(&self, host: String) {
        self.inner.lock().unwrap().http_host = host;
    }

    fn get(&self) -> Option<String> {
        let state = self.inner.lock().unwrap();
        if !state.ws_base.is_empty() {
            return Some(state.ws_base.clone());
        }
        if state.http_host.is_empty() {
            None
        } else {
            Some(format!("ws://{}", state.http_host))
        }
    }
}

/// Convert a ws(s):// or http(s):// endpoint into its http(s)://host[:port] base.
fn http_base_url(raw: &str) -> Option<String> {
    let raw = raw.trim();
    if raw.is_empty() {
        return None;
    }
    let normalized = if let Some(rest) = raw.strip_prefix("wss://") {
        format!("https://{rest}")
    } else if let Some(rest) = raw.strip_prefix("ws://") {
        format!("http://{rest}")
    } else if raw.starts_with("https://") || raw.starts_with("http://") {
        raw.to_string()
    } else {
        return None;
    };
    let parsed = Url::parse(&normalized).ok()?;
    let host = parsed.host_str()?;
    let mut base = format!("{}://{host}", parsed.scheme());
    if let Some(port) = parsed.port() {
        base.push_str(&format!(":{port}"));
    }
    Some(base)
}

fn derive_update_server_url(
    advertised: &str,
    server_only: bool,
    tunnel_base: Option<&str>,
    server_list: &str,
    http_host: &str,
) -> String {
    if let Some(base) = http_base_url(advertised) {
        return base;
    }
    if !server_only {
        return String::new();
    }
    if let Some(tb) = tunnel_base.and_then(http_base_url) {
        return tb;
    }
    let mut http_fallback = None;
    for part in server_list.split(',') {
        if let Some(base) = http_base_url(part) {
            if base.starts_with("https://") {
                return base;
            }
            if http_fallback.is_none() {
                http_fallback = Some(base);
            }
        }
    }
    if let Some(base) = http_fallback {
        return base;
    }
    let host = http_host.trim();
    if !host.is_empty() {
        return http_base_url(host).unwrap_or_else(|| format!("http://{host}"));
    }
    String::new()
}

/// Reduce a ws(s) URL to its scheme://host[:port] base (no path/query).
fn ws_base_url(url: &str) -> Option<String> {
    let parsed = Url::parse(url).ok()?;
    let scheme = parsed.scheme();
    if scheme != "ws" && scheme != "wss" {
        return None;
    }
    let host = parsed.host_str()?;
    let mut base = format!("{scheme}://{host}");
    if let Some(port) = parsed.port() {
        base.push_str(&format!(":{port}"));
    }
    Some(base)
}

#[derive(Clone)]
struct ModuleRuntimes {
    forwards: ModuleRuntime,
    files: ModuleRuntime,
    fileputs: ModuleRuntime,
}

impl ModuleRuntimes {
    fn new() -> Self {
        Self {
            forwards: spawn_runtime("rdev-forward-runtime"),
            files: spawn_runtime("rdev-file-runtime"),
            fileputs: spawn_runtime("rdev-fileput-runtime"),
        }
    }
}

fn registration_message(args: &Args, instance_id: &str) -> Message {
    Message {
        ty: Some(MessageType::Register),
        client_id: args.id.clone(),
        display_name: args.display_name.trim().to_string(),
        instance_id: instance_id.to_string(),
        device_identity: args.device_identity.clone(),
        reconnect_proof: args.reconnect_proof.clone(),
        client_version: version::client_version(),
        // The server uses GOOS values for both icons and OS-specific commands.
        client_os: if cfg!(target_os = "macos") {
            "darwin"
        } else {
            std::env::consts::OS
        }
        .to_string(),
        password: args.password.clone(),
        file_rtc: true,
        terminal_rtc: true,
        can_self_update: updater::supports_self_update(version::VERSION),
        file_operations: ["create", "mkdir", "delete", "rename", "rename_directory"]
            .map(str::to_owned)
            .to_vec(),
        ..Default::default()
    }
}

struct GuiLogLayer {
    ring: LogRing,
}

#[derive(Default)]
struct MessageVisitor(String);

impl tracing::field::Visit for MessageVisitor {
    fn record_debug(&mut self, field: &tracing::field::Field, value: &dyn std::fmt::Debug) {
        if field.name() == "message" {
            self.0 = format!("{value:?}");
        } else if !self.0.is_empty() {
            self.0.push_str(&format!(" {}={value:?}", field.name()));
        } else {
            self.0 = format!("{}={value:?}", field.name());
        }
    }

    fn record_str(&mut self, field: &tracing::field::Field, value: &str) {
        if field.name() == "message" {
            self.0 = value.to_string();
        } else if !self.0.is_empty() {
            self.0.push_str(&format!(" {}={value}", field.name()));
        } else {
            self.0 = format!("{}={value}", field.name());
        }
    }
}

impl<S: tracing::Subscriber> tracing_subscriber::Layer<S> for GuiLogLayer {
    fn on_event(
        &self,
        event: &tracing::Event<'_>,
        _ctx: tracing_subscriber::layer::Context<'_, S>,
    ) {
        let mut visitor = MessageVisitor::default();
        event.record(&mut visitor);
        if visitor.0.is_empty() {
            return;
        }
        let level = match *event.metadata().level() {
            tracing::Level::ERROR => "ERROR",
            tracing::Level::WARN => "WARN",
            _ => "INFO",
        };
        self.ring.push(level, visitor.0);
    }
}

fn init_tracing(gui_logs: Option<LogRing>) {
    let filter = EnvFilter::try_from_default_env().unwrap_or_else(|_| EnvFilter::new("info"));
    if let Some(ring) = gui_logs {
        let _ = tracing_subscriber::registry()
            .with(tracing_subscriber::fmt::layer())
            .with(GuiLogLayer { ring })
            .with(filter)
            .try_init();
    } else {
        let _ = tracing_subscriber::registry()
            .with(tracing_subscriber::fmt::layer())
            .with(filter)
            .try_init();
    }
}

fn cli_server_explicit() -> bool {
    if std::env::var("RDEV_SERVER")
        .map(|v| !v.trim().is_empty())
        .unwrap_or(false)
    {
        return true;
    }
    std::env::args().skip(1).any(|arg| {
        arg == "-s" || arg == "--server" || arg.starts_with("--server=") || arg.starts_with("-s=")
    })
}

fn main() -> Result<()> {
    let args = Args::parse();
    if args.version {
        println!("{}", version::VERSION);
        return Ok(());
    }

    let initial_scheme = args
        .scheme_url
        .as_deref()
        .map(str::trim)
        .filter(|s| s.to_ascii_lowercase().starts_with("rdev://"))
        .map(str::to_string);
    let server_explicit = cli_server_explicit();

    let (use_gui, reason) =
        gui::resolve_launch_mode(args.gui, args.no_gui, initial_scheme.is_some());
    if use_gui {
        #[cfg(windows)]
        updater::wait_for_update_parent();
        install_default_tls_provider();

        let logs = LogRing::new(1000);
        init_tracing(Some(logs.clone()));

        #[cfg(all(target_os = "macos", feature = "cua-native"))]
        if !args.no_desktop {
            rdev_cua_bridge::initialize_cursor_host()?;
        }

        let (cmd_tx, mut cmd_rx) = mpsc::unbounded_channel::<GuiCommand>();
        let (status_tx, status_rx) = watch::channel(ClientStatusSnapshot {
            desktop_enabled: !args.no_desktop,
            ..Default::default()
        });

        let runtime = tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()?;
        let status_tx_bg = status_tx.clone();
        std::thread::Builder::new()
            .name("rdev-client-gui-runtime".into())
            .spawn(move || {
                runtime.block_on(async move {
                    let mut active_task: Option<tokio::task::JoinHandle<()>> = None;
                    while let Some(cmd) = cmd_rx.recv().await {
                        if let Some(handle) = active_task.take() {
                            handle.abort();
                        }
                        match cmd {
                            GuiCommand::Disconnect => {
                                let mut snap = status_tx_bg.borrow().clone();
                                snap.state = ConnectionState::Disconnected;
                                snap.last_error.clear();
                                let _ = status_tx_bg.send(snap);
                            }
                            GuiCommand::Connect(connect_args) => {
                                let tx = status_tx_bg.clone();
                                active_task = Some(tokio::spawn(async move {
                                    if let Err(err) =
                                        run_client_core(*connect_args, Some(tx.clone())).await
                                    {
                                        warn!("client session error: {err:#}");
                                        let mut snap = tx.borrow().clone();
                                        snap.state = ConnectionState::Disconnected;
                                        snap.last_error = format!("{err:#}");
                                        let _ = tx.send(snap);
                                    }
                                }));
                            }
                        }
                    }
                    if let Some(handle) = active_task.take() {
                        handle.abort();
                    }
                });
            })?;

        match gui::run(GuiLaunch {
            initial_args: args.clone(),
            server_explicit,
            initial_scheme,
            cmd_tx,
            status_rx,
            logs,
        }) {
            Ok(()) => return Ok(()),
            Err(err) => {
                warn!("GUI unavailable ({err:#}), falling back to CLI mode");
            }
        }
    } else if !args.no_gui {
        eprintln!("rdev-client-rs: GUI disabled ({reason}), running in CLI mode");
    }

    run_headless(args)
}

fn run_headless(args: Args) -> Result<()> {
    #[cfg(all(target_os = "macos", feature = "cua-native"))]
    {
        if args.no_desktop {
            return tokio::runtime::Builder::new_multi_thread()
                .enable_all()
                .build()?
                .block_on(run(args));
        }
        rdev_cua_bridge::initialize_cursor_host()?;
        let runtime = tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()?;
        let worker = std::thread::Builder::new()
            .name("rdev-client-runtime".into())
            .spawn(move || {
                let code = match runtime.block_on(run(args)) {
                    Ok(()) => 0,
                    Err(error) => {
                        eprintln!("rdev-client-rs: {error:#}");
                        1
                    }
                };
                std::process::exit(code);
            })?;
        rdev_cua_bridge::run_cursor_main_loop();
        let _ = worker.join();
        Ok(())
    }
    #[cfg(not(all(target_os = "macos", feature = "cua-native")))]
    {
        tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()?
            .block_on(run(args))
    }
}

async fn run(args: Args) -> Result<()> {
    #[cfg(windows)]
    updater::wait_for_update_parent();
    install_default_tls_provider();
    init_tracing(None);
    run_client_core(args, None).await
}

async fn run_client_core(
    mut args: Args,
    status_tx: Option<watch::Sender<ClientStatusSnapshot>>,
) -> Result<()> {
    if args.version {
        println!("{}", version::VERSION);
        return Ok(());
    }
    args.server = normalize_server_url(&args.server);
    if args.id.trim().is_empty() {
        args.id = identity::default_client_id(&args.server)?;
    }
    print_startup_summary(&args);
    let _ = updater::capture_initial_exe();
    updater::start(updater::Config {
        version: version::VERSION,
        enabled: args.auto_update && !args.no_auto_update,
        interval: args.update_interval,
    });

    desktop_env::prepare(&mut args);
    let instance_id = args.instance_id.clone().unwrap_or_else(new_instance_id);
    let (device_identity, reconnect_proof) =
        identity::load_device_identity(&args.server, &args.id)?;
    args.device_identity = device_identity;
    args.reconnect_proof = reconnect_proof;
    let rdev_desktop_service = rdev_desktop_service::start(&args);
    let gpu_desktop_ready = rdev_desktop_service.is_some();
    if let Some(service) = rdev_desktop_service.as_ref() {
        args.gpu_desktop_local = service.bind_addr().to_string();
    }
    #[cfg(feature = "airhand")]
    let airhand_service = rdev_client_rs::airhand::service::start(&args);
    #[cfg(feature = "airhand")]
    let airhand_addr = airhand_service.as_ref().map(|s| s.bind_addr());
    #[cfg(not(feature = "airhand"))]
    let airhand_addr: Option<std::net::SocketAddr> = None;
    let desktop_enabled = gpu_desktop_ready || airhand_addr.is_some();
    let server_host = parse_ws_host(&args.server);
    let connect_printed = Arc::new(AtomicBool::new(false));
    let (gpu_tunnel_device_tx, gpu_tunnel_device_rx) = watch::channel::<Option<String>>(None);
    let _gpu_tunnel_supervisor = gpu_tunnel::spawn_supervisor(
        args.clone(),
        instance_id.clone(),
        gpu_tunnel_device_rx.clone(),
        gpu_desktop_ready,
    );
    #[cfg(feature = "airhand")]
    let _airhand_tunnel_supervisor = rdev_client_rs::airhand::tunnel::spawn_supervisor(
        args.clone(),
        gpu_tunnel_device_rx.clone(),
        airhand_addr,
    );
    let _status_bridge = status_tx.clone().map(|tx| {
        let mut dev_rx = gpu_tunnel_device_rx;
        let server = args.server.clone();
        let display_name = args.display_name.clone();
        tokio::spawn(async move {
            while dev_rx.changed().await.is_ok() {
                if let Some(assigned_id) = dev_rx.borrow().clone() {
                    let mut snap = tx.borrow().clone();
                    snap.state = ConnectionState::Connected;
                    snap.server_url = server.clone();
                    snap.active_endpoint =
                        server.split(',').next().unwrap_or("").trim().to_string();
                    snap.client_id = assigned_id;
                    snap.display_name = display_name.clone();
                    snap.desktop_enabled = desktop_enabled;
                    snap.last_error.clear();
                    let _ = tx.send(snap);
                }
            }
        })
    });
    let _rdev_desktop_service = rdev_desktop_service;
    #[cfg(feature = "airhand")]
    let _airhand_service = airhand_service;
    let modules = ModuleRuntimes::new();
    let mut reconnect_backoff =
        ReconnectBackoff::new(args.reconnect_delay, Duration::from_secs(30));

    let push_status = |state: ConnectionState, err: String| {
        if let Some(tx) = &status_tx {
            let mut snap = tx.borrow().clone();
            snap.state = state;
            snap.server_url = args.server.clone();
            snap.active_endpoint = args
                .server
                .split(',')
                .next()
                .unwrap_or("")
                .trim()
                .to_string();
            snap.client_id = gpu_tunnel_device_tx
                .borrow()
                .clone()
                .unwrap_or_else(|| args.id.clone());
            snap.display_name = args.display_name.clone();
            snap.desktop_enabled = desktop_enabled;
            snap.last_error = err;
            let _ = tx.send(snap);
        }
    };

    loop {
        push_status(ConnectionState::Connecting, String::new());
        match run_once_any(
            &args,
            &instance_id,
            &server_host,
            desktop_enabled,
            &gpu_tunnel_device_tx,
            &modules,
            connect_printed.clone(),
        )
        .await
        {
            Ok(registered) => {
                if registered {
                    reconnect_backoff.reset();
                }
                info!("connection closed");
                push_status(ConnectionState::Reconnecting, "connection closed".into());
            }
            Err(err) => {
                warn!("connection failed: {err:#}");
                push_status(ConnectionState::Reconnecting, format!("{err:#}"));
            }
        }
        let delay = reconnect_backoff.next();
        info!("reconnecting in {:?}", delay);
        tokio::select! {
            _ = tokio::time::sleep(delay) => {},
            _ = tokio::signal::ctrl_c() => {
                info!("shutdown requested");
                break;
            }
        }
    }
    Ok(())
}

#[derive(Debug, Clone)]
struct ReconnectBackoff {
    min: Duration,
    max: Duration,
    current: Duration,
}

impl ReconnectBackoff {
    fn new(min: Duration, max: Duration) -> Self {
        let min = if min.is_zero() {
            Duration::from_secs(1)
        } else {
            min
        };
        let max = if max < min { min } else { max };
        Self {
            min,
            max,
            current: min,
        }
    }

    fn reset(&mut self) {
        self.current = self.min;
    }

    fn next(&mut self) -> Duration {
        let base = self.current;
        self.current = self.current.saturating_mul(2).min(self.max);
        jitter(base)
    }
}

fn jitter(base: Duration) -> Duration {
    let millis = base.as_millis();
    if millis < 5 {
        return base;
    }
    let spread = (millis / 5).max(1);
    let seed = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let offset = seed % (spread * 2 + 1);
    Duration::from_millis((millis - spread + offset) as u64)
}

async fn run_once(
    args: &Args,
    instance_id: &str,
    server_host: &str,
    desktop_enabled: bool,
    gpu_tunnel_device_tx: &watch::Sender<Option<String>>,
    modules: &ModuleRuntimes,
    connect_printed: Arc<AtomicBool>,
) -> Result<bool> {
    let ws_url = websocket_url(&args.server)?;
    info!("connecting to {ws_url} as {}", args.id);
    let tunnel_base = TunnelBase::default();
    let (resolved_url, ws, _) = connect_async_follow_redirects_resolved(&ws_url, 5)
        .await
        .context("connect websocket")?;
    if let Some(base) = ws_base_url(&resolved_url) {
        tunnel_base.set_ws_base(base);
    }
    let (mut write, mut read) = ws.split();
    let (out_tx, mut out_rx) = mpsc::channel::<OutboundEvent>(4096);
    let sessions = SessionManager::new();
    let forwards = ForwardManager::new();
    let files = FileManager::new();
    let fileputs = FilePutManager::new();
    let rtc = rdev_client_rs::file_rtc::FileRtcManager::new();
    let _file_rtc_cleanup = FileRtcCleanup(rtc.clone());
    files.attach_rtc(rtc.clone());
    let desktop_rtc = rdev_client_rs::desktop_rtc::DesktopRtcManager::new();
    let _rtc_cleanup = DesktopRtcCleanup(desktop_rtc.clone());
    let terminal_rtc = rdev_client_rs::terminal_rtc::TerminalRtcManager::new(sessions.clone());
    let _terminal_rtc_cleanup = TerminalRtcCleanup(terminal_rtc.clone());
    let telemetry = rdev_client_rs::telemetry::TelemetryRunner::new();
    let _telemetry_cleanup = rdev_client_rs::telemetry::TelemetryCleanup(telemetry.clone());
    let mut registered = false;

    let register = registration_message(args, instance_id);
    write
        .send(WsMessage::Text(protocol::encode_message(&register)?.into()))
        .await?;

    loop {
        tokio::select! {
            outbound = out_rx.recv() => {
                match outbound {
                    Some(OutboundEvent::Message(msg)) => {
                        if msg.ty == Some(MessageType::Close) { terminal_rtc.remove(&msg.session_id); }
                        write.send(WsMessage::Text(protocol::encode_message(&msg)?.into())).await?;
                    }
                    Some(OutboundEvent::Binary { typ, id, mut payload }) => {
                        if typ == BIN_DATA && terminal_rtc.send_output(&id, &mut payload).await {
                            continue;
                        }
                        write.send(WsMessage::Binary(protocol::encode_bin_frame(typ, &id, &payload)?.into())).await?;
                    }
                    Some(OutboundEvent::BinaryOffset { typ, id, offset, payload }) => {
                        write.send(WsMessage::Binary(protocol::encode_bin_frame_offset(typ, &id, offset, &payload)?.into())).await?;
                    }
                    None => break,
                }
            }
            inbound = read.next() => {
                match inbound {
                    Some(Ok(WsMessage::Text(text))) => {
                        let runtime = ClientRuntime {
                            args,
                            server_host,
                            desktop_enabled,
                            rtc: &desktop_rtc,
                            file_rtc: &rtc,
                            terminal_rtc: &terminal_rtc,
                            telemetry: &telemetry,
                            gpu_tunnel_device_tx,
                            connect_printed: connect_printed.clone(),
                            tunnel_base: &tunnel_base,
                        };
                        if handle_text(&text, runtime, modules, &sessions, &forwards, &files, &out_tx).await? {
                            registered = true;
                        }
                    },
                    Some(Ok(WsMessage::Binary(raw))) => handle_binary(&raw, modules, &sessions, &forwards, &files, &fileputs, &out_tx).await?,
                    Some(Ok(WsMessage::Close(frame))) => {
                        info!("websocket closed by server: {:?}", frame);
                        rtc.close_all();
                        break;
                    }
                    Some(Ok(WsMessage::Ping(data))) => write.send(WsMessage::Pong(data)).await?,
                    Some(Ok(WsMessage::Pong(_))) => {}
                    Some(Ok(WsMessage::Frame(_))) => {}
                    Some(Err(err)) => return Err(err.into()),
                    None => break,
                }
            }
        }
    }
    sessions.close_all().await;
    rtc.close_all();
    forwards.close_all().await;
    files.close_all().await;
    fileputs.close_all().await;
    Ok(registered)
}

async fn run_once_any(
    args: &Args,
    instance_id: &str,
    server_host: &str,
    desktop_enabled: bool,
    gpu_tunnel_device_tx: &watch::Sender<Option<String>>,
    modules: &ModuleRuntimes,
    connect_printed: Arc<AtomicBool>,
) -> Result<bool> {
    let mut last_err: Option<anyhow::Error> = None;
    for endpoint in server_endpoints(&args.server) {
        match endpoint_kind(&endpoint) {
            "tcp" => match run_once_tcp(
                args,
                instance_id,
                server_host,
                desktop_enabled,
                gpu_tunnel_device_tx,
                modules,
                connect_printed.clone(),
                &endpoint,
            )
            .await
            {
                Ok(v) => return Ok(v),
                Err(err) => last_err = Some(err),
            },
            "ws" => match run_once(
                args,
                instance_id,
                server_host,
                desktop_enabled,
                gpu_tunnel_device_tx,
                modules,
                connect_printed.clone(),
            )
            .await
            {
                Ok(v) => return Ok(v),
                Err(err) => last_err = Some(err),
            },
            "kcp" => match run_once_stream(
                args,
                instance_id,
                server_host,
                desktop_enabled,
                gpu_tunnel_device_tx,
                modules,
                connect_printed.clone(),
                &endpoint,
                true,
            )
            .await
            {
                Ok(v) => return Ok(v),
                Err(err) => last_err = Some(err),
            },
            other => last_err = Some(anyhow::anyhow!("unsupported endpoint type {other}")),
        }
    }
    Err(last_err.unwrap_or_else(|| anyhow::anyhow!("no server endpoints")))
}

#[allow(clippy::too_many_arguments)]
async fn run_once_tcp(
    args: &Args,
    instance_id: &str,
    server_host: &str,
    desktop_enabled: bool,
    gpu_tunnel_device_tx: &watch::Sender<Option<String>>,
    modules: &ModuleRuntimes,
    connect_printed: Arc<AtomicBool>,
    endpoint: &str,
) -> Result<bool> {
    run_once_stream(
        args,
        instance_id,
        server_host,
        desktop_enabled,
        gpu_tunnel_device_tx,
        modules,
        connect_printed,
        endpoint,
        false,
    )
    .await
}

#[allow(clippy::too_many_arguments)]
async fn run_once_stream(
    args: &Args,
    instance_id: &str,
    server_host: &str,
    desktop_enabled: bool,
    gpu_tunnel_device_tx: &watch::Sender<Option<String>>,
    modules: &ModuleRuntimes,
    connect_printed: Arc<AtomicBool>,
    endpoint: &str,
    kcp: bool,
) -> Result<bool> {
    let addr = endpoint_addr(endpoint)?;
    info!("connecting to {endpoint} as {}", args.id);
    let stream: Box<dyn AsyncReadWrite + Unpin + Send> = if kcp {
        let socket_addr = addr.parse()?;
        Box::new(KcpStream::connect(&kcp_config(), socket_addr).await?)
    } else {
        Box::new(TcpStream::connect(addr).await.context("connect tcp")?)
    };
    let (mut read_half, mut write_half) = tokio::io::split(stream);
    let (out_tx, mut out_rx) = mpsc::channel::<OutboundEvent>(4096);
    let tunnel_base = TunnelBase::default();
    let sessions = SessionManager::new();
    let forwards = ForwardManager::new();
    let files = FileManager::new();
    let fileputs = FilePutManager::new();
    let rtc = rdev_client_rs::file_rtc::FileRtcManager::new();
    let _file_rtc_cleanup = FileRtcCleanup(rtc.clone());
    files.attach_rtc(rtc.clone());
    let desktop_rtc = rdev_client_rs::desktop_rtc::DesktopRtcManager::new();
    let _rtc_cleanup = DesktopRtcCleanup(desktop_rtc.clone());
    let terminal_rtc = rdev_client_rs::terminal_rtc::TerminalRtcManager::new(sessions.clone());
    let _terminal_rtc_cleanup = TerminalRtcCleanup(terminal_rtc.clone());
    let telemetry = rdev_client_rs::telemetry::TelemetryRunner::new();
    let _telemetry_cleanup = rdev_client_rs::telemetry::TelemetryCleanup(telemetry.clone());
    let mut registered = false;
    let register = registration_message(args, instance_id);
    stream_frame::write_frame(
        &mut write_half,
        stream_frame::KIND_JSON,
        protocol::encode_message(&register)?.as_bytes(),
    )
    .await?;
    let mut ping_interval = tokio::time::interval(Duration::from_secs(25));
    loop {
        tokio::select! {
            outbound = out_rx.recv() => {
                match outbound {
                    Some(OutboundEvent::Message(msg)) => {
                        if msg.ty == Some(MessageType::Close) { terminal_rtc.remove(&msg.session_id); }
                        stream_frame::write_frame(&mut write_half, stream_frame::KIND_JSON, protocol::encode_message(&msg)?.as_bytes()).await?;
                    }
                    Some(OutboundEvent::Binary { typ, id, mut payload }) => {
                        if typ == BIN_DATA && terminal_rtc.send_output(&id, &mut payload).await {
                            continue;
                        }
                        let frame = protocol::encode_bin_frame(typ, &id, &payload)?;
                        stream_frame::write_frame(&mut write_half, stream_frame::KIND_BINARY, &frame).await?;
                    }
                    Some(OutboundEvent::BinaryOffset { typ, id, offset, payload }) => {
                        let frame = protocol::encode_bin_frame_offset(typ, &id, offset, &payload)?;
                        stream_frame::write_frame(&mut write_half, stream_frame::KIND_BINARY, &frame).await?;
                    }
                    None => break,
                }
            }
            _ = ping_interval.tick() => {
                stream_frame::write_frame(&mut write_half, stream_frame::KIND_PING, b"rdev").await?;
            }
            inbound = stream_frame::read_frame(&mut read_half) => {
                let frame = inbound?;
                match frame.kind {
                    stream_frame::KIND_JSON => {
                        let text = String::from_utf8(frame.payload)?;
                        let runtime = ClientRuntime { args, server_host, desktop_enabled, gpu_tunnel_device_tx, connect_printed: connect_printed.clone(), tunnel_base: &tunnel_base, rtc: &desktop_rtc, file_rtc: &rtc, terminal_rtc: &terminal_rtc, telemetry: &telemetry };
                        if handle_text(&text, runtime, modules, &sessions, &forwards, &files, &out_tx).await? {
                            registered = true;
                        }
                    }
                    stream_frame::KIND_BINARY => handle_binary(&frame.payload, modules, &sessions, &forwards, &files, &fileputs, &out_tx).await?,
                    stream_frame::KIND_PING => stream_frame::write_frame(&mut write_half, stream_frame::KIND_PONG, &frame.payload).await?,
                    stream_frame::KIND_CLOSE => break,
                    _ => {}
                }
            }
        }
    }
    let _ = write_half.shutdown().await;
    rtc.close_all();
    sessions.close_all().await;
    forwards.close_all().await;
    files.close_all().await;
    fileputs.close_all().await;
    Ok(registered)
}

async fn handle_text(
    text: &str,
    runtime: ClientRuntime<'_>,
    modules: &ModuleRuntimes,
    sessions: &SessionManager,
    forwards: &ForwardManager,
    files: &FileManager,
    out_tx: &mpsc::Sender<OutboundEvent>,
) -> Result<bool> {
    let args = runtime.args;
    let msg = protocol::decode_message(text)?;
    let is_register = matches!(msg.ty, Some(MessageType::Register));
    match msg.ty {
        Some(MessageType::Register) => {
            runtime.tunnel_base.set_http_host(msg.http_host.clone());
            if !msg.tunnel_base.is_empty() {
                if let Some(base) = ws_base_url(&msg.tunnel_base) {
                    runtime.tunnel_base.set_ws_base(base);
                }
            }
            let update_url = derive_update_server_url(
                &msg.update_server_url,
                msg.server_update_only,
                runtime.tunnel_base.get().as_deref(),
                &args.server,
                &msg.http_host,
            );
            updater::set_server_target(update_url, msg.server_update_only);
            let registered_id = if msg.client_id.is_empty() {
                args.id.as_str()
            } else {
                msg.client_id.as_str()
            };
            if !msg.client_id.is_empty() && msg.client_id != args.id {
                info!(
                    "server assigned device ID {} for requested ID {}",
                    msg.client_id, args.id
                );
            } else {
                info!("registered as {registered_id}");
            }
            if !runtime.connect_printed.swap(true, Ordering::SeqCst) {
                print_connection_hints(
                    args,
                    runtime.server_host,
                    registered_id,
                    &msg.ssh_port,
                    &msg.http_host,
                );
            }
            if runtime.desktop_enabled {
                let _ = runtime
                    .gpu_tunnel_device_tx
                    .send(Some(registered_id.to_string()));
            }
            runtime.telemetry.start(out_tx.clone());
        }
        Some(MessageType::NewSession) => {
            let session_id = msg.session_id.clone();
            let direct = msg.terminal_rtc;
            match sessions.start(msg, args.shell.clone(), out_tx.clone()) {
                Ok(()) => {
                    if direct {
                        runtime.terminal_rtc.bind_session(&session_id);
                    }
                }
                Err(err) => {
                    warn!("new_session {session_id} rejected: {err:#}");
                    if !session_id.is_empty() {
                        runtime.terminal_rtc.remove(&session_id);
                        let _ = out_tx.try_send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::Close),
                            session_id,
                            ..Default::default()
                        }));
                    }
                }
            }
        }
        Some(MessageType::StdinClose) => sessions.stdin_close(&msg.session_id).await,
        Some(MessageType::Resize) => sessions.resize(&msg.session_id, msg.rows, msg.cols).await,
        Some(MessageType::Close) => {
            runtime.terminal_rtc.remove(&msg.session_id);
            sessions.close(&msg.session_id).await;
        }
        Some(MessageType::TcpConnect) => {
            let forwards = forwards.clone();
            let out_tx = out_tx.clone();
            let tunnel_base = runtime.tunnel_base.get();
            modules.forwards.spawn(async move {
                forwards.connect(msg, out_tx, tunnel_base).await;
            });
        }
        Some(MessageType::TcpListen) => {
            let forwards = forwards.clone();
            let out_tx = out_tx.clone();
            modules.forwards.spawn(async move {
                forwards.listen(msg, out_tx).await;
            });
        }
        Some(MessageType::TcpOpen) => forwards.open(&msg.forward_id).await,
        Some(MessageType::TcpClose) => {
            if !msg.listen_id.is_empty() {
                forwards.close_listener(&msg.listen_id).await;
            } else {
                forwards.close_forward(&msg.forward_id).await;
            }
        }
        Some(MessageType::FileCreate | MessageType::FileDelete | MessageType::FileRename) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.mutate(msg, out_tx).await;
            });
        }
        Some(MessageType::FileMkdir) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.mkdir(msg, out_tx).await;
            });
        }
        Some(MessageType::FileList) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.list(msg, out_tx).await;
            });
        }
        Some(MessageType::FileUploadStart) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.upload_start(msg, out_tx).await;
            });
        }
        Some(MessageType::FileUploadEnd) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.upload_end(msg, out_tx).await;
            });
        }
        Some(MessageType::FileDownloadStart) => {
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.download_start(msg, out_tx).await;
            });
        }
        Some(MessageType::FileTransferCancel) => files.cancel(&msg.task_id).await,
        Some(MessageType::DesktopStart) => {
            let error = if runtime.desktop_enabled {
                info!("desktop_start received; embedded GPU desktop is served through the GPU desktop tunnel");
                "embedded GPU desktop is available through the GPU desktop tunnel; refresh the device list if the browser did not switch automatically"
            } else {
                warn!("desktop_start received but embedded GPU desktop service is not active");
                "embedded GPU desktop service is not active"
            };
            let _ = out_tx
                .send(OutboundEvent::Message(Message {
                    ty: Some(MessageType::DesktopReady),
                    session_id: msg.session_id,
                    error: error.into(),
                    desktop: Some(desktop::capabilities(runtime.desktop_enabled)),
                    ..Default::default()
                }))
                .await;
        }
        Some(MessageType::FileRTCSignal) => runtime.file_rtc.signal(msg),
        Some(MessageType::TerminalRTCSignal) => {
            runtime.terminal_rtc.signal(msg, out_tx.clone());
        }
        Some(MessageType::DesktopRTCSignal) => {
            if runtime.desktop_enabled && !args.no_desktop {
                runtime
                    .rtc
                    .signal(msg, args.gpu_desktop_local.clone(), out_tx.clone());
            }
        }
        Some(MessageType::MetricsSubscribe) => {
            runtime
                .telemetry
                .subscribe(msg.metrics_interval_ms, msg.metrics_detail);
        }
        Some(MessageType::HostInspect) => {
            runtime.telemetry.handle_inspect(
                msg.request_id,
                msg.inspect_action,
                msg.inspect_pid,
                out_tx.clone(),
            );
        }
        Some(MessageType::ClientUpdate) => {
            let request_id = msg.request_id;
            let target = msg.update_target;
            let (cached_url, cached_server_only) = updater::current_server_target();
            let server_url = if msg.update_server_url.trim().is_empty() {
                cached_url
            } else {
                msg.update_server_url
            };
            let server_only = msg.server_update_only || cached_server_only;
            let tx = out_tx.clone();
            tokio::spawn(async move {
                let outcome = tokio::task::spawn_blocking(move || {
                    updater::check_and_apply_with_options(
                        version::VERSION,
                        &target,
                        &server_url,
                        server_only,
                    )
                })
                .await;
                let (result, should_restart) = match outcome {
                    Ok(Ok(res)) => {
                        let restart = res.updated;
                        (res, restart)
                    }
                    Ok(Err(err)) => {
                        warn!("remote update failed: {err:#}");
                        (
                            updater::ApplyResult {
                                status: "error".to_string(),
                                current_version: version::client_version(),
                                target_version: String::new(),
                                updated: false,
                                message: format!("{err:#}"),
                            },
                            false,
                        )
                    }
                    Err(err) => (
                        updater::ApplyResult {
                            status: "error".to_string(),
                            current_version: version::client_version(),
                            target_version: String::new(),
                            updated: false,
                            message: format!("update task failed: {err}"),
                        },
                        false,
                    ),
                };
                if let Ok(val) = serde_json::to_value(&result) {
                    let _ = tx
                        .send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::ClientUpdateResult),
                            request_id,
                            client_update_result: Some(val),
                            ..Default::default()
                        }))
                        .await;
                }
                if should_restart {
                    info!(
                        "remote update applied ({} -> {}); restarting rdev-client-rs",
                        result.current_version, result.target_version
                    );
                    tokio::time::sleep(Duration::from_millis(300)).await;
                    if let Err(err) = updater::restart_self_current() {
                        warn!("remote update restart failed: {err:#}");
                    }
                }
            });
        }
        other => debug!("ignored message type: {:?}", other),
    }
    Ok(is_register)
}

async fn handle_binary(
    raw: &[u8],
    modules: &ModuleRuntimes,
    sessions: &SessionManager,
    forwards: &ForwardManager,
    files: &FileManager,
    fileputs: &FilePutManager,
    out_tx: &mpsc::Sender<OutboundEvent>,
) -> Result<()> {
    let (typ, id, payload) = protocol::decode_bin_frame(raw)?;
    match typ {
        BIN_DATA => {
            if !sessions.send_data_nowait(&id, payload) {
                let _ = out_tx.try_send(OutboundEvent::Message(Message {
                    ty: Some(MessageType::Close),
                    session_id: id,
                    ..Default::default()
                }));
            }
        }
        BIN_TCP_DATA => forwards.send_data_nowait(&id, payload),
        protocol::BIN_FILE_UPLOAD_CHUNK => {
            let (_, task_id, offset, data) = protocol::decode_bin_frame_offset(raw)?;
            let files = files.clone();
            let out_tx = out_tx.clone();
            modules.files.spawn(async move {
                files.upload_chunk(&task_id, offset, data, out_tx).await;
            });
        }
        protocol::BIN_FILE_TRANSFER_CANCEL => files.cancel(&id).await,
        BIN_FILE_PUT | BIN_FILE_START | BIN_FILE_CHUNK | BIN_FILE_END => {
            let fileputs = fileputs.clone();
            let out_tx = out_tx.clone();
            modules.fileputs.spawn(async move {
                fileputs.handle_frame(typ, id, payload, out_tx).await;
            });
        }
        other => debug!("ignored binary frame type {other:#x} id={id}"),
    }
    Ok(())
}

#[cfg(not(windows))]
fn install_default_tls_provider() {
    // Keep the existing ring backend for cross builds until a PQ-capable provider is validated.
    #[allow(deprecated)]
    let _ = rustls::crypto::ring::default_provider().install_default();
}

#[cfg(windows)]
fn install_default_tls_provider() {}

fn print_startup_summary(args: &Args) {
    println!();
    println!("  ╔═══════════════════════════════════════════╗");
    println!("  ║         RDev Remote Debug Client          ║");
    println!("  ╠═══════════════════════════════════════════╣");
    println!("  ║  Server:  {:<31}  ║", args.server);
    println!("  ║  ID:      {:<31}  ║", args.id);
    if let Some(shell) = args.shell.as_deref().filter(|value| !value.is_empty()) {
        println!("  ║  Shell:   {shell:<31}  ║");
    }
    let auth_mode = if args.password.is_empty() {
        "open (no password)"
    } else {
        "password"
    };
    println!("  ║  Auth:    {auth_mode:<31}  ║");
    if !args.password.is_empty() {
        println!("  ║  Pass:    {:<31}  ║", args.password);
    }
    println!("  ╚═══════════════════════════════════════════╝");
    println!();
}

fn print_connection_hints(
    args: &Args,
    server_host: &str,
    registered_id: &str,
    ssh_port: &str,
    http_host: &str,
) {
    let ssh_port = if ssh_port.is_empty() {
        "2222"
    } else {
        ssh_port
    };

    println!("  ── How to Connect ─────────────────────────────");
    println!("  SSH:      ssh {registered_id}@{server_host} -p {ssh_port}");
    if args.password.is_empty() {
        println!("  Password: <none> (open mode)");
    } else {
        println!("  Password: {}", args.password);
        println!(
            "            sshpass -p '{}' ssh {registered_id}@{server_host} -p {ssh_port}",
            args.password
        );
    }
    println!("  SFTP:     sftp -P {ssh_port} {registered_id}@{server_host}");
    println!("  SCP:      scp -P {ssh_port} file {registered_id}@{server_host}:~/");
    if let Some(base) = server_http_base(&args.server, http_host) {
        println!("  AI agents must read: {base}/mustreademe.md");
    }
    println!("  ────────────────────────────────────────────────");
    println!();
}

/// Returns the HTTP origin serving the embedded web assets. Prefer a public
/// ws(s)/http(s) endpoint so reverse proxies keep their scheme and host; fall
/// back to the server-advertised httpHost for tcp/kcp-only connections.
fn server_http_base(server_url: &str, http_host: &str) -> Option<String> {
    server_url
        .split(',')
        .filter_map(http_origin)
        .next()
        .or_else(|| http_origin(http_host))
}

fn http_origin(raw: &str) -> Option<String> {
    let raw = raw.trim();
    if raw.is_empty() {
        return None;
    }
    let candidate = if let Some(rest) = raw.strip_prefix("wss://") {
        format!("https://{rest}")
    } else if let Some(rest) = raw.strip_prefix("ws://") {
        format!("http://{rest}")
    } else if raw.contains("://") {
        raw.to_string()
    } else {
        format!("http://{raw}")
    };
    let parsed = Url::parse(&candidate).ok()?;
    if parsed.scheme() != "http" && parsed.scheme() != "https" {
        return None;
    }
    let origin = parsed.origin().ascii_serialization();
    if origin == "null" {
        None
    } else {
        Some(origin)
    }
}

fn normalize_server_url(server: &str) -> String {
    server
        .split(',')
        .map(normalize_server_endpoint)
        .collect::<Vec<_>>()
        .join(",")
}

fn normalize_server_endpoint(server: &str) -> String {
    let mut value = server.trim().to_string();
    if value.starts_with("wss:///") {
        value = format!("wss://{}", value["wss://".len()..].trim_start_matches('/'));
    } else if value.starts_with("ws:///") {
        value = format!("ws://{}", value["ws://".len()..].trim_start_matches('/'));
    } else if value.starts_with("https:///") {
        value = format!(
            "https://{}",
            value["https://".len()..].trim_start_matches('/')
        );
    } else if value.starts_with("http:///") {
        value = format!(
            "http://{}",
            value["http://".len()..].trim_start_matches('/')
        );
    } else if value.starts_with("tcp:///") {
        value = format!("tcp://{}", value["tcp://".len()..].trim_start_matches('/'));
    } else if value.starts_with("kcp:///") {
        value = format!("kcp://{}", value["kcp://".len()..].trim_start_matches('/'));
    } else if value.starts_with("udp:///") {
        value = format!("udp://{}", value["udp://".len()..].trim_start_matches('/'));
    } else if !value.starts_with("ws://")
        && !value.starts_with("wss://")
        && !value.starts_with("http://")
        && !value.starts_with("https://")
        && !value.starts_with("tcp://")
        && !value.starts_with("kcp://")
        && !value.starts_with("udp://")
    {
        value = format!("tcp://{value}");
    }
    value
}

fn parse_ws_host(server_url: &str) -> String {
    let first = server_url.split(',').next().unwrap_or(server_url);
    let mut value = first
        .strip_prefix("ws://")
        .or_else(|| first.strip_prefix("wss://"))
        .or_else(|| first.strip_prefix("http://"))
        .or_else(|| first.strip_prefix("https://"))
        .or_else(|| first.strip_prefix("tcp://"))
        .or_else(|| first.strip_prefix("kcp://"))
        .or_else(|| first.strip_prefix("udp://"))
        .unwrap_or(first);
    if let Some((host, _path)) = value.split_once('/') {
        value = host;
    }
    if let Ok(addr) = value.parse::<std::net::SocketAddr>() {
        return addr.ip().to_string();
    }
    if let Some((host, port)) = value.rsplit_once(':') {
        if !host.contains(':') && port.parse::<u16>().is_ok() {
            return host.to_string();
        }
    }
    value.to_string()
}

fn websocket_url(server: &str) -> Result<String> {
    let normalized = server_endpoints(server)
        .into_iter()
        .find(|endpoint| endpoint_kind(endpoint) == "ws")
        .unwrap_or_else(|| {
            derive_ws_endpoint(
                server_endpoints(server)
                    .first()
                    .map(String::as_str)
                    .unwrap_or(server),
            )
        });
    let mut parsed = Url::parse(&normalized)?;
    let path = parsed.path().trim_end_matches('/').to_string();
    if path.is_empty() || path == "/" {
        parsed.set_path("/ws");
    } else if !path.ends_with("/ws") {
        parsed.set_path(&format!("{path}/ws"));
    }
    match parsed.scheme() {
        "http" => parsed
            .set_scheme("ws")
            .map_err(|_| anyhow::anyhow!("invalid websocket scheme"))?,
        "https" => parsed
            .set_scheme("wss")
            .map_err(|_| anyhow::anyhow!("invalid websocket scheme"))?,
        "ws" | "wss" => {}
        other => return Err(anyhow::anyhow!("unsupported websocket scheme: {other}")),
    }
    Ok(parsed.to_string())
}

fn server_endpoints(server: &str) -> Vec<String> {
    server
        .split(',')
        .map(normalize_server_endpoint)
        .filter(|value| !value.trim().is_empty())
        .collect()
}

fn endpoint_kind(endpoint: &str) -> &'static str {
    if endpoint.starts_with("tcp://") {
        "tcp"
    } else if endpoint.starts_with("ws://")
        || endpoint.starts_with("wss://")
        || endpoint.starts_with("http://")
        || endpoint.starts_with("https://")
    {
        "ws"
    } else if endpoint.starts_with("kcp://") || endpoint.starts_with("udp://") {
        "kcp"
    } else {
        "tcp"
    }
}

fn endpoint_addr(endpoint: &str) -> Result<String> {
    let mut value = endpoint
        .trim()
        .trim_start_matches("tcp://")
        .trim_start_matches("kcp://")
        .trim_start_matches("udp://")
        .to_string();
    if let Some((addr, _)) = value.split_once('/') {
        value = addr.to_string();
    }
    Ok(value)
}

fn derive_ws_endpoint(endpoint: &str) -> String {
    let addr = endpoint_addr(endpoint).unwrap_or_else(|_| endpoint.to_string());
    let host = addr.rsplit_once(':').map(|(host, _)| host).unwrap_or(&addr);
    format!("ws://{host}:8080")
}

fn kcp_config() -> KcpConfig {
    KcpConfig {
        mtu: 1200,
        nodelay: KcpNoDelayConfig {
            nodelay: true,
            interval: 20,
            resend: 2,
            nc: true,
        },
        wnd_size: (256, 256),
        stream: true,
        ..Default::default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn registration_reports_os_without_desktop() {
        let args = Args::try_parse_from(["rdev-client-rs", "--no-desktop"]).unwrap();
        let wire = protocol::encode_message(&registration_message(&args, "test-instance")).unwrap();
        let message: serde_json::Value = serde_json::from_str(&wire).unwrap();
        let expected = if cfg!(target_os = "macos") {
            "darwin"
        } else {
            std::env::consts::OS
        };
        assert_eq!(message["clientOS"], expected);
        assert!(message.get("clientOs").is_none());
        assert!(message.get("desktop").is_none());
    }

    #[test]
    fn registration_display_name_preserves_identity() {
        let mut args = Args::try_parse_from([
            "rdev-client-rs",
            "--id",
            "stable-id",
            "--display-name",
            "Office Mac",
        ])
        .unwrap();
        args.device_identity = "identity".into();
        args.reconnect_proof = "proof".into();
        for name in ["Office Mac", "Renamed Mac"] {
            args.display_name = name.into();
            let wire = protocol::encode_message(&registration_message(&args, "instance")).unwrap();
            let message: serde_json::Value = serde_json::from_str(&wire).unwrap();
            assert_eq!(message["displayName"], name);
            assert_eq!(message["clientId"], "stable-id");
            assert_eq!(message["deviceIdentity"], "identity");
            assert_eq!(message["reconnectProof"], "proof");
        }
    }

    #[test]
    fn builds_websocket_urls() {
        assert_eq!(
            websocket_url("http://host:8080").unwrap(),
            "ws://host:8080/ws"
        );
        assert_eq!(websocket_url("https://host/r").unwrap(), "wss://host/r/ws");
        assert_eq!(websocket_url("ws://host/ws").unwrap(), "ws://host/ws");
        assert_eq!(
            websocket_url("1.2.3.4:8080").unwrap(),
            "ws://1.2.3.4:8080/ws"
        );
        assert_eq!(
            websocket_url("ws:///1.2.3.4:8080").unwrap(),
            "ws://1.2.3.4:8080/ws"
        );
    }

    #[test]
    fn parses_connection_hint_hosts() {
        assert_eq!(parse_ws_host("ws://1.2.3.4:8080"), "1.2.3.4");
        assert_eq!(
            parse_ws_host("wss://rdev.example.com/ws"),
            "rdev.example.com"
        );
        assert_eq!(
            parse_ws_host("ws://rdev.example.com:8080/path"),
            "rdev.example.com"
        );
    }

    #[test]
    fn resolves_http_origin_for_agent_notice() {
        assert_eq!(
            server_http_base(
                "tcp://1.2.3.4:8081,kcp://1.2.3.4:8082,wss://r.niceaigc.net/ws",
                ""
            ),
            Some("https://r.niceaigc.net".to_string())
        );
        assert_eq!(
            server_http_base("ws://192.0.2.10:8080/ws", ""),
            Some("http://192.0.2.10:8080".to_string())
        );
        assert_eq!(
            server_http_base("tcp://192.0.2.10:8081", "rdev.example.com:8080"),
            Some("http://rdev.example.com:8080".to_string())
        );
        assert_eq!(server_http_base("tcp://192.0.2.10:8081", ""), None);
    }

    #[test]
    fn reconnect_backoff_caps_and_resets() {
        let mut backoff = ReconnectBackoff::new(Duration::from_secs(1), Duration::from_secs(4));
        let first = backoff.next();
        assert!(first >= Duration::from_millis(800) && first <= Duration::from_millis(1200));

        let second = backoff.next();
        assert!(second >= Duration::from_millis(1600) && second <= Duration::from_millis(2400));

        let capped = backoff.next();
        assert!(capped >= Duration::from_millis(3200) && capped <= Duration::from_millis(4800));

        backoff.reset();
        let reset = backoff.next();
        assert!(reset >= Duration::from_millis(800) && reset <= Duration::from_millis(1200));
    }
}
