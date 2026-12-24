package server

import (
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/lxzan/gws"
	"rdev/internal/protocol"
)

const (
	// One writer goroutine owns each browser WebSocket. Producers enqueue
	// without blocking; queue overflow or a failed write closes the socket.
	fileSocketWriteWait = 10 * time.Second
	fileSocketSendQueue = 256
	fileSocketSendBytes = 8 << 20
)

type fileMsg struct {
	Code         string               `json:"code,omitempty"`
	Content      string               `json:"content,omitempty"`
	PreviewURL   string               `json:"previewUrl,omitempty"`
	Encoding     string               `json:"encoding,omitempty"`
	Mime         string               `json:"mime,omitempty"`
	Op           string               `json:"op"`
	DeviceID     string               `json:"deviceId,omitempty"`
	RequestID    string               `json:"requestId,omitempty"`
	TaskID       string               `json:"taskId,omitempty"`
	RTCType      string               `json:"rtcType,omitempty"`
	RTCData      json.RawMessage      `json:"rtcData,omitempty"`
	Path         string               `json:"path,omitempty"`
	From         string               `json:"from,omitempty"`
	To           string               `json:"to,omitempty"`
	ParentPath   string               `json:"parentPath,omitempty"`
	Name         string               `json:"name,omitempty"`
	Size         int64                `json:"size,omitempty"`
	SHA256       string               `json:"sha256,omitempty"`
	PrefixSHA256 string               `json:"prefixSha256,omitempty"`
	Restart      bool                 `json:"restart,omitempty"`
	Offset       int64                `json:"offset,omitempty"`
	Length       int64                `json:"length,omitempty"`
	Limit        int                  `json:"limit,omitempty"`
	Total        int                  `json:"total,omitempty"`
	ModTime      string               `json:"modTime,omitempty"`
	IsDir        bool                 `json:"isDir,omitempty"`
	Recursive    bool                 `json:"recursive,omitempty"`
	Password     string               `json:"password,omitempty"`
	Success      bool                 `json:"success,omitempty"`
	Message      string               `json:"message,omitempty"`
	Error        string               `json:"error,omitempty"`
	Entry        *protocol.FileEntry  `json:"entry,omitempty"`
	Entries      []protocol.FileEntry `json:"entries,omitempty"`
	Parent       string               `json:"parent,omitempty"`
	Home         string               `json:"home,omitempty"`
	Truncated    bool                 `json:"truncated,omitempty"`
}

type fileSocket struct {
	prefix      string // private wire namespace, never exposed to the browser
	conn        *gws.Conn
	srv         *Server
	out         *frameWriter
	authMu      sync.RWMutex
	authorized  map[string]string
	authFails   map[string]int
	adminBypass bool
}

type fileSocketFrame struct {
	opcode gws.Opcode
	data   []byte
}

// frameWriter serializes frames onto one browser WebSocket from a single
// goroutine with a FIFO bounded by both frame count and bytes. Producers never
// wait for the peer, and an overrun or write failure closes the connection
// instead of silently dropping a control frame or truncating a transfer.
type frameWriter struct {
	queue  chan fileSocketFrame
	limit  int
	send   func(gws.Opcode, []byte) error
	fail   func(string)
	done   chan struct{}
	mu     sync.Mutex
	cond   *sync.Cond
	bytes  int
	closed bool
	once   sync.Once
}

func newFrameWriter(limit int, send func(gws.Opcode, []byte) error, fail func(string)) *frameWriter {
	w := &frameWriter{
		queue: make(chan fileSocketFrame, fileSocketSendQueue),
		limit: limit,
		send:  send,
		fail:  fail,
		done:  make(chan struct{}),
	}
	w.cond = sync.NewCond(&w.mu)
	go w.loop()
	return w
}

// pushWait applies backpressure for bulk binary frames. Control frames keep
// using push() so a stalled browser cannot block unrelated control work.
func (w *frameWriter) pushWait(opcode gws.Opcode, data []byte) {
	w.mu.Lock()
	for !w.closed && w.bytes+len(data) > w.limit {
		w.cond.Wait()
	}
	if w.closed {
		w.mu.Unlock()
		return
	}
	w.bytes += len(data)
	w.mu.Unlock()
	select {
	case w.queue <- fileSocketFrame{opcode: opcode, data: data}:
	case <-w.done:
		w.release(len(data))
	}
}

