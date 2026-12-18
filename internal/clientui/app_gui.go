//go:build !nogui && !android && ((linux && (amd64 || arm64)) || (darwin && (amd64 || arm64)) || (windows && (amd64 || arm64)))

package clientui

import (
	"context"
	"fmt"
	"io"
	"log"
	"net"
	"net/url"
	"os"
	"runtime"
	"strings"
	"sync"
	"time"

	cryChoice "github.com/ELY-Open-Source/CrychicUI/choice"
	cryCode "github.com/ELY-Open-Source/CrychicUI/code"
	cryDisplay "github.com/ELY-Open-Source/CrychicUI/display"
	crySound "github.com/ELY-Open-Source/CrychicUI/sound"
	"github.com/egoist/mygo"
	"github.com/egoist/mygo/ui"
	"rdev/internal/client"
	"rdev/internal/updater"
)

// Supported reports whether this binary was built with native GUI support.
func Supported() bool { return true }

type guiApp struct {
	opts LaunchOptions
	cfg  SavedConfig

	// Editable form fields
	serverInput      string
	clientIDInput    string
	displayNameInput string
	passwordInput    string
	shellInput       string
	showPassword     bool
	rememberPassword bool
	autoUpdate       bool
	autoConnect      bool
	themeMode        string

	// Navigation & UI feedback
	page            string // "overview" | "settings" | "logs" | "about"
	logFilter       string // "ALL" | "INFO" | "WARN" | "ERROR"
	logSearch       string
	toastText       string
	toastUntil      time.Time
	schemeStatus    string
	schemeRegOK     bool
	pendingConfirm  *SchemeRequest
	configPathLabel string

	// Runtime state
	window *mygo.Window
	logs   *LogRing

	runMu      sync.Mutex
	runCancel  context.CancelFunc
	runDone    chan struct{}
	activeCli  *client.Client
	snapshot   client.RuntimeSnapshot
	updateStop context.CancelFunc
}

// Run launches the native MyGo desktop interface and runs the RDev client core
// in a background goroutine.
func Run(opts LaunchOptions) error {
	detachConsoleIfStandalone()
	crySound.SetEnabled(false)

	mygo.App.SetName("RDev Client")
	if !mygo.App.RequestSingleInstanceLock() {
		return nil
	}

	cfg := LoadSavedConfig()
	if opts.ServerExplicit && strings.TrimSpace(opts.ServerURL) != "" {
		cfg.ServerURL = NormalizeServerList(opts.ServerURL)
	}
	if strings.TrimSpace(opts.ClientID) != "" {
		cfg.ClientID = strings.TrimSpace(opts.ClientID)
	}
	if strings.TrimSpace(opts.DisplayName) != "" {
		cfg.DisplayName = strings.TrimSpace(opts.DisplayName)
	}
	if opts.Password != "" {
		cfg.Password = opts.Password
	}
	if strings.TrimSpace(opts.Shell) != "" {
		cfg.Shell = strings.TrimSpace(opts.Shell)
	}
	if opts.ReconnectMin <= 0 {
		opts.ReconnectMin = time.Second
	}
	if opts.ReconnectMax <= 0 {
		opts.ReconnectMax = 30 * time.Second
	}
	if opts.UpdateInterval <= 0 {
		opts.UpdateInterval = time.Minute
	}

	cfgPath, _ := ConfigPath()
	app := &guiApp{
		opts:             opts,
		cfg:              cfg,
		serverInput:      cfg.ServerURL,
		clientIDInput:    cfg.ClientID,
		displayNameInput: cfg.DisplayName,
		passwordInput:    cfg.Password,
		shellInput:       cfg.Shell,
		rememberPassword: cfg.RememberPassword,
		autoUpdate:       opts.AutoUpdate && cfg.AutoUpdate,
		autoConnect:      cfg.AutoConnect,
		themeMode:        cfg.Theme,
		page:             "overview",
		logFilter:        "ALL",
		configPathLabel:  cfgPath,
		snapshot: client.RuntimeSnapshot{
			State:       client.StateDisconnected,
			ServerURL:   cfg.ServerURL,
			ClientID:    cfg.ClientID,
			DisplayName: cfg.DisplayName,
		},
	}

	app.logs = NewLogRing(1000, func() {
		if app.window != nil {
			app.window.Update(func() {})
		}
	})
	log.SetOutput(io.MultiWriter(os.Stderr, app.logs))

	if err := mygo.App.RegisterURLScheme("rdev"); err != nil {
		app.schemeRegOK = mygo.App.IsURLSchemeRegistered("rdev")
		app.schemeStatus = err.Error()
		log.Printf("rdev:// scheme registration note: %v", err)
	} else {
		app.schemeRegOK = true
		app.schemeStatus = "已注册为当前用户默认处理程序"
	}

	mygo.Theme.SetSource(themeSourceFor(app.themeMode))

	mygo.App.OnSecondInstance(func(args []string, _ string) {
		raw := FindSchemeArg(args)
		if app.window != nil {
			app.window.Update(func() {
				app.focusWindow()
				if raw != "" {
					app.handleIncomingScheme(raw)
				}
			})
		}
	})

	mygo.App.OnOpenURL(func(raw string) {
		if app.window != nil {
			app.window.Update(func() {
				app.focusWindow()
				app.handleIncomingScheme(raw)
			})
		}
	})

	mygo.App.WhenReady(func() {
		win := mygo.NewWindow(mygo.WindowOptions{
			Title:     "RDev Client",
			Width:     980,
			Height:    660,
			MinWidth:  740,
			MinHeight: 500,
			Content:   ui.View(app.view),
		})
		app.window = win
		win.OnClosed(func() {
			app.disconnect()
			mygo.App.Quit()
		})

		if opts.InitialScheme != "" {
			app.handleIncomingScheme(opts.InitialScheme)
		} else if (opts.ServerExplicit || cfg.AutoConnect) && strings.TrimSpace(app.serverInput) != "" {
			app.connect()
		}
	})

	return mygo.App.Run()
}

