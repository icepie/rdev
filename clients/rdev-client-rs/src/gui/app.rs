use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::Result;
use cpui::{App, Appearance, Color, IconName, Options, Style, Ui};
use tokio::sync::{mpsc, watch};

use super::scheme::{parse_scheme_url, register_rdev_scheme, SchemeRequest};
use super::{
    config_path, is_trusted_server, load_saved_config, normalize_server_list,
    remember_trusted_server, save_config, ClientStatusSnapshot, ConnectionState, GuiCommand,
    GuiLaunch, LogRing, SavedConfig,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Page {
    Overview,
    Settings,
    Logs,
    About,
}

struct RDevCpuiApp {
    base_args: crate::config::Args,
    cfg: SavedConfig,
    server_input: String,
    client_id_input: String,
    display_name_input: String,
    password_input: String,
    shell_input: String,
    remember_password: bool,
    auto_update: bool,
    auto_connect: bool,
    desktop_enabled: bool,
    theme_mode: String,

    page: Page,
    log_filter: &'static str,
    log_search: String,
    toast: Option<(String, Instant)>,
    scheme_status: String,
    scheme_ok: bool,
    pending_confirm: Option<SchemeRequest>,
    waker_bound: bool,
    running: bool,

    cmd_tx: mpsc::UnboundedSender<GuiCommand>,
    status_rx: watch::Receiver<ClientStatusSnapshot>,
    logs: LogRing,
}

pub fn run(launch: GuiLaunch) -> Result<()> {
    let mut cfg = load_saved_config();
    if launch.server_explicit && !launch.initial_args.server.trim().is_empty() {
        cfg.server_url = normalize_server_list(&launch.initial_args.server);
    }
    if !launch.initial_args.id.trim().is_empty() {
        cfg.client_id = launch.initial_args.id.trim().to_string();
    }
    if !launch.initial_args.display_name.trim().is_empty() {
        cfg.display_name = launch.initial_args.display_name.trim().to_string();
    }
    if !launch.initial_args.password.is_empty() {
        cfg.password = launch.initial_args.password.clone();
    }
    if let Some(shell) = &launch.initial_args.shell {
        if !shell.trim().is_empty() {
            cfg.shell = shell.trim().to_string();
        }
    }

    let (scheme_ok, scheme_status) = match register_rdev_scheme() {
        Ok(msg) => (true, msg),
        Err(err) => (false, err.to_string()),
    };

    let mut app = RDevCpuiApp {
        base_args: launch.initial_args.clone(),
        server_input: cfg.server_url.clone(),
        client_id_input: cfg.client_id.clone(),
        display_name_input: cfg.display_name.clone(),
        password_input: cfg.password.clone(),
        shell_input: cfg.shell.clone(),
        remember_password: cfg.remember_password,
        auto_update: launch.initial_args.auto_update
            && !launch.initial_args.no_auto_update
            && cfg.auto_update,
        auto_connect: cfg.auto_connect,
        desktop_enabled: !launch.initial_args.no_desktop,
        theme_mode: cfg.theme.clone(),
        cfg,
        page: Page::Overview,
        log_filter: "ALL",
        log_search: String::new(),
        toast: None,
        scheme_status,
        scheme_ok,
        pending_confirm: None,
        waker_bound: false,
        running: false,
        cmd_tx: launch.cmd_tx,
        status_rx: launch.status_rx,
        logs: launch.logs,
    };

    if let Some(raw) = launch.initial_scheme {
        app.handle_incoming_scheme(&raw);
    } else if (launch.server_explicit || app.auto_connect) && !app.server_input.trim().is_empty() {
        app.connect();
    }

    let options = Options::new("RDev Client (Rust)")
        .size(980, 660)
        .min_size(740, 500)
        .centered();
    cpui::run(options, app).map_err(|e| anyhow::anyhow!("cpui run failed: {e}"))
}

impl RDevCpuiApp {
    fn toast(&mut self, msg: impl Into<String>) {
        self.toast = Some((msg.into(), Instant::now() + Duration::from_secs(3)));
    }

    fn persist_config(&mut self) {
        self.cfg.server_url = normalize_server_list(&self.server_input);
        self.cfg.client_id = self.client_id_input.trim().to_string();
        self.cfg.display_name = self.display_name_input.trim().to_string();
        self.cfg.remember_password = self.remember_password;
        self.cfg.password = if self.remember_password {
            self.password_input.clone()
        } else {
            String::new()
        };
        self.cfg.shell = self.shell_input.trim().to_string();
        self.cfg.auto_update = self.auto_update;
        self.cfg.auto_connect = self.auto_connect;
        self.cfg.theme = self.theme_mode.clone();
        if let Err(err) = save_config(self.cfg.clone()) {
            self.logs.push("WARN", format!("保存配置失败: {err}"));
        }
    }

    fn handle_incoming_scheme(&mut self, raw: &str) {
        match parse_scheme_url(raw) {
            Ok(req) => {
                if req.action == "open" {
                    self.page = Page::Overview;
                    self.toast("已唤醒 RDev Rust 客户端");
                    return;
                }
                if is_trusted_server(&self.cfg.trusted_servers, &req.server_url) {
                    self.apply_scheme_request(req, true);
                } else {
                    self.pending_confirm = Some(req);
                }
            }
            Err(err) => {
                self.logs
                    .push("WARN", format!("忽略无效 rdev:// 链接: {err}"));
                self.toast(format!("无效的 rdev:// 链接: {err}"));
            }
        }
    }

    fn apply_scheme_request(&mut self, req: SchemeRequest, trust: bool) {
        self.pending_confirm = None;
        self.server_input = req.server_url.clone();
        if !req.client_id.is_empty() {
            self.client_id_input = req.client_id;
        }
        if !req.display_name.is_empty() {
            self.display_name_input = req.display_name;
        }
        if !req.password.is_empty() {
            self.password_input = req.password;
        }
        if trust {
            remember_trusted_server(&mut self.cfg, &req.server_url);
        }
        self.persist_config();
        self.page = Page::Overview;
        if req.auto_connect || trust {
            self.connect();
            self.toast(format!("正在连接到 {}", req.server_url));
        }
    }

    fn connect(&mut self) {
        let server = normalize_server_list(&self.server_input);
        if server.is_empty() {
            self.toast("请先填写服务器地址");
            return;
        }
        remember_trusted_server(&mut self.cfg, &server);
        self.persist_config();

        let mut args = self.base_args.clone();
        args.server = server;
        args.id = self.client_id_input.trim().to_string();
        args.display_name = self.display_name_input.trim().to_string();
        args.password = self.password_input.clone();
        args.shell = if self.shell_input.trim().is_empty() {
            None
        } else {
            Some(self.shell_input.trim().to_string())
        };
        args.auto_update = self.auto_update;
        args.no_auto_update = !self.auto_update;
        args.no_desktop = !self.desktop_enabled;
        let _ = self.cmd_tx.send(GuiCommand::Connect(Box::new(args)));
        self.running = true;
    }

    fn disconnect(&mut self) {
        let _ = self.cmd_tx.send(GuiCommand::Disconnect);
        self.running = false;
        self.toast("已断开连接");
    }

    fn appearance(&self) -> Appearance {
        match self.theme_mode.as_str() {
            "light" => Appearance::Light,
            "dark" => Appearance::Dark,
            _ => Appearance::System,
        }
    }

    fn cycle_theme(&mut self) {
        self.theme_mode = match self.theme_mode.as_str() {
            "system" => "dark",
            "dark" => "light",
            _ => "system",
        }
        .to_string();
        self.persist_config();
    }

    fn theme_icon(&self) -> IconName {
        match self.theme_mode.as_str() {
            "dark" => IconName::Moon,
            "light" => IconName::Sun,
            _ => IconName::Monitor,
        }
    }

    fn theme_label(&self) -> &'static str {
        match self.theme_mode.as_str() {
            "dark" => "深色",
            "light" => "浅色",
            _ => "自动",
        }
    }
}