func (w *frameWriter) push(opcode gws.Opcode, data []byte) {
	w.mu.Lock()
	if w.closed {
		w.mu.Unlock()
		return
	}
	if w.bytes+len(data) > w.limit {
		queued := w.bytes
		w.mu.Unlock()
		w.abort(fmt.Sprintf("send queue limit exceeded: queued=%d frame=%d limit=%d", queued, len(data), w.limit))
		return
	}
	w.bytes += len(data)
	w.mu.Unlock()
	select {
	case w.queue <- fileSocketFrame{opcode: opcode, data: data}:
	default:
		w.release(len(data))
		w.abort(fmt.Sprintf("send queue full: frames=%d", cap(w.queue)))
	}
}

func (w *frameWriter) loop() {
	for {
		select {
		case frame := <-w.queue:
			err := w.send(frame.opcode, frame.data)
			w.release(len(frame.data))
			if err != nil {
				w.abort(fmt.Sprintf("write failed: %v", err))
				return
			}
		case <-w.done:
			return
		}
	}
}

func (w *frameWriter) release(n int) {
	w.mu.Lock()
	w.bytes -= n
	if w.cond != nil {
		w.cond.Broadcast()
	}
	w.mu.Unlock()
}

// abort stops the writer and reports the failure once; the callback closes the
// connection so the existing OnClose cleanup reclaims every route it owned.
func (w *frameWriter) abort(reason string) {
	w.once.Do(func() {
		w.mu.Lock()
		w.closed = true
		if w.cond != nil {
			w.cond.Broadcast()
		}
		w.mu.Unlock()
		close(w.done)
		log.Printf("files ws writer stopped: %s", reason)
		w.fail(reason)
	})
}

// stop ends the writer without reporting a failure (normal socket close).
func (w *frameWriter) stop() {
	w.once.Do(func() {
		w.mu.Lock()
		w.closed = true
		if w.cond != nil {
			w.cond.Broadcast()
		}
		w.mu.Unlock()
		close(w.done)
	})
}

type fileTaskRoute struct {
	socket           *fileSocket
	deviceID         string
	client           *ClientConn // originating connection, never a replacement device
	rtc              bool
	candidates       uint32
	deviceCandidates uint32
	timer            *time.Timer
}

type filesWSHandler struct {
	gws.BuiltinEventHandler
	srv         *Server
	adminBypass bool // valid admin token: skip device password
}

func (s *fileSocket) scopeID(id string) string {
	if id == "" {
		return ""
	}
	return s.prefix + id
}

func (s *fileSocket) writeText(msg fileMsg) {
	msg.TaskID = strings.TrimPrefix(msg.TaskID, s.prefix)
	msg.RequestID = strings.TrimPrefix(msg.RequestID, s.prefix)
	data, _ := json.Marshal(msg)
	if s.out == nil {
		log.Printf("files ws not ready: dropping %s response", msg.Op)
		return
	}
	s.out.push(gws.OpcodeText, data)
}

func (s *fileSocket) writeBinary(raw []byte) {
	typ, id, offset, payload, err := protocol.DecodeBinFrameOffset(raw)
	if err != nil {
		return
	}
	data := protocol.EncodeBinFrameOffset(typ, strings.TrimPrefix(id, s.prefix), offset, payload)
	if s.out == nil {
		log.Printf("files ws not ready: dropping binary frame")
		return
	}
	s.out.pushWait(gws.OpcodeBinary, data)
}

func (h *filesWSHandler) OnOpen(socket *gws.Conn) {
	fs := &fileSocket{
		conn:        socket,
		prefix:      generateID() + ":",
		srv:         h.srv,
		authorized:  make(map[string]string),
		authFails:   make(map[string]int),
		adminBypass: h.adminBypass,
	}
	fs.out = newFrameWriter(fileSocketSendBytes, func(opcode gws.Opcode, data []byte) error {
		_ = socket.SetWriteDeadline(time.Now().Add(fileSocketWriteWait))
		err := socket.WriteMessage(opcode, data)
		_ = socket.SetWriteDeadline(time.Time{})
		return err
	}, func(reason string) {
		log.Printf("files ws closed: prefix=%s reason=%s", fs.prefix, reason)
		if conn := socket.NetConn(); conn != nil {
			_ = conn.Close()
		}
	})
	socket.Session().Store("fileSocket", fs)
}

