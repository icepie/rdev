package server

import (
	"encoding/json"
	"log"
	"net/http"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/lxzan/gws"
	"rdev/internal/protocol"
)

type desktopMsg struct {
	Retryable           bool                          `json:"retryable,omitempty"`
	Op                  string                        `json:"op"`
	Message             string                        `json:"message,omitempty"`
	Device              string                        `json:"device,omitempty"`
	Session             string                        `json:"session,omitempty"`
	StatusCode          int                           `json:"statusCode,omitempty"`
	Width               int                           `json:"width,omitempty"`
	Height              int                           `json:"height,omitempty"`
	Format              string                        `json:"format,omitempty"`
	Codec               string                        `json:"codec,omitempty"`
	EncoderBackend      string                        `json:"encoderBackend,omitempty"`
	EncoderAcceleration string                        `json:"encoderAcceleration,omitempty"`
	Description         []byte                        `json:"description,omitempty"`
	Mode                string                        `json:"mode,omitempty"`
	Source              string                        `json:"source,omitempty"`
	Quality             int                           `json:"quality,omitempty"`
	FPS                 int                           `json:"fps,omitempty"`
	InputBackend        string                        `json:"inputBackend,omitempty"`
	ShowCursor          *bool                         `json:"showCursor,omitempty"`
	Desktop             *protocol.DesktopCapabilities `json:"desktop,omitempty"`
	RTCType             string                        `json:"rtcType,omitempty"`
	RTCData             json.RawMessage               `json:"rtcData,omitempty"`
	Pass                string                        `json:"password,omitempty"`
	InputType           string                        `json:"inputType,omitempty"`
	X                   int                           `json:"x,omitempty"`
	Y                   int                           `json:"y,omitempty"`
	Button              int                           `json:"button,omitempty"`
	DeltaX              int                           `json:"deltaX,omitempty"`
	DeltaY              int                           `json:"deltaY,omitempty"`
	Key                 string                        `json:"key,omitempty"`
	KeyCode             string                        `json:"code,omitempty"`
	CtrlKey             bool                          `json:"ctrlKey,omitempty"`
	AltKey              bool                          `json:"altKey,omitempty"`
	ShiftKey            bool                          `json:"shiftKey,omitempty"`
	MetaKey             bool                          `json:"metaKey,omitempty"`
	PointerType         string                        `json:"pointerType,omitempty"`
	PointerID           int                           `json:"pointerId,omitempty"`
	Pressure            float64                       `json:"pressure,omitempty"`
	TiltX               int                           `json:"tiltX,omitempty"`
	TiltY               int                           `json:"tiltY,omitempty"`
	Twist               int                           `json:"twist,omitempty"`
	ClipboardAction     string                        `json:"clipboardAction,omitempty"`
	ClipboardItems      []protocol.ClipboardItem      `json:"clipboardItems,omitempty"`
	Text                string                        `json:"text,omitempty"`
	MaxBytes            int                           `json:"maxBytes,omitempty"`
	Formats             []string                      `json:"formats,omitempty"`
}

type desktopRoute struct {
	automation *automationDesktop
	id         string
	clientID   string
	conn       *desktopBrowserConn
	vnc        *vncConn
	stream     *vncDesktopStream
	rtc        *desktopRTCConn
}

type desktopBrowserConn struct {
	srv            *Server
	socket         *gws.Conn
	deviceID       string
	session        string
	client         *ClientConn
	request        protocol.Message
	authOK         bool
	formatMode     atomic.Int32 // 0=unset (use request.Format), 1=mjpeg, 2=h264
	writeMu        sync.Mutex
	frameCh        chan []byte
	frameOnce      sync.Once
	inputMu        sync.Mutex
	lastCursorMove time.Time
	lastInputError time.Time
	frameWidth     int
	frameHeight    int
	done           chan struct{}
	once           sync.Once
}

type desktopWSHandler struct {
	authorized *ClientConn
	gws.BuiltinEventHandler
	srv         *Server
	adminBypass bool // valid admin token: skip device password
}