fn state_dot_color(state: ConnectionState) -> Color {
    match state {
        ConnectionState::Connected => Color::hex(0x22C55E),
        ConnectionState::Connecting | ConnectionState::Reconnecting => Color::hex(0xF59E0B),
        ConnectionState::Replaced => Color::hex(0xEF4444),
        ConnectionState::Disconnected => Color::hex(0x71717A),
    }
}

impl App for RDevCpuiApp {
    fn ui(&mut self, ui: &mut Ui<'_>) {
        if !self.waker_bound {
            self.waker_bound = true;
            let waker = ui.waker();
            self.logs.set_on_append(Arc::new(move || waker.wake()));
            let mut rx = self.status_rx.clone();
            let waker2 = ui.waker();
            std::thread::spawn(move || {
                let rt = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build();
                if let Ok(rt) = rt {
                    rt.block_on(async move {
                        while rx.changed().await.is_ok() {
                            waker2.wake();
                        }
                    });
                }
            });
        }

        ui.set_appearance(self.appearance());
        let theme = ui.theme();
        let snap = self.status_rx.borrow().clone();
        if matches!(snap.state, ConnectionState::Replaced) {
            self.running = false;
        }

        let card_style = Style::column()
            .p(18)
            .gap(12)
            .bg(theme.surface)
            .border(1, theme.border)
            .rounded(12)
            .w_fill();
        let code_surface = Color::hex(0x111113);
        let code_fg = Color::hex(0xD4D4D8);
        let log_count = self.logs.snapshot().len();

        ui.column()
            .w_fill()
            .h_fill()
            .bg(theme.background)
            .children(|ui| {
                // Modern 48px Header with proper left/right separation via ui.spacer()
                ui.row()
                    .w_fill()
                    .h(48)
                    .px(16)
                    .gap(10)
                    .items_center()
                    .bg(theme.surface)
                    .border(1, theme.border)
                    .children(|ui| {
                        ui.container(
                            Style::row()
                                .w(24)
                                .h(24)
                                .rounded(7)
                                .bg(theme.accent)
                                .items_center()
                                .justify_center(),
                        )
                        .children(|ui| {
                            ui.text("R").text_sm().text_color(Color::hex(0xFFFFFF));
                        });
                        ui.heading("RDev Client").text_size(14);
                        ui.badge("Rust · CPUI");

                        ui.spacer();

                        // Live status pill
                        ui.row()
                            .px(10)
                            .py(4)
                            .gap(6)
                            .items_center()
                            .rounded(999)
                            .bg(theme.background)
                            .border(1, theme.border)
                            .children(|ui| {
                                ui.container(
                                    Style::row()
                                        .w(7)
                                        .h(7)
                                        .rounded(999)
                                        .bg(state_dot_color(snap.state)),
                                )
                                .children(|_| {});
                                ui.text(snap.state.label()).text_sm();
                            });

                        if ui
                            .button(self.theme_label())
                            .icon(self.theme_icon())
                            .outline()
                            .small()
                            .clicked()
                        {
                            self.cycle_theme();
                        }
                        ui.badge(crate::version::VERSION);
                    });

                // Main body: Winc-style native sidebar + scrollable workspace
                ui.row().w_fill().h_fill().children(|ui| {
                    ui.column()
                        .w(212)
                        .h_fill()
                        .p(10)
                        .gap(4)
                        .bg(theme.surface)
                        .border(1, theme.border)
                        .children(|ui| {
                            ui.sidebar_label("工作台");
                            ui.sidebar_item(&mut self.page, Page::Overview, "概览")
                                .icon(IconName::Home);
                            ui.sidebar_item(&mut self.page, Page::Settings, "连接配置")
                                .icon(IconName::Settings);
                            if log_count > 0 {
                                ui.sidebar_item(&mut self.page, Page::Logs, "实时日志")
                                    .icon(IconName::Terminal)
                                    .badge(log_count);
                            } else {
                                ui.sidebar_item(&mut self.page, Page::Logs, "实时日志")
                                    .icon(IconName::Terminal);
                            }

                            ui.sidebar_label("系统");
                            ui.sidebar_item(&mut self.page, Page::About, "关于与更新")
                                .icon(IconName::Info);

                            ui.spacer();

                            // Compact bottom protocol & identity card
                            ui.container(
                                Style::column()
                                    .w_fill()
                                    .p(10)
                                    .gap(4)
                                    .rounded(9)
                                    .bg(theme.background)
                                    .border(1, theme.border),
                            )
                            .children(|ui| {
                                ui.row().gap(6).items_center().children(|ui| {
                                    let dot = if self.scheme_ok {
                                        Color::hex(0x22C55E)
                                    } else {
                                        Color::hex(0x71717A)
                                    };
                                    ui.container(Style::row().w(6).h(6).rounded(999).bg(dot))
                                        .children(|_| {});
                                    ui.text(if self.scheme_ok {
                                        "rdev:// 已注册"
                                    } else {
                                        "rdev:// 未注册"
                                    })
                                    .text_sm();
                                });
                                let dev_id = if !snap.client_id.is_empty() {
                                    snap.client_id.as_str()
                                } else if !self.client_id_input.trim().is_empty() {
                                    self.client_id_input.trim()
                                } else {
                                    "自动分配"
                                };
                                ui.text(format!("ID: {dev_id}"))
                                    .text_sm()
                                    .text_color(theme.muted_foreground);
                            });
                        });

                    // Scrollable main content
                    ui.scroll()
                        .w_fill()
                        .h_fill()
                        .p(22)
                        .gap(16)
                        .children(|ui| match self.page {
                            Page::Overview => self.render_overview(
                                ui,
                                &snap,
                                &card_style,
                                &theme,
                                code_surface,
                                code_fg,
                            ),
                            Page::Settings => self.render_settings(ui, &card_style, &theme),
                            Page::Logs => {
                                self.render_logs(ui, &card_style, &theme, code_surface, code_fg)
                            }
                            Page::About => self.render_about(ui, &card_style, &theme),
                        });
                });

                // Scheme confirm banner
                if let Some(req) = self.pending_confirm.clone() {
                    ui.container(
                        Style::column()
                            .p(16)
                            .gap(10)
                            .bg(theme.surface)
                            .border(2, theme.accent)
                            .rounded(10)
                            .w_fill(),
                    )
                    .children(|ui| {
                        ui.heading("确认连接至外部 RDev 服务器？").text_size(15);
                        ui.text(format!(
                            "浏览器通过 rdev:// 协议请求连接到：{}",
                            req.server_url
                        ))
                        .text_sm()
                        .text_color(theme.muted_foreground);
                        ui.row().w_fill().gap(10).children(|ui| {
                            ui.spacer();
                            if ui.button("取消").outline().clicked() {
                                self.pending_confirm = None;
                            }
                            if ui.button("信任并连接").primary().clicked() {
                                self.apply_scheme_request(req, true);
                            }
                        });
                    });
                }

                // Toast bar
                if let Some((msg, until)) = &self.toast {
                    if Instant::now() < *until {
                        ui.row()
                            .w_fill()
                            .px(16)
                            .py(8)
                            .bg(theme.accent)
                            .children(|ui| {
                                ui.text(msg).text_sm().text_color(Color::hex(0xFFFFFF));
                            });
                    } else {
                        self.toast = None;
                    }
                }
            });
    }
}