func (h *filesWSHandler) OnClose(socket *gws.Conn, err error) {
	fsRaw, _ := socket.Session().Load("fileSocket")
	if fsRaw == nil {
		return
	}
	fs := fsRaw.(*fileSocket)
	h.srv.closeFileSocket(fs)
}

func (s *Server) closeFileSocket(fs *fileSocket) {
	// Detach this browser atomically. Device writes may block, so perform them
	// after releasing the global routing lock used by every file workspace.
	tasks := make(map[string]*ClientConn)
	s.fileMu.Lock()
	for id, owner := range s.fileRequests {
		if owner.socket == fs {
			if owner.timer != nil {
				owner.timer.Stop()
			}
			delete(s.fileRequests, id)
		}
	}
	for id, route := range s.fileTasks {
		if route.socket == fs {
			tasks[id] = route.client
			if route.timer != nil {
				route.timer.Stop()
			}
			delete(s.fileTasks, id)
		}
	}
	s.fileMu.Unlock()
	for id, client := range tasks {
		if client != nil {
			client.cancelFileTransfer(id, 0)
		}
	}
	if fs.out != nil {
		fs.out.stop()
	}
}

func (h *filesWSHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer func() {
		if r := recover(); r != nil {
			log.Printf("PANIC in files OnMessage: %v", r)
		}
	}()
	defer message.Close()

	fsRaw, _ := socket.Session().Load("fileSocket")
	if fsRaw == nil {
		return
	}
	fs := fsRaw.(*fileSocket)

	if message.Opcode == gws.OpcodeBinary {
		h.handleBinary(fs, message.Bytes())
		return
	}
	if message.Opcode != gws.OpcodeText {
		return
	}
	var msg fileMsg
	if err := json.Unmarshal(message.Bytes(), &msg); err != nil {
		return
	}
	// Namespace both task and one-shot request IDs before global routing.
	// Browser IDs remain unchanged on all text/binary responses.
	msg.TaskID = fs.scopeID(msg.TaskID)
	msg.RequestID = fs.scopeID(msg.RequestID)
	if len(msg.TaskID) > 255 || len(msg.RequestID) > 255 {
		fs.writeText(fileMsg{Op: "error", TaskID: msg.TaskID, RequestID: msg.RequestID, Message: "file operation ID too long"})
		return
	}
	switch msg.Op {
	case "auth":
		h.handleAuth(fs, msg)
	case "read":
		h.handleRead(fs, msg)
	case "list":
		h.handleList(fs, msg)
	case "upload_start":
		h.handleUploadStart(fs, msg)
	case "upload_end":
		h.forwardTaskControl(fs, msg, protocol.MsgFileUploadEnd)
	case "download_start":
		h.handleDownloadStart(fs, msg)
	case "create", "stat", "mkdir", "delete", "rename", "move", "copy":
		h.handleFileOp(fs, msg)
	case "cancel":
		h.handleCancel(fs, msg)
	case "rtc_signal":
		h.forwardFileRTCSignal(fs, msg)
	}
}

func (h *filesWSHandler) handleAuth(socket *fileSocket, msg fileMsg) {
	if msg.DeviceID == "" {
		socket.writeText(fileMsg{Op: "auth_fail", Message: "missing device"})
		return
	}
	client, ok := h.srv.GetClient(msg.DeviceID)
	if !ok {
		socket.writeText(fileMsg{Op: "auth_fail", DeviceID: msg.DeviceID, Message: "device not connected"})
		return
	}
	if h.adminBypass || client.Password == "" || constantTimeEqual(client.Password, msg.Password) {
		socket.authMu.Lock()
		socket.authorized[msg.DeviceID] = passwordFingerprint(client.Password)
		delete(socket.authFails, msg.DeviceID)
		socket.authMu.Unlock()
		socket.writeText(fileMsg{Op: "auth_ok", DeviceID: msg.DeviceID})
		return
	}
	socket.authMu.Lock()
	socket.authFails[msg.DeviceID]++
	failures := socket.authFails[msg.DeviceID]
	socket.authMu.Unlock()
	if failures > 3 {
		time.Sleep(time.Duration(failures-3) * 300 * time.Millisecond)
	}
	socket.writeText(fileMsg{Op: "auth_fail", DeviceID: msg.DeviceID, Message: "wrong password"})
}