func themeSourceFor(mode string) mygo.ThemeSource {
	switch mode {
	case "light":
		return mygo.ThemeLight
	case "dark":
		return mygo.ThemeDark
	default:
		return mygo.ThemeSystem
	}
}

func (a *guiApp) focusWindow() {
	if a.window == nil {
		return
	}
	a.window.Show()
	a.window.Focus()
}

func (a *guiApp) toast(msg string) {
	a.toastText = msg
	a.toastUntil = time.Now().Add(3 * time.Second)
}

func (a *guiApp) handleIncomingScheme(raw string) {
	req, err := ParseSchemeURL(raw)
	if err != nil {
		log.Printf("ignored invalid rdev:// url: %v", err)
		a.toast("无效的 rdev:// 链接：" + err.Error())
		return
	}
	if req.Action == "open" {
		a.page = "overview"
		a.toast("已唤醒 RDev 客户端")
		return
	}
	if IsTrustedServer(a.cfg.TrustedServers, req.ServerURL) {
		a.applySchemeRequest(req, true)
		return
	}
	copyReq := req
	a.pendingConfirm = &copyReq
}

func (a *guiApp) applySchemeRequest(req SchemeRequest, trust bool) {
	a.pendingConfirm = nil
	a.serverInput = req.ServerURL
	if req.ClientID != "" {
		a.clientIDInput = req.ClientID
	}
	if req.DisplayName != "" {
		a.displayNameInput = req.DisplayName
	}
	if req.Password != "" {
		a.passwordInput = req.Password
	}
	if trust {
		RememberTrustedServer(&a.cfg, req.ServerURL)
	}
	a.persistConfig()
	a.page = "overview"
	if req.AutoConnect || trust {
		a.connect()
		a.toast("正在连接到 " + req.ServerURL)
	} else {
		a.toast("已填入服务器地址，点击「连接」即可开始")
	}
}

func (a *guiApp) persistConfig() {
	a.cfg.ServerURL = NormalizeServerList(a.serverInput)
	a.cfg.ClientID = strings.TrimSpace(a.clientIDInput)
	a.cfg.DisplayName = strings.TrimSpace(a.displayNameInput)
	a.cfg.RememberPassword = a.rememberPassword
	if a.rememberPassword {
		a.cfg.Password = a.passwordInput
	} else {
		a.cfg.Password = ""
	}
	a.cfg.Shell = strings.TrimSpace(a.shellInput)
	a.cfg.AutoUpdate = a.autoUpdate
	a.cfg.AutoConnect = a.autoConnect
	a.cfg.Theme = a.themeMode
	if err := SaveConfig(a.cfg); err != nil {
		log.Printf("save gui config failed: %v", err)
	}
}

func (a *guiApp) connect() {
	serverURL := NormalizeServerList(a.serverInput)
	if serverURL == "" {
		a.toast("请先填写服务器地址")
		return
	}
	a.disconnect()

	clientID := strings.TrimSpace(a.clientIDInput)
	if clientID == "" {
		if id, err := client.DefaultClientID(serverURL); err == nil {
			clientID = id
		}
	}
	RememberTrustedServer(&a.cfg, serverURL)
	a.persistConfig()

	cli := client.NewClient(serverURL, clientID, a.passwordInput, strings.TrimSpace(a.shellInput))
	cli.SetDisplayName(strings.TrimSpace(a.displayNameInput))
	cli.SetVersion("go/" + a.opts.Version)
	cli.SetUpdaterApp(a.opts.UpdaterApp)
	cli.SetReconnectDelays(a.opts.ReconnectMin, a.opts.ReconnectMax)

	cli.OnStateChange = func(snap client.RuntimeSnapshot) {
		if a.window != nil {
			a.window.Update(func() {
				a.snapshot = snap
			})
		}
	}

	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})

	explicitUpdateServer := strings.TrimSpace(os.Getenv("RDEV_UPDATE_SERVER"))
	uCtx, uCancel := context.WithCancel(ctx)
	updater.Start(uCtx, updater.Config{
		App:      a.opts.UpdaterApp,
		Version:  a.opts.Version,
		Enabled:  a.autoUpdate,
		Interval: a.opts.UpdateInterval,
		ServerURLFunc: func() (string, bool) {
			if explicitUpdateServer != "" {
				return absoluteHTTPBase(explicitUpdateServer), true
			}
			advertisedURL, serverOnly := cli.UpdateServerTarget()
			if !serverOnly && advertisedURL == "" {
				return "", false
			}
			if advertisedURL != "" {
				return advertisedURL, serverOnly
			}
			return serverHTTPBase(serverURL, cli.HTTPHost()), serverOnly
		},
	})

	a.runMu.Lock()
	a.runCancel = cancel
	a.updateStop = uCancel
	a.runDone = done
	a.activeCli = cli
	a.runMu.Unlock()

	a.snapshot = cli.Snapshot()
	a.snapshot.State = client.StateConnecting

	go func() {
		defer close(done)
		if err := cli.RunContext(ctx); err != nil {
			log.Printf("client stopped: %v", err)
		}
	}()
}