impl RDevCpuiApp {
    fn render_overview(
        &mut self,
        ui: &mut Ui<'_>,
        snap: &ClientStatusSnapshot,
        card_style: &Style,
        theme: &cpui::Theme,
        code_surface: Color,
        code_fg: Color,
    ) {
        // 1. Unified Hero Connection Card
        ui.container(*card_style).children(|ui| {
            ui.row().w_fill().items_center().gap(8).children(|ui| {
                ui.container(
                    Style::row()
                        .w(9)
                        .h(9)
                        .rounded(999)
                        .bg(state_dot_color(snap.state)),
                )
                .children(|_| {});
                let title = if snap.display_name.is_empty() {
                    "远程连接".to_string()
                } else {
                    format!("远程连接 · {}", snap.display_name)
                };
                ui.heading(title).text_size(15);
                ui.spacer();
                ui.text(snap.state.label())
                    .text_sm()
                    .text_color(state_dot_color(snap.state));
            });

            ui.row().w_fill().gap(10).items_center().children(|ui| {
                ui.text_input(&mut self.server_input)
                    .placeholder("输入服务器地址，例如 tcp://1.2.3.4:8081,wss://rdev.example.com")
                    .w_fill();
                if self.running {
                    if ui.button("断开连接").danger().clicked() {
                        self.disconnect();
                    }
                } else if ui.button("立即连接").primary().clicked() {
                    self.connect();
                }
            });

            let id = if snap.client_id.is_empty() {
                "连接后自动分配"
            } else {
                &snap.client_id
            };
            let ep = if !snap.active_endpoint.is_empty() {
                snap.active_endpoint.as_str()
            } else {
                "待连接"
            };
            ui.text(format!(
                "设备 ID: {id}  ·  当前端点: {ep}  ·  远程桌面: {}",
                if snap.desktop_enabled {
                    "开启"
                } else {
                    "关闭"
                }
            ))
            .text_sm()
            .text_color(theme.muted_foreground);
            if !snap.last_error.is_empty() {
                ui.text(format!("错误: {}", snap.last_error))
                    .text_sm()
                    .text_color(Color::hex(0xEF4444));
            }
        });

        // 2. 4-column equal-height KPI Strip
        ui.row().w_fill().gap(12).children(|ui| {
            let desktop_status = if snap.desktop_enabled {
                "就绪"
            } else {
                "已关闭"
            };
            let proto_status = if self.scheme_ok {
                "已注册"
            } else {
                "未注册"
            };
            for (title, val, sub) in [
                ("连接状态", snap.state.label(), "多协议自动回退"),
                ("远程桌面", desktop_status, "GPU / 软件推流"),
                ("rdev:// 协议", proto_status, "浏览器一键唤起"),
                (
                    "运行日志",
                    if self.logs.snapshot().is_empty() {
                        "空闲"
                    } else {
                        "记录中"
                    },
                    "实时环形缓冲",
                ),
            ] {
                ui.container(
                    Style::column()
                        .w_fill()
                        .p(14)
                        .gap(4)
                        .bg(theme.surface)
                        .border(1, theme.border)
                        .rounded(12),
                )
                .children(|ui| {
                    ui.text(title).text_sm().text_color(theme.muted_foreground);
                    ui.heading(val).text_size(17);
                    ui.text(sub).text_sm().text_color(theme.muted_foreground);
                });
            }
        });

        // 3. Quick Access Card
        ui.container(*card_style).children(|ui| {
            ui.row().w_fill().items_center().children(|ui| {
                ui.heading("快速接入").text_size(14);
                ui.spacer();
                if ui
                    .button("高级配置")
                    .icon(IconName::Settings)
                    .outline()
                    .small()
                    .clicked()
                {
                    self.page = Page::Settings;
                }
            });

            let host = parse_host(if !snap.active_endpoint.is_empty() {
                &snap.active_endpoint
            } else {
                &self.server_input
            });
            let port = if snap.ssh_port.is_empty() {
                "2222"
            } else {
                &snap.ssh_port
            };
            let connected = snap.state == ConnectionState::Connected && !snap.client_id.is_empty();
            if !connected || host.is_empty() {
                ui.container(
                    Style::row()
                        .w_fill()
                        .p(12)
                        .rounded(8)
                        .bg(theme.background)
                        .border(1, theme.border),
                )
                .children(|ui| {
                    ui.text("点击「立即连接」建立会话后，这里将自动生成包含真实设备 ID 与端口的 SSH / SFTP 命令。")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                });
            } else {
                let ssh_cmd = format!("ssh {}@{host} -p {port}", snap.client_id);
                let sftp_cmd = format!("sftp -P {port} {}@{host}", snap.client_id);
                for (tag, cmd) in [("SSH", ssh_cmd), ("SFTP", sftp_cmd)] {
                    ui.container(
                        Style::row()
                            .w_fill()
                            .px(12)
                            .py(8)
                            .gap(10)
                            .items_center()
                            .rounded(8)
                            .bg(theme.background)
                            .border(1, theme.border),
                    )
                    .children(|ui| {
                        ui.badge(tag);
                        ui.text(&cmd).text_sm().text_color(theme.foreground);
                        ui.spacer();
                        if ui.button("复制").icon(IconName::Copy).outline().small().clicked() {
                            ui.copy_text(&cmd);
                            self.toast(format!("已复制 {tag} 命令"));
                        }
                    });
                }
            }
        });

        // 4. Recent Events Terminal Preview
        ui.container(*card_style).children(|ui| {
            ui.row().w_fill().items_center().children(|ui| {
                ui.heading("最近事件").text_size(14);
                ui.spacer();
                if ui
                    .button("查看全部日志")
                    .icon(IconName::Terminal)
                    .outline()
                    .small()
                    .clicked()
                {
                    self.page = Page::Logs;
                }
            });

            let entries = self.logs.snapshot();
            ui.container(
                Style::column()
                    .w_fill()
                    .p(12)
                    .gap(5)
                    .rounded(8)
                    .bg(code_surface),
            )
            .children(|ui| {
                if entries.is_empty() {
                    ui.text("Ready · 等待连接到 RDev 服务器…")
                        .text_sm()
                        .text_color(Color::hex(0xA1A1AA));
                } else {
                    let start = entries.len().saturating_sub(6);
                    for entry in &entries[start..] {
                        let color = match entry.level.as_str() {
                            "ERROR" => Color::hex(0xF87171),
                            "WARN" => Color::hex(0xFBBF24),
                            _ => code_fg,
                        };
                        ui.text(format!("[{}] {}", entry.level, entry.text))
                            .text_sm()
                            .text_color(color);
                    }
                }
            });
        });
    }