func (h *desktopWSHandler) OnOpen(socket *gws.Conn) {
	deviceID, _ := socket.Session().Load("deviceID")
	if deviceID == nil || deviceID.(string) == "" {
		h.sendJSON(socket, desktopMsg{Op: "error", Message: "missing device"})
		socket.WriteClose(1000, nil)
		return
	}
	h.srv.mu.RLock()
	client, ok := h.srv.clients[deviceID.(string)]
	h.srv.mu.RUnlock()
	if !ok {
		h.sendJSON(socket, desktopMsg{Op: "error", Message: "device not connected", Retryable: true})
		socket.WriteClose(1000, nil)
		return
	}

	bc := &desktopBrowserConn{srv: h.srv, socket: socket, deviceID: client.ID, client: client, request: desktopRequestFromSession(socket), frameCh: make(chan []byte, 60), done: make(chan struct{})}
	socket.Session().Store("desktopConn", bc)
	if client.Password != "" && !h.adminBypass && h.authorized != client {
		h.sendJSON(socket, desktopMsg{Op: "auth", Device: client.ID, Message: "device password required"})
		return
	}
	h.start(bc)
}

func (h *desktopWSHandler) OnClose(socket *gws.Conn, err error) {
	bc := desktopConnFromSocket(socket)
	if bc == nil {
		return
	}
	bc.close()
}

func (h *desktopWSHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer message.Close()
	if message.Opcode != gws.OpcodeText {
		return
	}
	bc := desktopConnFromSocket(socket)
	if bc == nil {
		return
	}
	var msg desktopMsg
	if err := json.Unmarshal(message.Bytes(), &msg); err != nil {
		return
	}
	switch msg.Op {
	case "auth", "start":
		if bc.authOK {
			return
		}
		bc.request = mergeDesktopRequest(bc.request, msg)
		if msg.Op == "start" && bc.client.Password != "" {
			bc.writeJSON(desktopMsg{Op: "auth", Device: bc.deviceID, Message: "device password required"})
			return
		}
		// Constant-time compare of password fingerprints against timing leaks.
		if bc.client.Password == "" || constantTimeEqual(passwordFingerprint(msg.Pass), passwordFingerprint(bc.client.Password)) {
			h.start(bc)
			return
		}
		bc.writeJSON(desktopMsg{Op: "auth_fail", Device: bc.deviceID, Message: "wrong password"})
	case "input":
		input, ok := bc.prepareInput(msg)
		if !ok {
			return
		}
		if msg.InputType != "cursor_move" {
			defer bc.srv.beginDesktopManualInput(bc.deviceID)()
		}
		bc.client.Send(input)
	case "clipboard_get":
		if bc.authOK && bc.session != "" && bc.client.Desktop != nil && bc.client.Desktop.Clipboard {
			bc.client.Send(&protocol.Message{Type: protocol.MsgDesktopClipboard, SessionID: bc.session, ClipboardAction: "get"})
		}
	case "clipboard_set":
		if bc.authOK && bc.session != "" && bc.client.Desktop != nil && bc.client.Desktop.Clipboard {
			defer bc.srv.beginDesktopManualInput(bc.deviceID)()
			bc.client.Send(&protocol.Message{Type: protocol.MsgDesktopClipboard, SessionID: bc.session, ClipboardAction: "set", ClipboardItems: msg.ClipboardItems, Text: msg.Text})
		}

	case "close":
		bc.close()
	}
}

func (h *desktopWSHandler) start(bc *desktopBrowserConn) {
	if bc.authOK {
		return
	}
	bc.authOK = true
	bc.setFormatH264(bc.request.Format == "h264")
	bc.session = generateID()
	bc.srv.desktopMu.Lock()
	bc.srv.desktops[bc.session] = &desktopRoute{id: bc.session, clientID: bc.deviceID, conn: bc}
	bc.srv.desktopMu.Unlock()
	bc.writeJSON(desktopMsg{Op: "auth_ok", Device: bc.deviceID, Session: bc.session})
	bc.writeJSON(desktopMsg{Op: "starting", Device: bc.deviceID, Session: bc.session})
	bc.startFrameWriter()
	startMsg := bc.request
	startMsg.Type = protocol.MsgDesktopStart
	startMsg.SessionID = bc.session
	bc.client.Send(&startMsg)
}

func desktopRequestFromSession(socket *gws.Conn) protocol.Message {
	raw, _ := socket.Session().Load("desktopRequest")
	if request, ok := raw.(protocol.Message); ok {
		return normalizeDesktopRequest(request)
	}
	return defaultDesktopRequest()
}