func (a *guiApp) disconnect() {
	a.runMu.Lock()
	cancel := a.runCancel
	uCancel := a.updateStop
	done := a.runDone
	a.runCancel = nil
	a.updateStop = nil
	a.runDone = nil
	a.activeCli = nil
	a.runMu.Unlock()

	if uCancel != nil {
		uCancel()
	}
	if cancel != nil {
		cancel()
	}
	if done != nil {
		select {
		case <-done:
		case <-time.After(1500 * time.Millisecond):
		}
	}
	a.snapshot.State = client.StateDisconnected
	a.snapshot.LastError = ""
}

func (a *guiApp) isRunning() bool {
	a.runMu.Lock()
	defer a.runMu.Unlock()
	return a.runCancel != nil
}

func (a *guiApp) view(c *ui.Context) {
	applyModernTheme(c, a.themeMode)
	t := c.Theme()

	a.runMu.Lock()
	cli := a.activeCli
	a.runMu.Unlock()
	if cli != nil {
		a.snapshot = cli.Snapshot()
		c.After(1 * time.Second)
	}
	if a.toastText != "" && time.Now().Before(a.toastUntil) {
		c.After(500 * time.Millisecond)
	}

	width, _ := c.Size()
	compact := width < 780

	ui.Column(c).Fill().Background(t.Background).AlignItems(ui.Stretch).Justify(ui.Start).Children(func() {
		a.renderHeader(c, t)
		if compact {
			a.renderTopNav(c, t)
		}
		ui.Row(c).FillWidth().Grow(1).MinHeight(0).AlignItems(ui.Stretch).Children(func() {
			if !compact {
				a.renderSidebar(c, t)
			}
			// Explicitly align scroll content to top-start so cards never float mid-screen.
			ui.Scroll(c).FillWidth().Grow(1).MinHeight(0).AlignItems(ui.Start).Justify(ui.Start).Children(func() {
				ui.Column(c).FillWidth().MaxWidth(1040).Padding(20, 24).Gap(16).AlignItems(ui.Stretch).Justify(ui.Start).Children(func() {
					switch a.page {
					case "settings":
						a.renderSettings(c, t)
					case "logs":
						a.renderLogs(c, t)
					case "about":
						a.renderAbout(c, t)
					default:
						a.renderOverview(c, t)
					}
				})
			})
		})
	})

	if a.pendingConfirm != nil {
		a.renderSchemeConfirmModal(c, t)
	}
	if a.toastText != "" && time.Now().Before(a.toastUntil) {
		a.renderToast(c, t)
	}
}

func (a *guiApp) renderHeader(c *ui.Context, t *ui.Theme) {
	ui.Row(c).FillWidth().Height(48).Shrink(0).Padding(0, 16).Gap(10).AlignItems(ui.Center).
		Background(t.Surface).BorderWidth(0, 0, 1, 0).BorderColor(t.Border).Children(func() {
		// Brand badge
		ui.Box(c).Size(24, 24).Shrink(0).Radius(7).Center().Background(t.Accent).Children(func() {
			ui.Text(c, "R").FontSize(13).Bold().TextColor(t.AccentText)
		})
		ui.Text(c, "RDev Client").FontSize(14).Bold().SingleLine().Shrink(0)
		ui.Box(c).Shrink(0).Center().Children(func() {
			cryDisplay.Badge(c, "Go · mygo", cryDisplay.BadgeOptions{Variant: cryDisplay.BadgeNeutral})
		})

		ui.Box(c).Grow(1)

		ui.Row(c).Gap(8).Shrink(0).AlignItems(ui.Center).Children(func() {
			ui.Box(c).Shrink(0).Center().Children(func() {
				cryDisplay.Badge(c, stateLabel(a.snapshot.State), cryDisplay.BadgeOptions{
					Variant: statusBadgeVariant(a.snapshot.State),
				})
			})
			if ui.Button(c.Key("hdr-theme"), themeButtonLabel(a.themeMode)).
				Height(28).Shrink(0).Padding(0, 10).Radius(7).FontSize(11).
				Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				a.cycleTheme()
			}
			ui.Box(c).Shrink(0).Center().Children(func() {
				cryDisplay.Badge(c, a.opts.Version, cryDisplay.BadgeOptions{Variant: cryDisplay.BadgeNeutral})
			})
		})
	})
}