    fn render_settings(&mut self, ui: &mut Ui<'_>, card_style: &Style, theme: &cpui::Theme) {
        ui.container(*card_style).children(|ui| {
            ui.heading("服务器与设备连接").text_size(15);

            ui.text("服务器地址（支持逗号分隔多协议回退）")
                .text_sm()
                .text_color(theme.muted_foreground);
            ui.text_input(&mut self.server_input)
                .placeholder("tcp://1.2.3.4:8081,wss://rdev.example.com")
                .w_fill();

            // Two-column compact layout
            ui.row().w_fill().gap(12).children(|ui| {
                ui.column().w_fill().gap(4).children(|ui| {
                    ui.text("设备 ID（留空自动生成）")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                    ui.text_input(&mut self.client_id_input)
                        .placeholder("my-workstation")
                        .w_fill();
                });
                ui.column().w_fill().gap(4).children(|ui| {
                    ui.text("显示名称（仅面板展示）")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                    ui.text_input(&mut self.display_name_input)
                        .placeholder("主机名")
                        .w_fill();
                });
            });

            ui.row().w_fill().gap(12).children(|ui| {
                ui.column().w_fill().gap(4).children(|ui| {
                    ui.text("SSH 密码（留空为开放模式）")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                    ui.text_input(&mut self.password_input)
                        .password()
                        .placeholder("可选密码")
                        .w_fill();
                });
                ui.column().w_fill().gap(4).children(|ui| {
                    ui.text("默认 Shell（留空自动探测）")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                    ui.text_input(&mut self.shell_input)
                        .placeholder("/bin/bash 或 cmd.exe")
                        .w_fill();
                });
            });

            ui.toggle(&mut self.remember_password, "记住密码到本地配置文件");
            ui.toggle(&mut self.auto_connect, "启动时自动连接");
            ui.toggle(&mut self.auto_update, "启用后台自动更新");
            ui.toggle(&mut self.desktop_enabled, "启用远程桌面 / GPU 推流");

            ui.row().gap(10).children(|ui| {
                if ui.button("保存并连接").primary().clicked() {
                    self.persist_config();
                    self.connect();
                    self.page = Page::Overview;
                }
                if ui.button("仅保存配置").outline().clicked() {
                    self.persist_config();
                    self.toast("配置已保存");
                }
            });
        });

        ui.container(*card_style).children(|ui| {
            ui.heading("外观与 rdev:// 协议集成").text_size(15);
            ui.row().gap(8).children(|ui| {
                for (mode, label) in [("system", "跟随系统"), ("light", "浅色"), ("dark", "深色")]
                {
                    let b = if self.theme_mode == mode {
                        ui.button(label).primary().small()
                    } else {
                        ui.button(label).outline().small()
                    };
                    if b.clicked() {
                        self.theme_mode = mode.to_string();
                        self.persist_config();
                    }
                }
            });

            ui.container(
                Style::row()
                    .w_fill()
                    .p(12)
                    .gap(10)
                    .items_center()
                    .rounded(9)
                    .bg(theme.background)
                    .border(1, theme.border),
            )
            .children(|ui| {
                ui.column().gap(2).children(|ui| {
                    let status_label = if self.scheme_ok {
                        "已注册"
                    } else {
                        "未注册"
                    };
                    ui.text(format!("rdev:// 协议状态：{status_label}"));
                    ui.text(&self.scheme_status)
                        .text_sm()
                        .text_color(theme.muted_foreground);
                });
                ui.spacer();
                if ui
                    .button("设为默认处理程序")
                    .icon(IconName::Link)
                    .outline()
                    .small()
                    .clicked()
                {
                    match register_rdev_scheme() {
                        Ok(msg) => {
                            self.scheme_ok = true;
                            self.scheme_status = msg;
                            self.toast("已将 Rust 客户端设为 rdev:// 默认处理程序");
                        }
                        Err(err) => {
                            self.scheme_ok = false;
                            self.scheme_status = err.to_string();
                            self.toast(format!("注册失败: {err}"));
                        }
                    }
                }
            });
        });
    }