func desktopRequestFromQuery(r *http.Request) protocol.Message {
	q := r.URL.Query()
	request := protocol.Message{
		FPS:            parseDesktopInt(q.Get("fps")),
		Quality:        parseDesktopInt(q.Get("quality")),
		Width:          parseDesktopInt(q.Get("width")),
		Height:         parseDesktopInt(q.Get("height")),
		Format:         q.Get("format"),
		EncoderBackend: q.Get("encoderBackend"),
		Source:         q.Get("source"),
		InputBackend:   q.Get("inputBackend"),
		ShowCursor:     parseDesktopBool(q.Get("showCursor"), false),
	}
	return normalizeDesktopRequest(request)
}

func mergeDesktopRequest(base protocol.Message, msg desktopMsg) protocol.Message {
	if msg.FPS != 0 {
		base.FPS = msg.FPS
	}
	if msg.Quality != 0 {
		base.Quality = msg.Quality
	}
	if msg.Width != 0 {
		base.Width = msg.Width
	}
	if msg.Height != 0 {
		base.Height = msg.Height
	}
	if msg.Source != "" {
		base.Source = msg.Source
	}
	if msg.InputBackend != "" {
		base.InputBackend = msg.InputBackend
	}
	if msg.ShowCursor != nil {
		base.ShowCursor = *msg.ShowCursor
	}
	if msg.Format != "" {
		base.Format = msg.Format
	}
	if msg.EncoderBackend != "" {
		base.EncoderBackend = msg.EncoderBackend
	}
	return normalizeDesktopRequest(base)
}

func defaultDesktopRequest() protocol.Message {
	return normalizeDesktopRequest(protocol.Message{})
}

func normalizeDesktopRequest(request protocol.Message) protocol.Message {
	switch request.Format {
	case "h264", "mjpeg":
	default:
		request.Format = ""
	}
	switch request.EncoderBackend {
	case "", "auto":
		request.EncoderBackend = ""
	case "hardware", "nvenc", "vaapi", "videotoolbox", "mediafoundation":
		if request.Format == "" {
			request.Format = "h264"
		}
	case "cpu", "software":
		request.EncoderBackend = "cpu"
		if request.Format == "" {
			request.Format = "h264"
		}
	case "mjpeg", "jpeg":
		request.EncoderBackend = "mjpeg"
		request.Format = "mjpeg"
	default:
		request.EncoderBackend = ""
	}
	if request.FPS <= 0 {
		request.FPS = 60
	}
	if request.FPS > 240 {
		request.FPS = 240
	}
	if request.Quality <= 0 {
		request.Quality = 85
	}
	if request.Quality > 100 {
		request.Quality = 100
	}
	if request.Quality < 1 {
		request.Quality = 1
	}
	if request.Width < 0 {
		request.Width = 0
	}
	if request.Height < 0 {
		request.Height = 0
	}
	if request.Width > 15360 {
		request.Width = 15360
	}
	if request.Height > 8640 {
		request.Height = 8640
	}
	if request.Source == "" {
		request.Source = "auto"
	}
	if request.InputBackend == "" {
		request.InputBackend = "auto"
	}
	return request
}

func parseDesktopInt(value string) int {
	if value == "" {
		return 0
	}
	n, _ := strconv.Atoi(value)
	return n
}

func parseDesktopBool(value string, fallback bool) bool {
	if value == "" {
		return fallback
	}
	b, err := strconv.ParseBool(value)
	if err != nil {
		return fallback
	}
	return b
}

func (h *desktopWSHandler) sendJSON(socket *gws.Conn, msg desktopMsg) {
	data, _ := json.Marshal(msg)
	_ = socket.SetWriteDeadline(time.Now().Add(10 * time.Second))
	_ = socket.WriteMessage(gws.OpcodeText, data)
	_ = socket.SetWriteDeadline(time.Time{})
}

func desktopConnFromSocket(socket *gws.Conn) *desktopBrowserConn {
	raw, _ := socket.Session().Load("desktopConn")
	if raw == nil {
		return nil
	}
	bc, _ := raw.(*desktopBrowserConn)
	return bc
}

func (bc *desktopBrowserConn) writeJSON(msg desktopMsg) error {
	data, _ := json.Marshal(msg)
	return bc.write(gws.OpcodeText, data)
}

func (bc *desktopBrowserConn) writeBinary(data []byte) error {
	return bc.write(gws.OpcodeBinary, data)
}