func (a *guiApp) renderSidebar(c *ui.Context, t *ui.Theme) {
	logCount := len(a.logs.Snapshot())
	ui.Column(c).Width(212).FillHeight().Shrink(0).Padding(14, 10).Gap(4).
		Background(t.Surface).BorderWidth(0, 1, 0, 0).BorderColor(t.Border).AlignItems(ui.Stretch).Children(func() {
		ui.Text(c, "工作台").FontSize(11).Bold().TextColor(t.TextMuted).Padding(4, 10)
		a.navItem(c, t, "overview", "home", "概览", "")
		a.navItem(c, t, "settings", "settings", "连接配置", "")
		badge := ""
		if logCount > 0 {
			badge = fmt.Sprintf("%d", logCount)
		}
		a.navItem(c, t, "logs", "terminal", "实时日志", badge)

		ui.Box(c).Height(10)
		ui.Text(c, "系统").FontSize(11).Bold().TextColor(t.TextMuted).Padding(4, 10)
		a.navItem(c, t, "about", "info", "关于与更新", "")

		ui.Box(c).Grow(1)

		// Compact bottom status / protocol card (replaces redundant connect button)
		ui.Column(c).FillWidth().Padding(10, 12).Gap(5).Radius(9).
			Background(t.Background).Border(1, t.Border).Children(func() {
			ui.Row(c).FillWidth().Gap(6).AlignItems(ui.Center).Children(func() {
				dot := ui.Hex("#9ca3af")
				schemeLabel := "rdev:// 未注册"
				if a.schemeRegOK {
					dot = statusColor("connected", t.Dark)
					schemeLabel = "rdev:// 已注册"
				}
				ui.Box(c).Size(6, 6).Radius(999).Background(dot)
				ui.Text(c, schemeLabel).FontSize(11).Bold().TextColor(t.Text)
			})
			devID := nonEmpty(a.snapshot.ClientID, nonEmpty(a.clientIDInput, "自动分配"))
			ui.Text(c, "ID: "+devID).FontSize(11).TextColor(t.TextMuted)
		})
	})
}

func (a *guiApp) renderTopNav(c *ui.Context, t *ui.Theme) {
	ui.Row(c).FillWidth().Padding(8, 12).Gap(6).Background(t.Surface).BorderWidth(0, 0, 1, 0).BorderColor(t.Border).Children(func() {
		a.navItem(c, t, "overview", "home", "概览", "")
		a.navItem(c, t, "settings", "settings", "配置", "")
		a.navItem(c, t, "logs", "terminal", "日志", "")
		a.navItem(c, t, "about", "info", "关于", "")
	})
}

func (a *guiApp) navItem(c *ui.Context, t *ui.Theme, id, iconName, label, badge string) {
	active := a.page == id
	bg := ui.Color{}
	fg := t.TextMuted
	if active {
		bg = t.Accent.Alpha(0.14)
		fg = t.Text
	}
	row := ui.Row(c.Key("nav-"+id)).FillWidth().Padding(8, 10).Gap(9).Radius(8).
		AlignItems(ui.Center).Background(bg)
	row.Children(func() {
		indicator := ui.Color{}
		if active {
			indicator = t.Accent
		}
		ui.Box(c).Size(3, 14).Radius(2).Background(indicator)
		cryDisplay.IconView(c, iconName, cryDisplay.IconViewOptions{Size: 15})
		txt := ui.Text(c, label).FontSize(13).TextColor(fg).Grow(1)
		if active {
			txt.Bold()
		}
		if badge != "" {
			cryDisplay.Badge(c, badge, cryDisplay.BadgeOptions{Variant: cryDisplay.BadgeNeutral})
		}
	})
	if row.Clicked() {
		a.page = id
	}
}