func (h *filesWSHandler) isAuthorized(socket *fileSocket, client *ClientConn) bool {
	if h.adminBypass || client.Password == "" {
		return true
	}
	socket.authMu.RLock()
	fp := socket.authorized[client.ID]
	socket.authMu.RUnlock()
	return fp != "" && fp == passwordFingerprint(client.Password)
}

func (h *filesWSHandler) clientFor(socket *fileSocket, msg fileMsg) (*ClientConn, bool) {
	client, ok := h.srv.GetClient(msg.DeviceID)
	if !ok {
		socket.writeText(fileMsg{Op: "error", DeviceID: msg.DeviceID, RequestID: msg.RequestID, TaskID: msg.TaskID, Message: "device not connected"})
		return nil, false
	}
	if !h.isAuthorized(socket, client) {
		socket.writeText(fileMsg{Op: "auth_required", DeviceID: msg.DeviceID, RequestID: msg.RequestID, TaskID: msg.TaskID, Message: "device password required"})
		return nil, false
	}
	return client, true
}

func (h *filesWSHandler) handleList(socket *fileSocket, msg fileMsg) {
	if msg.RequestID == "" {
		msg.RequestID = socket.scopeID(generateID())
	}
	client, ok := h.clientFor(socket, msg)
	if !ok {
		return
	}
	if err := h.srv.registerFileRequest(msg.RequestID, socket, msg.DeviceID); err != nil {
		socket.writeText(fileMsg{Op: "error", Code: "busy", RequestID: msg.RequestID, DeviceID: msg.DeviceID, Message: err.Error()})
		return
	}
	if msg.Limit <= 0 {
		msg.Limit = 200
	}
	if err := client.Send(&protocol.Message{Type: protocol.MsgFileListRequest, RequestID: msg.RequestID, Path: msg.Path, Offset: msg.Offset, Size: int64(msg.Limit)}); err != nil {
		h.srv.removeFileRequest(msg.RequestID)
		socket.writeText(fileMsg{Op: "error", DeviceID: msg.DeviceID, RequestID: msg.RequestID, Message: "failed to reach device"})
	}
}

func (h *filesWSHandler) handleUploadStart(socket *fileSocket, msg fileMsg) {
	if msg.TaskID == "" {
		msg.TaskID = socket.scopeID(generateID())
	}
	client, ok := h.clientFor(socket, msg)
	if !ok {
		return
	}
	h.prepareFileRTC(client, &msg)
	if !h.srv.registerBoundFileTask(msg.TaskID, socket, client, msg.RTCType == "offer") {
		h.srv.recordTransferFailure("transport")
		socket.writeText(fileMsg{Op: "error", TaskID: msg.TaskID, Message: "task already active"})
		return
	}
	err := client.Send(&protocol.Message{
		Type:       protocol.MsgFileUploadStart,
		TaskID:     msg.TaskID,
		Path:       msg.Path,
		ParentPath: msg.ParentPath,
		Name:       msg.Name,
		Size:       msg.Size,
		SHA256:     msg.SHA256,
		Restart:    msg.Restart,
		ModTime:    msg.ModTime,
		RTCType:    msg.RTCType,
		RTCData:    msg.RTCData,
		IceServers: h.srv.rtcOfferICEServers(msg.RTCType),
	})
	if err != nil {
		h.srv.recordTransferFailure("transport")
		h.srv.removeFileTask(msg.TaskID)
		socket.writeText(fileMsg{Op: "error", DeviceID: msg.DeviceID, TaskID: msg.TaskID, Message: "failed to reach device"})
	}
}

func (h *filesWSHandler) handleDownloadStart(socket *fileSocket, msg fileMsg) {
	if msg.TaskID == "" {
		msg.TaskID = socket.scopeID(generateID())
	}
	client, ok := h.clientFor(socket, msg)
	if !ok {
		return
	}
	h.prepareFileRTC(client, &msg)
	if !h.srv.registerBoundFileTask(msg.TaskID, socket, client, msg.RTCType == "offer") {
		h.srv.recordTransferFailure("transport")
		socket.writeText(fileMsg{Op: "error", TaskID: msg.TaskID, Message: "task already active"})
		return
	}
	if err := client.Send(&protocol.Message{Type: protocol.MsgFileDownloadStart, TaskID: msg.TaskID, Path: msg.Path, SHA256: msg.SHA256, Offset: msg.Offset, Length: msg.Length, RTCType: msg.RTCType, RTCData: msg.RTCData, IceServers: h.srv.rtcOfferICEServers(msg.RTCType)}); err != nil {
		h.srv.removeFileTask(msg.TaskID)
		h.srv.recordTransferFailure("transport")
		socket.writeText(fileMsg{Op: "error", DeviceID: msg.DeviceID, TaskID: msg.TaskID, Message: "failed to reach device"})
	}
}