    fn render_logs(
        &mut self,
        ui: &mut Ui<'_>,
        card_style: &Style,
        theme: &cpui::Theme,
        code_surface: Color,
        code_fg: Color,
    ) {
        ui.container(*card_style).children(|ui| {
            ui.row().w_fill().items_center().gap(8).children(|ui| {
                ui.heading("实时运行日志").text_size(15);
                ui.spacer();
                for lvl in ["ALL", "INFO", "WARN", "ERROR"] {
                    let b = if self.log_filter == lvl {
                        ui.button(lvl).primary().small()
                    } else {
                        ui.button(lvl).outline().small()
                    };
                    if b.clicked() {
                        self.log_filter = lvl;
                    }
                }
                if ui
                    .button("复制全部")
                    .icon(IconName::Copy)
                    .outline()
                    .small()
                    .clicked()
                {
                    let text = self
                        .logs
                        .snapshot()
                        .into_iter()
                        .map(|e| format!("[{}] {}", e.level, e.text))
                        .collect::<Vec<_>>()
                        .join("\n");
                    ui.copy_text(&text);
                    self.toast("已复制日志到剪贴板");
                }
                if ui.button("清空").outline().small().clicked() {
                    self.logs.clear();
                }
            });

            ui.text_input(&mut self.log_search)
                .placeholder("按关键字过滤日志…")
                .w_fill();

            let needle = self.log_search.trim().to_ascii_lowercase();
            let entries = self.logs.snapshot();
            ui.container(
                Style::column()
                    .w_fill()
                    .p(12)
                    .gap(5)
                    .rounded(8)
                    .bg(code_surface),
            )
            .children(|ui| {
                let mut shown = 0usize;
                for entry in entries.iter().rev().take(200).rev() {
                    if self.log_filter != "ALL" && entry.level != self.log_filter {
                        continue;
                    }
                    if !needle.is_empty() && !entry.text.to_ascii_lowercase().contains(&needle) {
                        continue;
                    }
                    let color = match entry.level.as_str() {
                        "ERROR" => Color::hex(0xF87171),
                        "WARN" => Color::hex(0xFBBF24),
                        _ => code_fg,
                    };
                    ui.text(format!("[{}] {}", entry.level, entry.text))
                        .text_sm()
                        .text_color(color);
                    shown += 1;
                }
                if shown == 0 {
                    ui.text("没有匹配的日志记录。")
                        .text_sm()
                        .text_color(theme.muted_foreground);
                }
            });
        });
    }