func (a *guiApp) renderOverview(c *ui.Context, t *ui.Theme) {
	// 1. Unified Hero Connection Card (connect right from overview!)
	ui.Column(c).FillWidth().Padding(18, 20).Gap(12).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Row(c).FillWidth().AlignItems(ui.Center).Gap(10).Children(func() {
			ui.Box(c).Size(9, 9).Radius(999).Background(statusColor(string(a.snapshot.State), t.Dark))
			title := "远程连接"
			if a.snapshot.DisplayName != "" {
				title += " · " + a.snapshot.DisplayName
			}
			ui.Text(c, title).FontSize(15).Bold().Grow(1)
			ui.Text(c, stateLabel(a.snapshot.State)).FontSize(12).TextColor(statusColor(string(a.snapshot.State), t.Dark)).Bold()
		})

		ui.Row(c).FillWidth().Gap(10).AlignItems(ui.Center).Children(func() {
			ui.TextInput(c, &a.serverInput).Grow(1).Height(38).
				Placeholder("输入服务器地址，例如 tcp://1.2.3.4:8081,wss://rdev.example.com").
				Padding(0, 12).Radius(8).Background(t.Background).Border(1, t.Border)
			if a.isRunning() {
				if ui.Button(c.Key("hero-disconnect"), "断开连接").
					Height(38).Padding(0, 18).Radius(8).Background(ui.Hex("#dc2626")).TextColor(ui.Hex("#ffffff")).Bold().Clicked() {
					a.disconnect()
					a.toast("已断开连接")
				}
			} else {
				if ui.Button(c.Key("hero-connect"), "立即连接").
					Height(38).Padding(0, 18).Radius(8).Background(t.Accent).TextColor(t.AccentText).Bold().Clicked() {
					a.connect()
				}
			}
		})

		meta := fmt.Sprintf("设备 ID: %s  ·  传输: %s  ·  远程桌面: 就绪",
			nonEmpty(a.snapshot.ClientID, "连接后自动分配"),
			nonEmpty(a.snapshot.TransportKind, "待连接"))
		ui.Text(c, meta).FontSize(12).TextColor(t.TextMuted)
		if a.snapshot.LastError != "" {
			ui.Text(c, "错误: "+a.snapshot.LastError).FontSize(12).TextColor(ui.Hex("#ef4444"))
		}
	})

	// 2. Equal-height 4-column KPI Strip
	ui.Row(c).FillWidth().Gap(12).Children(func() {
		kpiCard(c, t, "终端会话", fmt.Sprintf("%d", a.snapshot.Sessions), "SSH / PTY 活跃数")
		kpiCard(c, t, "端口转发", fmt.Sprintf("%d", a.snapshot.Forwards), "TCP 隧道与监听")
		desktopVal := "空闲"
		if a.snapshot.Desktops > 0 {
			desktopVal = fmt.Sprintf("%d 路", a.snapshot.Desktops)
		}
		kpiCard(c, t, "远程桌面", desktopVal, "画面与控制会话")
		kpiCard(c, t, "文件传输", fmt.Sprintf("%d", a.snapshot.FileTransfers), "SFTP / WebRTC")
	})

	// 3. Quick Access Commands Card
	ui.Column(c).FillWidth().Padding(18, 20).Gap(10).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Row(c).FillWidth().AlignItems(ui.Center).Children(func() {
			ui.Text(c, "快速接入").FontSize(14).Bold().Grow(1)
			if ui.Button(c.Key("goto-settings"), "高级配置").
				Padding(4, 10).Radius(6).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				a.page = "settings"
			}
		})
		serverHost := parseServerHost(nonEmpty(a.snapshot.ActiveEndpoint, a.serverInput))
		sshPort := nonEmpty(a.snapshot.SSHPort, "2222")
		connected := a.snapshot.State == client.StateConnected && a.snapshot.ClientID != ""
		if !connected {
			ui.Row(c).FillWidth().Padding(12, 14).Gap(10).AlignItems(ui.Center).
				Radius(8).Background(t.Background).Border(1, t.Border).Children(func() {
				ui.Text(c, "点击「立即连接」建立会话后，这里会自动生成包含真实设备 ID 与端口的 SSH / SFTP 命令。").
					FontSize(12).TextColor(t.TextMuted).Grow(1)
				if base := serverHTTPBase(a.serverInput, a.snapshot.HTTPHost); base != "" {
					if ui.Button(c.Key("open-web-idle"), "打开 Web 控制台").
						Height(28).Padding(0, 10).Radius(6).FontSize(11).
						Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
						_ = mygo.Shell.OpenExternal(base)
					}
				}
			})
		} else {
			sshCmd := fmt.Sprintf("ssh %s@%s -p %s", a.snapshot.ClientID, serverHost, sshPort)
			sftpCmd := fmt.Sprintf("sftp -P %s %s@%s", sshPort, a.snapshot.ClientID, serverHost)
			a.copyRow(c, t, "ssh", "SSH", sshCmd)
			a.copyRow(c, t, "sftp", "SFTP", sftpCmd)
			if base := serverHTTPBase(a.serverInput, a.snapshot.HTTPHost); base != "" {
				ui.Row(c).FillWidth().Gap(10).AlignItems(ui.Center).Padding(8, 12).
					Radius(8).Background(t.Background).Border(1, t.Border).Children(func() {
					ui.Text(c, "WEB").FontSize(11).Bold().TextColor(t.Accent).Width(42)
					ui.Text(c, base).FontSize(12).TextColor(t.Text).Grow(1)
					if ui.Button(c.Key("open-web"), "打开控制台").
						Height(26).Padding(0, 10).Radius(6).FontSize(11).
						Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
						_ = mygo.Shell.OpenExternal(base)
					}
				})
			}
		}
	})

	// 4. Recent Events using CrychicUI code.Terminal
	ui.Column(c).FillWidth().Padding(18, 20).Gap(10).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Row(c).FillWidth().AlignItems(ui.Center).Children(func() {
			ui.Text(c, "最近事件").FontSize(14).Bold().Grow(1)
			if ui.Button(c.Key("goto-logs"), "查看全部日志").
				Padding(4, 10).Radius(6).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				a.page = "logs"
			}
		})
		entries := a.logs.Snapshot()
		var lines []string
		if len(entries) == 0 {
			lines = []string{"Ready · 等待连接到 RDev 服务器…"}
		} else {
			start := max(0, len(entries)-8)
			lines = make([]string, 0, len(entries)-start)
			for _, e := range entries[start:] {
				lines = append(lines, fmt.Sprintf("%s [%s] %s", e.Time.Format("15:04:05"), e.Level, e.Text))
			}
		}
		cryCode.Terminal(c.Key("overview-terminal"), "rdev-client · recent", lines, cryCode.TerminalOptions{
			Height: 160,
			Prompt: "rdev>",
		}).FillWidth()
	})
}