func (h *filesWSHandler) handleFileOp(socket *fileSocket, msg fileMsg) {
	if msg.RequestID == "" {
		msg.RequestID = socket.scopeID(generateID())
	}
	client, ok := h.clientFor(socket, msg)
	if !ok {
		return
	}
	if !slices.Contains(client.FileOperations, msg.Op) {
		socket.writeText(fileMsg{Op: "error", Code: "unsupported", RequestID: msg.RequestID, DeviceID: msg.DeviceID, Message: "update this device's client to enable this file operation"})
		return
	}
	if err := h.srv.registerFileRequest(msg.RequestID, socket, msg.DeviceID); err != nil {
		socket.writeText(fileMsg{Op: "error", Code: "busy", RequestID: msg.RequestID, DeviceID: msg.DeviceID, Message: err.Error()})
		return
	}
	typ := protocol.MessageType("file_" + msg.Op)
	if err := client.Send(&protocol.Message{Type: typ, RequestID: msg.RequestID, Path: msg.Path, ParentPath: msg.ParentPath, Name: msg.Name, Success: msg.Recursive, Data: msg.From, FilePath: msg.To}); err != nil {
		h.srv.removeFileRequest(msg.RequestID)
		socket.writeText(fileMsg{Op: "error", DeviceID: msg.DeviceID, RequestID: msg.RequestID, Message: "failed to reach device"})
	}
}

func (h *filesWSHandler) forwardTaskControl(socket *fileSocket, msg fileMsg, typ protocol.MessageType) {
	route := h.srv.getFileTask(msg.TaskID)
	if route == nil || route.socket != socket {
		socket.writeText(fileMsg{Op: "error", TaskID: msg.TaskID, Message: "task not found"})
		return
	}
	client := route.client
	if !h.srv.fileRouteAuthorized(route) {
		socket.writeText(fileMsg{Op: "error", TaskID: msg.TaskID, Message: "device not connected"})
		return
	}
	if err := client.Send(&protocol.Message{Type: typ, TaskID: msg.TaskID, Path: msg.Path, Size: msg.Size, Offset: msg.Offset}); err != nil {
		h.srv.recordTransferFailure("transport")
		h.srv.removeFileTask(msg.TaskID)
		socket.writeText(fileMsg{Op: "transfer_error", TaskID: msg.TaskID, Message: "failed to reach device"})
	}
}

func (h *filesWSHandler) handleCancel(socket *fileSocket, msg fileMsg) {
	route := h.srv.getFileTask(msg.TaskID)
	if route == nil || route.socket != socket {
		return
	}
	if client := route.client; client != nil {
		client.cancelFileTransfer(msg.TaskID, msg.Offset)
	}
	h.srv.removeFileTask(msg.TaskID)
	socket.writeText(fileMsg{Op: "canceled", TaskID: msg.TaskID})
}

func (h *filesWSHandler) handleBinary(socket *fileSocket, raw []byte) {
	typ, taskID, offset, payload, err := protocol.DecodeBinFrameOffset(raw)
	if err != nil {
		socket.writeText(fileMsg{Op: "error", Message: "invalid binary frame"})
		return
	}
	taskID = socket.scopeID(taskID)
	if len(taskID) > 255 {
		socket.writeText(fileMsg{Op: "error", TaskID: taskID, Message: "file operation ID too long"})
		return
	}
	route := h.srv.getFileTask(taskID)
	if route == nil || route.socket != socket {
		socket.writeText(fileMsg{Op: "error", TaskID: taskID, Message: "task not found"})
		return
	}
	client := route.client
	if !h.srv.fileRouteAuthorized(route) {
		socket.writeText(fileMsg{Op: "error", TaskID: taskID, Message: "device not connected"})
		return
	}
	switch typ {
	case protocol.BinFileUploadChunk:
		if !route.rtc {
			if err := client.SendBinaryOffset(protocol.BinFileUploadChunk, taskID, offset, payload); err != nil {
				h.srv.recordTransferFailure("transport")
				h.srv.removeFileTask(taskID)
				socket.writeText(fileMsg{Op: "transfer_error", TaskID: taskID, Message: "failed to reach device"})
			}
		}
	case protocol.BinFileTransferCancel:
		client.SendBinaryOffset(protocol.BinFileTransferCancel, taskID, offset, nil)
		h.srv.removeFileTask(taskID)
	}
}