func (bc *desktopBrowserConn) write(opcode gws.Opcode, data []byte) error {
	bc.writeMu.Lock()
	defer bc.writeMu.Unlock()
	_ = bc.socket.SetWriteDeadline(time.Now().Add(10 * time.Second))
	err := bc.socket.WriteMessage(opcode, data)
	_ = bc.socket.SetWriteDeadline(time.Time{})
	return err
}

func (bc *desktopBrowserConn) startFrameWriter() {
	bc.frameOnce.Do(func() {
		go func() {
			for {
				select {
				case <-bc.done:
					return
				case frame := <-bc.frameCh:
					if len(frame) == 0 {
						continue
					}
					if err := bc.writeBinary(frame); err != nil {
						bc.close()
						return
					}
				}
			}
		}()
	})
}

func (bc *desktopBrowserConn) setFormatH264(h264 bool) {
	if h264 {
		bc.formatMode.Store(2)
		return
	}
	bc.formatMode.Store(1)
}

func (bc *desktopBrowserConn) isH264Format() bool {
	switch bc.formatMode.Load() {
	case 2:
		return true
	case 1:
		return false
	default:
		return bc.request.Format == "h264"
	}
}

func (bc *desktopBrowserConn) enqueueFrame(data []byte) {
	if len(data) == 0 {
		return
	}
	frame := append([]byte(nil), data...)
	// H.264 P-frames depend on every earlier frame. Never block the shared
	// device read loop for a stalled browser: if the H.264 queue overflows,
	// disconnect only this browser so other sessions keep running.
	if bc.isH264Format() {
		select {
		case <-bc.done:
			return
		case bc.frameCh <- frame:
			return
		default:
			go bc.close()
			return
		}
	}
	for {
		select {
		case <-bc.frameCh:
		default:
			goto sendLatest
		}
	}
sendLatest:
	select {
	case <-bc.done:
	case bc.frameCh <- frame:
	default:
	}
}

func (bc *desktopBrowserConn) prepareInput(msg desktopMsg) (*protocol.Message, bool) {
	if !bc.authOK || bc.session == "" {
		return nil, false
	}
	if bc.client.Desktop == nil || !bc.client.Desktop.Input {
		if msg.InputType != "cursor_move" {
			bc.inputError("desktop input is not available")
			return nil, false
		}
	}
	bc.inputMu.Lock()
	defer bc.inputMu.Unlock()
	switch msg.InputType {
	case "cursor_move":
		now := time.Now()
		if now.Sub(bc.lastCursorMove) < 16*time.Millisecond {
			return nil, false
		}
		bc.lastCursorMove = now
		msg.X, msg.Y = bc.clampPoint(msg.X, msg.Y)
	case "mouse_move":
		msg.PointerType = normalizePointerType(msg.PointerType)
		msg.Pressure = normalizePressure(msg.Pressure)
		msg.TiltX = normalizeTilt(msg.TiltX)
		msg.TiltY = normalizeTilt(msg.TiltY)
		msg.Twist = normalizeTwist(msg.Twist)
		msg.X, msg.Y = bc.clampPoint(msg.X, msg.Y)
	case "mouse_down", "mouse_up":
		msg.PointerType = normalizePointerType(msg.PointerType)
		msg.Pressure = normalizePressure(msg.Pressure)
		msg.TiltX = normalizeTilt(msg.TiltX)
		msg.TiltY = normalizeTilt(msg.TiltY)
		msg.Twist = normalizeTwist(msg.Twist)
		msg.X, msg.Y = bc.clampPoint(msg.X, msg.Y)
		if msg.Button < 0 || msg.Button > 4 {
			bc.inputError("unsupported mouse button")
			return nil, false
		}
	case "wheel":
		msg.PointerType = normalizePointerType(msg.PointerType)
		msg.X, msg.Y = bc.clampPoint(msg.X, msg.Y)
		if msg.DeltaX > 2000 {
			msg.DeltaX = 2000
		}
		if msg.DeltaX < -2000 {
			msg.DeltaX = -2000
		}
		if msg.DeltaY > 2000 {
			msg.DeltaY = 2000
		}
		if msg.DeltaY < -2000 {
			msg.DeltaY = -2000
		}
	case "key_down", "key_up":
		if len(msg.Key) > 64 || len(msg.KeyCode) > 64 {
			bc.inputError("invalid key event")
			return nil, false
		}
	default:
		bc.inputError("unsupported input event")
		return nil, false
	}
	return &protocol.Message{
		Type: protocol.MsgDesktopInput, SessionID: bc.session, InputType: msg.InputType,
		X: msg.X, Y: msg.Y, Button: msg.Button, DeltaX: msg.DeltaX, DeltaY: msg.DeltaY,
		Key: msg.Key, Code: msg.KeyCode, CtrlKey: msg.CtrlKey, AltKey: msg.AltKey, ShiftKey: msg.ShiftKey, MetaKey: msg.MetaKey, InputBackend: bc.request.InputBackend,
		PointerType: msg.PointerType, PointerID: msg.PointerID, Pressure: msg.Pressure,
		TiltX: msg.TiltX, TiltY: msg.TiltY, Twist: msg.Twist,
	}, true
}