func kpiCard(c *ui.Context, t *ui.Theme, title, value, sub string) {
	ui.Column(c).Grow(1).MinWidth(0).Padding(14, 16).Gap(4).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Text(c, title).FontSize(11).TextColor(t.TextMuted)
		ui.Text(c, value).FontSize(20).Bold().TextColor(t.Text)
		ui.Text(c, sub).FontSize(10).TextColor(t.TextMuted)
	})
}

func (a *guiApp) copyRow(c *ui.Context, t *ui.Theme, key, label, cmd string) {
	ui.Row(c).FillWidth().Gap(10).AlignItems(ui.Center).Padding(8, 12).
		Radius(8).Background(t.Background).Border(1, t.Border).Children(func() {
		ui.Text(c, label).FontSize(11).Bold().TextColor(t.Accent).Width(42)
		ui.Text(c, cmd).FontSize(12).TextColor(t.Text).Grow(1)
		if ui.Button(c.Key("copy-"+key), "复制").
			Height(26).Padding(0, 10).Radius(6).FontSize(11).
			Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
			mygo.Clipboard.WriteText(cmd)
			a.toast("已复制 " + label + " 命令")
		}
	})
}

func (a *guiApp) renderSettings(c *ui.Context, t *ui.Theme) {
	ui.Column(c).FillWidth().Padding(20).Gap(14).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Text(c, "服务器与设备连接").FontSize(15).Bold()
		fieldRow(c, t, "服务器地址（支持逗号分隔多协议回退）", "tcp://1.2.3.4:8081,wss://rdev.example.com", &a.serverInput, false)

		// Two-column compact form rows
		ui.Row(c).FillWidth().Gap(12).Children(func() {
			ui.Column(c).Grow(1).MinWidth(0).Children(func() {
				fieldRow(c, t, "设备 ID（留空自动生成）", "my-workstation", &a.clientIDInput, false)
			})
			ui.Column(c).Grow(1).MinWidth(0).Children(func() {
				fieldRow(c, t, "显示名称（仅面板展示）", "主机名", &a.displayNameInput, false)
			})
		})
		ui.Row(c).FillWidth().Gap(12).Children(func() {
			ui.Column(c).Grow(1).MinWidth(0).Children(func() {
				fieldRow(c, t, "SSH 密码（留空为开放模式）", "可选密码", &a.passwordInput, !a.showPassword)
			})
			ui.Column(c).Grow(1).MinWidth(0).Children(func() {
				fieldRow(c, t, "默认 Shell（留空自动探测）", "/bin/bash 或 cmd.exe", &a.shellInput, false)
			})
		})

		ui.Column(c).FillWidth().Gap(8).Padding(4, 0).Children(func() {
			if cryChoice.Toggle(c, "记住密码到本地配置文件", &a.rememberPassword).Changed() {
				a.persistConfig()
			}
			if cryChoice.Toggle(c, "启动客户端时自动连接", &a.autoConnect).Changed() {
				a.persistConfig()
			}
			if cryChoice.Toggle(c, "启用后台自动更新", &a.autoUpdate).Changed() {
				a.persistConfig()
			}
		})

		ui.Row(c).FillWidth().Gap(10).Children(func() {
			if ui.Button(c.Key("save-connect"), "保存并连接").
				Padding(9, 18).Radius(8).Background(t.Accent).TextColor(t.AccentText).Bold().Clicked() {
				a.persistConfig()
				a.connect()
				a.page = "overview"
			}
			if ui.Button(c.Key("save-only"), "仅保存配置").
				Padding(9, 14).Radius(8).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				a.persistConfig()
				a.toast("配置已保存")
			}
		})
	})

	ui.Column(c).FillWidth().Padding(20).Gap(14).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Text(c, "外观与 rdev:// 协议集成").FontSize(15).Bold()
		themeIdx := 0
		switch a.themeMode {
		case "light":
			themeIdx = 1
		case "dark":
			themeIdx = 2
		}
		if cryChoice.Segments(c.Key("theme-segments"), "主题模式", []string{"跟随系统", "浅色", "深色"}, &themeIdx).Changed() {
			modes := []string{"system", "light", "dark"}
			if themeIdx >= 0 && themeIdx < len(modes) {
				a.themeMode = modes[themeIdx]
				mygo.Theme.SetSource(themeSourceFor(a.themeMode))
				a.persistConfig()
			}
		}
		status := "未注册"
		if a.schemeRegOK {
			status = "已注册"
		}
		ui.Row(c).FillWidth().AlignItems(ui.Center).Gap(10).Padding(12, 14).Radius(9).
			Background(t.Background).Border(1, t.Border).Children(func() {
			ui.Column(c).Grow(1).Gap(2).Children(func() {
				ui.Text(c, "rdev:// URL Scheme 状态："+status).FontSize(13).Bold()
				if a.schemeStatus != "" {
					ui.Text(c, a.schemeStatus).FontSize(11).TextColor(t.TextMuted)
				}
			})
			if ui.Button(c.Key("reg-scheme"), "设为默认处理程序").
				Padding(7, 12).Radius(8).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				if err := mygo.App.RegisterURLScheme("rdev"); err != nil {
					a.schemeRegOK = mygo.App.IsURLSchemeRegistered("rdev")
					a.schemeStatus = err.Error()
					a.toast("注册失败：" + err.Error())
				} else {
					a.schemeRegOK = true
					a.schemeStatus = "已注册为当前用户默认处理程序"
					a.toast("已将当前 Go 客户端设为 rdev:// 默认处理程序")
				}
			}
		})
	})
}