func (s *Server) registerBoundFileTask(taskID string, socket *fileSocket, client *ClientConn, rtc bool) bool {
	if client == nil {
		return false
	}
	s.fileMu.Lock()
	defer s.fileMu.Unlock()
	if s.fileTasks[taskID] != nil {
		return false
	}
	s.fileTasks[taskID] = &fileTaskRoute{socket: socket, deviceID: client.ID, client: client, rtc: rtc}
	return true
}

func (s *Server) getFileTask(taskID string) *fileTaskRoute {
	s.fileMu.RLock()
	defer s.fileMu.RUnlock()
	return s.fileTasks[taskID]
}

func (s *Server) removeFileTask(taskID string) {
	s.fileMu.Lock()
	if route := s.fileTasks[taskID]; route != nil && route.timer != nil {
		route.timer.Stop()
	}
	delete(s.fileTasks, taskID)
	s.fileMu.Unlock()
}

func (s *Server) handleFileManagerMessage(msg *protocol.Message, devices ...string) {
	device := ""
	if len(devices) > 0 {
		device = devices[0]
	}
	if s.routeAgentFileMsg(msg) {
		if msg.Type == protocol.MsgFileTransferError {
			s.recordTransferFailure("device")
		}
		return
	}
	switch msg.Type {
	case protocol.MsgFileListResult:
		route := s.takeFileRequest(msg.RequestID, device)
		if route != nil {
			route.socket.writeText(fileMsg{
				Op:        "list_result",
				RequestID: msg.RequestID,
				Path:      msg.Path,
				Parent:    msg.ParentPath,
				Home:      msg.HomePath,
				Offset:    msg.Offset,
				Limit:     int(msg.Size),
				Total:     int(msg.FileMode),
				Entries:   msg.FileEntries,
				Truncated: msg.Truncated,
				Error:     msg.Error,
				Message:   msg.Error,
			})
		}
	case protocol.MsgFileUploadReady:
		if route := s.getFileTask(msg.TaskID); route != nil {
			route.socket.writeText(fileMsg{Op: "upload_ready", TaskID: msg.TaskID, Path: msg.Path, Offset: msg.Offset, Size: msg.Size, SHA256: msg.SHA256, PrefixSHA256: msg.PrefixSHA256})
		}
	case "file_create_result":
		s.forwardFileOpResult(msg, "create_result", device)
	case "file_stat_result":
		s.forwardFileOpResult(msg, "stat_result", device)
	case "file_mkdir_result":
		s.forwardFileOpResult(msg, "mkdir_result", device)
	case "file_delete_result":
		s.forwardFileOpResult(msg, "delete_result", device)
	case "file_rename_result":
		s.forwardFileOpResult(msg, "rename_result", device)
	case "file_copy_result":
		s.forwardFileOpResult(msg, "copy_result", device)
	case protocol.MsgFileDownloadStart:
		if route := s.getFileTask(msg.TaskID); route != nil {
			route.socket.writeText(fileMsg{Op: "download_start", TaskID: msg.TaskID, Path: msg.Path, Name: msg.Name, Size: msg.Size, SHA256: msg.SHA256, Offset: msg.Offset, Length: msg.Length, ModTime: msg.ModTime})
		}
	case protocol.MsgFileTransferEnd:
		if route := s.getFileTask(msg.TaskID); route != nil {
			route.socket.writeText(fileMsg{Op: "transfer_end", TaskID: msg.TaskID, Path: msg.Path, Size: msg.Size, SHA256: msg.SHA256, Offset: msg.Offset, Success: msg.Success})
			if route.rtc {
				s.expireFileRTC(msg.TaskID, route)
			} else {
				s.removeFileTask(msg.TaskID)
			}
		}
	case protocol.MsgFileTransferError:
		if route := s.getFileTask(msg.TaskID); route != nil {
			s.recordTransferFailure("device")
			route.socket.writeText(fileMsg{Op: "transfer_error", TaskID: msg.TaskID, Path: msg.Path, Error: msg.Error, Message: msg.Error})
			s.removeFileTask(msg.TaskID)
		}
	}
}