func normalizePointerType(pointerType string) string {
	switch pointerType {
	case "touch", "pen":
		return pointerType
	default:
		return "mouse"
	}
}

func normalizePressure(pressure float64) float64 {
	if pressure < 0 {
		return 0
	}
	if pressure > 1 {
		return 1
	}
	return pressure
}

func normalizeTilt(tilt int) int {
	if tilt < -90 {
		return -90
	}
	if tilt > 90 {
		return 90
	}
	return tilt
}

func normalizeTwist(twist int) int {
	if twist == 0 {
		return 0
	}
	twist %= 360
	if twist < 0 {
		twist += 360
	}
	return twist
}

func (bc *desktopBrowserConn) clampPoint(x, y int) (int, int) {
	if x < 0 {
		x = 0
	}
	if y < 0 {
		y = 0
	}
	if bc.frameWidth > 0 && x >= bc.frameWidth {
		x = bc.frameWidth - 1
	}
	if bc.frameHeight > 0 && y >= bc.frameHeight {
		y = bc.frameHeight - 1
	}
	return x, y
}

func (bc *desktopBrowserConn) inputError(message string) {
	if bc.socket == nil {
		return
	}
	now := time.Now()
	if now.Sub(bc.lastInputError) < 2*time.Second {
		return
	}
	bc.lastInputError = now
	bc.writeJSON(desktopMsg{Op: "input_error", Session: bc.session, Message: message})
}

func (bc *desktopBrowserConn) close() {
	bc.once.Do(func() {
		close(bc.done)
		if bc.session != "" && bc.srv != nil {
			bc.srv.desktopMu.Lock()
			route := bc.srv.desktops[bc.session]
			var rtc *desktopRTCConn
			if route != nil && route.conn == bc {
				rtc = route.rtc
				if rtc == nil {
					delete(bc.srv.desktops, bc.session)
				} else {
					route.conn = nil
				}
			}
			bc.srv.desktopMu.Unlock()
			if rtc != nil {
				rtc.close(true)
			}
			if bc.client != nil {
				bc.client.Send(&protocol.Message{Type: protocol.MsgDesktopClose, SessionID: bc.session})
			}
		}
		if bc.socket != nil {
			bc.writeMu.Lock()
			_ = bc.socket.SetWriteDeadline(time.Now().Add(2 * time.Second))
			_ = bc.socket.WriteClose(1000, nil)
			_ = bc.socket.SetWriteDeadline(time.Time{})
			bc.writeMu.Unlock()
		}
	})
}