func fieldRow(c *ui.Context, t *ui.Theme, label, placeholder string, val *string, masked bool) {
	ui.Column(c).FillWidth().Gap(5).Children(func() {
		ui.Text(c, label).FontSize(12).TextColor(t.TextMuted)
		in := ui.TextInput(c, val).FillWidth().Placeholder(placeholder).
			Padding(8, 11).Radius(8).Background(t.Background).Border(1, t.Border)
		if masked {
			in.Password()
		}
	})
}

func (a *guiApp) themeChip(c *ui.Context, t *ui.Theme, mode, label string) {
	active := a.themeMode == mode
	bg := t.SurfaceHover
	fg := t.Text
	if active {
		bg = t.Accent
		fg = t.AccentText
	}
	if ui.Button(c.Key("theme-"+mode), label).Padding(6, 14).Radius(7).Background(bg).TextColor(fg).Clicked() {
		a.themeMode = mode
		mygo.Theme.SetSource(themeSourceFor(mode))
		a.persistConfig()
	}
}

func (a *guiApp) cycleTheme() {
	switch a.themeMode {
	case "system":
		a.themeMode = "dark"
	case "dark":
		a.themeMode = "light"
	default:
		a.themeMode = "system"
	}
	mygo.Theme.SetSource(themeSourceFor(a.themeMode))
	a.persistConfig()
}

func (a *guiApp) renderLogs(c *ui.Context, t *ui.Theme) {
	ui.Column(c).FillWidth().Padding(18, 20).Gap(12).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Row(c).FillWidth().Gap(8).AlignItems(ui.Center).Wrap().Children(func() {
			ui.Text(c, "实时运行日志").FontSize(15).Bold().Grow(1)
			levels := []string{"ALL", "INFO", "WARN", "ERROR"}
			lvlIdx := 0
			for i, l := range levels {
				if l == a.logFilter {
					lvlIdx = i
					break
				}
			}
			if cryChoice.Segments(c.Key("log-level-seg"), "日志级别", levels, &lvlIdx).Changed() {
				if lvlIdx >= 0 && lvlIdx < len(levels) {
					a.logFilter = levels[lvlIdx]
				}
			}
			if ui.Button(c.Key("copy-logs"), "复制全部").Padding(4, 10).Radius(6).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				var b strings.Builder
				for _, e := range a.logs.Snapshot() {
					fmt.Fprintf(&b, "%s [%s] %s\n", e.Time.Format("15:04:05"), e.Level, e.Text)
				}
				mygo.Clipboard.WriteText(b.String())
				a.toast("已复制日志到剪贴板")
			}
			if ui.Button(c.Key("clear-logs"), "清空").Padding(4, 10).Radius(6).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
				a.logs.Clear()
			}
		})
		ui.TextInput(c, &a.logSearch).FillWidth().Placeholder("按关键字过滤日志…").
			Padding(8, 11).Radius(8).Background(t.Background).Border(1, t.Border)

		entries := a.logs.Snapshot()
		needle := strings.ToLower(strings.TrimSpace(a.logSearch))
		lines := make([]string, 0, len(entries))
		for _, e := range entries {
			if a.logFilter != "ALL" && e.Level != a.logFilter {
				continue
			}
			if needle != "" && !strings.Contains(strings.ToLower(e.Text), needle) {
				continue
			}
			lines = append(lines, fmt.Sprintf("%s [%s] %s", e.Time.Format("15:04:05"), e.Level, e.Text))
		}
		if len(lines) == 0 {
			lines = []string{"(暂无匹配的日志记录)"}
		}
		cryCode.Terminal(c.Key("full-logs-terminal"), "rdev-client · logs", lines, cryCode.TerminalOptions{
			Height: 380,
			Prompt: "rdev>",
		}).FillWidth()
	})
}