func (s *Server) forwardFileOpResult(msg *protocol.Message, op, device string) {
	route := s.takeFileRequest(msg.RequestID, device)
	if route == nil {
		return
	}
	var entry *protocol.FileEntry
	if len(msg.FileEntries) > 0 {
		entry = &msg.FileEntries[0]
	}
	route.socket.writeText(fileMsg{DeviceID: route.device, Op: op, RequestID: msg.RequestID, Path: msg.Path, Success: msg.Success, Error: msg.Error, Message: msg.Error, Entry: entry})
}

func (s *Server) handleFileManagerBinary(raw []byte) bool {
	if s.routeAgentFileBinary(raw) {
		return true
	}
	typ, taskID, _, _, err := protocol.DecodeBinFrameOffset(raw)
	if err != nil {
		return false
	}
	switch typ {
	case protocol.BinFileUploadAck, protocol.BinFileDownloadChunk, protocol.BinFileTransferEnd, protocol.BinFileTransferCancel:
		route := s.getFileTask(taskID)
		if route == nil {
			return true
		}
		route.socket.writeBinary(raw)
		// Binary END closes a range, not the operation: retain its route for
		// the authoritative verified text completion (or explicit failure).
		if typ == protocol.BinFileTransferCancel {
			s.removeFileTask(taskID)
		}
		return true
	default:
		return false
	}
}

// HandleFilesWS handles browser file manager WebSocket connections.
func (s *Server) HandleFilesWS(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if !requireOrigin(w, r) {
		return
	}
	upgrader := gws.NewUpgrader(&filesWSHandler{srv: s, adminBypass: s.deviceAuthBypassed(r)}, &gws.ServerOption{
		ReadMaxPayloadSize: 16 * 1024 * 1024,
		ParallelGolimit:    1,
		PermessageDeflate:  gws.PermessageDeflate{Enabled: false},
	})
	socket, err := upgrader.Upgrade(w, r)
	if err != nil {
		log.Printf("files ws upgrade error: %v", err)
		return
	}
	socket.ReadLoop()
}

// handleRead uses the same bounded text/image probes as Agent previews, but
// authorizes against the Files socket and replies only to its requester.
func (h *filesWSHandler) handleRead(socket *fileSocket, msg fileMsg) {
	client, ok := h.clientFor(socket, msg)
	if !ok {
		return
	}
	h.srv.goAgent(func() {
		reply := fileMsg{Op: "file_content", DeviceID: client.ID, RequestID: msg.RequestID, Path: msg.Path}
		var err error
		if mime := streamPreviewMIME(msg.Path); mime != "" {
			reply.Content, err = h.srv.grantFilePreview(client, msg.Path)
			reply.Encoding, reply.Mime = "url", mime
		} else if mime := imageMIME(msg.Path); mime != "" {
			reply.Content, err = h.srv.probeReadImage(client.ID, ".", msg.Path)
			reply.Encoding, reply.Mime = "base64", mime
		} else {
			reply.Content, reply.Truncated, err = h.srv.probeReadFile(client.ID, ".", msg.Path)
		}
		if err != nil {
			reply.Message = err.Error()
		} else if isHTMLPreviewPath(msg.Path) && !reply.Truncated {
			reply.PreviewURL, _ = h.srv.grantFilePreview(client, msg.Path)
		}
		socket.writeText(reply)
	})
}

func (c *ClientConn) cancelFileTransfer(id string, offset int64) {
	msg := &protocol.Message{Type: protocol.MsgFileTransferCancel, TaskID: id}
	if link := c.nativeIO.Load(); link != nil {
		data, err := protocol.Encode(msg)
		if err == nil {
			if handled, _ := link.send(msg, data); handled {
				return
			}
		}
	}
	c.Send(msg)
	c.SendBinaryOffset(protocol.BinFileTransferCancel, id, offset, nil)
}