    fn render_about(&mut self, ui: &mut Ui<'_>, card_style: &Style, theme: &cpui::Theme) {
        ui.container(*card_style).children(|ui| {
            ui.row().gap(12).items_center().children(|ui| {
                ui.container(
                    Style::row()
                        .w(40)
                        .h(40)
                        .rounded(10)
                        .bg(theme.accent)
                        .items_center()
                        .justify_center(),
                )
                .children(|ui| {
                    ui.heading("R")
                        .text_size(18)
                        .text_color(Color::hex(0xFFFFFF));
                });
                ui.column().gap(2).children(|ui| {
                    ui.heading("RDev Client").text_size(16);
                    ui.text(format!(
                        "Rust · CPUI (纯 CPU 原生渲染) · {} · {}/{}",
                        crate::version::VERSION,
                        std::env::consts::OS,
                        std::env::consts::ARCH
                    ))
                    .text_sm()
                    .text_color(theme.muted_foreground);
                });
            });
            if let Some(path) = config_path() {
                ui.container(
                    Style::row()
                        .w_fill()
                        .p(10)
                        .rounded(8)
                        .bg(theme.background)
                        .border(1, theme.border),
                )
                .children(|ui| {
                    ui.text(format!("配置文件：{}", path.display()))
                        .text_sm()
                        .text_color(theme.muted_foreground);
                });
            }
        });
    }
}

fn parse_host(raw: &str) -> String {
    let first = raw.split(',').next().unwrap_or("").trim();
    if first.is_empty() {
        return String::new();
    }
    let normalized = if first.contains("://") {
        first.to_string()
    } else {
        format!("tcp://{first}")
    };
    url::Url::parse(&normalized)
        .ok()
        .and_then(|u| u.host_str().map(str::to_string))
        .unwrap_or_default()
}