func (s *Server) handleDesktopMessage(msg *protocol.Message) {
	if msg.SessionID == "" {
		return
	}
	s.desktopMu.RLock()
	route := s.desktops[msg.SessionID]
	var (
		automation *automationDesktop
		vnc        *vncConn
		stream     *vncDesktopStream
		conn       *desktopBrowserConn
	)
	if route != nil {
		automation = route.automation
		vnc = route.vnc
		stream = route.stream
		conn = route.conn
	}
	s.desktopMu.RUnlock()
	if route == nil {
		return
	}
	if automation != nil {
		automation.message(msg)
		return
	}
	switch msg.Type {
	case protocol.MsgDesktopReady:
		if vnc != nil {
			vnc.handleReady(msg)
			return
		}
		if stream != nil {
			stream.handleReady(msg)
			return
		}
		if conn == nil {
			return
		}
		op := "ready"
		if msg.Error != "" {
			op = "error"
		}
		conn.inputMu.Lock()
		conn.frameWidth = msg.Width
		conn.frameHeight = msg.Height
		if msg.Error == "" {
			conn.request.Format = msg.Format
			conn.setFormatH264(msg.Format == "h264")
		}
		conn.inputMu.Unlock()
		conn.writeJSON(desktopMsg{Op: op, Session: msg.SessionID, Width: msg.Width, Height: msg.Height, Format: msg.Format, Codec: msg.Codec, Description: msg.Description, EncoderBackend: msg.EncoderBackend, EncoderAcceleration: msg.EncoderAcceleration, Source: msg.Source, FPS: msg.FPS, InputBackend: msg.InputBackend, Desktop: msg.DesktopCapabilities, Message: msg.Error})
	case protocol.MsgDesktopClipboard:
		if conn == nil {
			return
		}
		op := "clipboard_content"
		if msg.ClipboardAction == "error" || msg.Error != "" {
			op = "clipboard_error"
		}
		conn.writeJSON(desktopMsg{Op: op, Session: msg.SessionID, ClipboardItems: msg.ClipboardItems, Text: msg.Text, Message: msg.Error})
	case protocol.MsgDesktopClose:
		if vnc != nil {
			vnc.handleClose(msg)
			return
		}
		if stream != nil {
			stream.handleClose(msg)
			return
		}
		if conn == nil {
			return
		}
		conn.writeJSON(desktopMsg{Op: "closed", Session: msg.SessionID, Format: msg.Format, EncoderBackend: msg.EncoderBackend, Message: msg.Error})
		conn.close()
	}
}

func (s *Server) handleDesktopFrame(sessionID string, data []byte) {
	if len(data) == 0 {
		return
	}
	s.desktopMu.RLock()
	route := s.desktops[sessionID]
	var (
		automation *automationDesktop
		vnc        *vncConn
		stream     *vncDesktopStream
		conn       *desktopBrowserConn
	)
	if route != nil {
		automation = route.automation
		vnc = route.vnc
		stream = route.stream
		conn = route.conn
	}
	s.desktopMu.RUnlock()
	if route == nil {
		return
	}
	if automation != nil {
		automation.frame(data)
		return
	}
	if vnc != nil {
		vnc.enqueueFrame(data)
		return
	}
	if stream != nil {
		stream.enqueueFrame(data)
		return
	}
	if conn == nil {
		return
	}
	conn.enqueueFrame(data)
}

func (s *Server) closeDesktopForClient(clientID string) {
	s.automationMu.Lock()
	delete(s.desktopOwners, clientID)
	s.automationMu.Unlock()
	s.desktopMu.Lock()
	var routes []*desktopRoute
	for id, route := range s.desktops {
		if route.clientID == clientID {
			routes = append(routes, route)
			delete(s.desktops, id)
		}
	}
	s.desktopMu.Unlock()
	for _, route := range routes {
		if route.rtc != nil {
			route.rtc.close(false)
		}
		if route.automation != nil {
			close(route.automation.done)
			continue
		}
		if route.stream != nil {
			route.stream.closeDeviceDisconnected()
			continue
		}
		if route.vnc != nil {
			route.vnc.close()
			continue
		}
		if route.conn != nil {
			route.conn.writeJSON(desktopMsg{Op: "closed", Session: route.id, Message: "device disconnected"})
			route.conn.close()
		}
	}
}

// HandleDesktopWS handles browser remote desktop WebSocket connections.
func (s *Server) HandleDesktopWS(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if !requireOrigin(w, r) {
		return
	}
	s.serveDesktopWS(w, r, r.URL.Query().Get("device"), nil)
}

func (s *Server) serveDesktopWS(w http.ResponseWriter, r *http.Request, deviceID string, authorized *ClientConn) {
	request := desktopRequestFromQuery(r)
	upgrader := gws.NewUpgrader(&desktopWSHandler{srv: s, adminBypass: s.deviceAuthBypassed(r), authorized: authorized}, &gws.ServerOption{
		ReadMaxPayloadSize: 1024 * 1024,
		ParallelGolimit:    runtime.GOMAXPROCS(0),
		Authorize: func(r *http.Request, session gws.SessionStorage) bool {
			session.Store("deviceID", deviceID)
			session.Store("desktopRequest", request)
			return true
		},
		PermessageDeflate: gws.PermessageDeflate{
			Enabled: false,
		},
	})
	socket, err := upgrader.Upgrade(w, r)
	if err != nil {
		log.Printf("desktop ws upgrade error: %v", err)
		return
	}
	socket.ReadLoop()
}