func (a *guiApp) renderAbout(c *ui.Context, t *ui.Theme) {
	ui.Column(c).FillWidth().Padding(20).Gap(12).
		Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
		ui.Row(c).Gap(12).AlignItems(ui.Center).Children(func() {
			ui.Box(c).Size(40, 40).Radius(10).Center().Background(t.Accent).Children(func() {
				ui.Text(c, "R").FontSize(20).Bold().TextColor(t.AccentText)
			})
			ui.Column(c).Gap(2).Children(func() {
				ui.Text(c, "RDev Client").FontSize(16).Bold()
				ui.Text(c, fmt.Sprintf("Go (mygo 原生 GUI) · %s · %s/%s", a.opts.Version, runtime.GOOS, runtime.GOARCH)).
					FontSize(12).TextColor(t.TextMuted)
			})
		})
		if a.configPathLabel != "" {
			ui.Text(c, "配置文件："+a.configPathLabel).FontSize(12).TextColor(t.TextMuted).
				Padding(10, 12).Radius(8).Background(t.Background).Border(1, t.Border).FillWidth()
		}
	})
}

func (a *guiApp) renderSchemeConfirmModal(c *ui.Context, t *ui.Theme) {
	req := a.pendingConfirm
	ui.Box(c).Fill().Center().Background(ui.RGBA(0, 0, 0, 0.55)).Children(func() {
		ui.Column(c).Width(460).Padding(22).Gap(12).
			Background(t.Surface).Border(1, t.Border).Radius(12).Children(func() {
			ui.Text(c, "确认连接至外部 RDev 服务器？").FontSize(16).Bold()
			ui.Text(c, "浏览器通过 rdev:// 协议请求将本机连接到以下服务器，连接后对方将获得远程终端与文件管理权限：").
				FontSize(12).TextColor(t.TextMuted)
			ui.Text(c, req.ServerURL).FontSize(13).Bold().
				Padding(8, 12).Radius(8).Background(t.Background).Border(1, t.Border).FillWidth()
			ui.Row(c).FillWidth().Gap(10).Justify(ui.End).Children(func() {
				if ui.Button(c.Key("scheme-cancel"), "取消").
					Padding(8, 14).Radius(8).Background(t.SurfaceHover).TextColor(t.Text).Clicked() {
					a.pendingConfirm = nil
				}
				if ui.Button(c.Key("scheme-confirm"), "信任并连接").
					Padding(8, 16).Radius(8).Background(t.Accent).TextColor(t.AccentText).Bold().Clicked() {
					a.applySchemeRequest(*req, true)
				}
			})
		})
	})
}

func (a *guiApp) renderToast(c *ui.Context, t *ui.Theme) {
	ui.Box(c).Fill().AlignItems(ui.Center).Justify(ui.End).Padding(20).Children(func() {
		ui.Text(c, a.toastText).FontSize(12).TextColor(t.InverseText).
			Padding(8, 14).Radius(8).Background(t.Inverse)
	})
}

func statusBadgeVariant(s client.ConnectionState) cryDisplay.BadgeVariant {
	switch s {
	case client.StateConnected:
		return cryDisplay.BadgeSuccess
	case client.StateConnecting, client.StateReconnecting:
		return cryDisplay.BadgeWarning
	case client.StateReplaced:
		return cryDisplay.BadgeDanger
	default:
		return cryDisplay.BadgeNeutral
	}
}

func stateLabel(s client.ConnectionState) string {
	switch s {
	case client.StateConnected:
		return "已连接"
	case client.StateConnecting:
		return "连接中…"
	case client.StateReconnecting:
		return "重连中…"
	case client.StateReplaced:
		return "连接已被其他实例替换"
	default:
		return "未连接"
	}
}

func themeButtonLabel(mode string) string {
	switch mode {
	case "dark":
		return "☾ 深色"
	case "light":
		return "☀ 浅色"
	default:
		return "◐ 自动"
	}
}

func nonEmpty(v, fallback string) string {
	if strings.TrimSpace(v) == "" {
		return fallback
	}
	return v
}

func parseServerHost(serverURL string) string {
	u := strings.TrimSpace(strings.Split(serverURL, ",")[0])
	for _, scheme := range []string{"tcp://", "kcp://", "udp://", "ws://", "wss://", "http://", "https://"} {
		u = strings.TrimPrefix(u, scheme)
	}
	if idx := strings.Index(u, "/"); idx >= 0 {
		u = u[:idx]
	}
	host, _, err := net.SplitHostPort(u)
	if err != nil {
		return u
	}
	return host
}

func serverHTTPBase(serverURL, httpHost string) string {
	for _, endpoint := range strings.Split(serverURL, ",") {
		if base := absoluteHTTPBase(endpoint); base != "" {
			return base
		}
	}
	return absoluteHTTPBase(httpHost)
}

func absoluteHTTPBase(raw string) string {
	raw = strings.TrimSpace(raw)
	switch {
	case strings.HasPrefix(raw, "wss://"):
		raw = "https://" + strings.TrimPrefix(raw, "wss://")
	case strings.HasPrefix(raw, "ws://"):
		raw = "http://" + strings.TrimPrefix(raw, "ws://")
	case raw != "" && !strings.Contains(raw, "://"):
		raw = "http://" + raw
	}
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" || (u.Scheme != "http" && u.Scheme != "https") {
		return ""
	}
	return u.Scheme + "://" + u.Host
}
