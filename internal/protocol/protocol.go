package protocol

import (
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"io"
)

// MessageType defines the type of WebSocket message (for text/JSON frames)
type MessageType string

const (
	MsgFileCreate       MessageType = "file_create"
	MsgFileCreateResult MessageType = "file_create_result"
	// Control (text frames)
	MsgRegister   MessageType = "register"    // C->S: register with ID + password
	MsgNewSession MessageType = "new_session" // S->C: create a proxied SSH session

	MsgStdinClose MessageType = "stdin_close" // S->C: remote closed stdin (EOF)
	MsgClose      MessageType = "close"       // bidir: session done, clean up
	MsgResize     MessageType = "resize"      // S->C: terminal resize
	MsgExitCode   MessageType = "exit_code"   // C->S: command exit code

	// TCP port forwarding (text frames for control, binary for data)
	MsgTCPConnect  MessageType = "tcp_connect"   // S->C: dial a TCP target (for -L)
	MsgTCPOpen     MessageType = "tcp_open"      // C->S: TCP connection established
	MsgTCPFail     MessageType = "tcp_fail"      // C->S: TCP connection failed
	MsgTCPClose    MessageType = "tcp_close"     // bidir: close a TCP connection
	MsgTCPListen   MessageType = "tcp_listen"    // S->C: start TCP listener (for -R via device)
	MsgTCPListenOK MessageType = "tcp_listen_ok" // C->S: listener started
	MsgTCPAccept   MessageType = "tcp_accept"    // C->S: new connection on listener

	// Session management (S<->Browser)
	MsgSessionList   MessageType = "session_list"   // S->Browser: list active sessions
	MsgSessionAttach MessageType = "session_attach" // Browser->S: attach to a session

	// File distribution (text frames for control, binary for data)
	MsgFileResult MessageType = "file_result" // C->S: file write result {success, error}

	// File manager (text frames for control/metadata, binary for data)
	MsgFileDelete         MessageType = "file_delete"
	MsgFileRename         MessageType = "file_rename"
	MsgFileDeleteResult   MessageType = "file_delete_result"
	MsgFileRenameResult   MessageType = "file_rename_result"
	MsgFileMkdir          MessageType = "file_mkdir"
	MsgFileMkdirResult    MessageType = "file_mkdir_result"
	MsgFileListRequest    MessageType = "file_list"            // S->C: list a directory
	MsgFileListResult     MessageType = "file_list_result"     // C->S: directory listing
	MsgFileUploadStart    MessageType = "file_upload_start"    // S->C: prepare resumable upload
	MsgFileUploadReady    MessageType = "file_upload_ready"    // C->S: upload resume offset
	MsgFileUploadEnd      MessageType = "file_upload_end"      // S->C: finish upload
	MsgFileDownloadStart  MessageType = "file_download_start"  // S->C: start/resume download
	MsgFileTransferEnd    MessageType = "file_transfer_end"    // bidir: transfer finished
	MsgFileTransferError  MessageType = "file_transfer_error"  // bidir: transfer failed
	MsgFileTransferCancel MessageType = "file_transfer_cancel" // bidir: cancel transfer
	MsgFileRTCSignal      MessageType = "file_rtc_signal"      // bidir: scoped file transfer SDP/ICE
	MsgTerminalRTCSignal  MessageType = "terminal_rtc_signal"  // bidir: Web Terminal SDP/ICE

	// Remote desktop (text frames for control, binary for frames)
	MsgDesktopSnapshot  MessageType = "desktop_snapshot"   // S->C: capture one image in an on-demand session
	MsgDesktopStart     MessageType = "desktop_start"      // S->C: start desktop capture
	MsgDesktopReady     MessageType = "desktop_ready"      // C->S: desktop capture status/metadata
	MsgDesktopInput     MessageType = "desktop_input"      // S->C: inject desktop mouse/keyboard input
	MsgDesktopClose     MessageType = "desktop_close"      // bidir: close desktop session
	MsgDesktopClipboard MessageType = "desktop_clipboard"  // bidir: request, set, or report session clipboard text
	MsgDesktopCua       MessageType = "desktop_cua"        // S->C: execute a native Cua Driver request
	MsgDesktopCuaResult MessageType = "desktop_cua_result" // C->S: native Cua Driver result
	MsgDesktopRTCSignal MessageType = "desktop_rtc_signal" // bidir: SDP/ICE for browser-device desktop peer

	// GPU desktop tunnel over shared TCP/KCP transport.
	MsgGPUDesktopTunnel MessageType = "gpu_desktop_tunnel"

	// Host telemetry & monitoring (Beszel-style details, metrics, on-demand inspect)
	MsgHostProfile       MessageType = "host_profile"        // C->S: static host hardware/OS profile
	MsgHostMetrics       MessageType = "host_metrics"        // C->S: periodic/live telemetry sample
	MsgMetricsSubscribe  MessageType = "metrics_subscribe"   // S->C: adjust live sampling interval & detail mode
	MsgHostInspect       MessageType = "host_inspect"        // S->C: on-demand profile refresh or top processes
	MsgHostInspectResult MessageType = "host_inspect_result" // C->S: on-demand inspect result

	// Remote client software update
	MsgClientUpdate       MessageType = "client_update"        // S->C: trigger immediate verified self-update
	MsgClientUpdateResult MessageType = "client_update_result" // C->S: self-update outcome before restart

	// Legacy text-frame data types (kept for reference, use binary frames instead)
	MsgData       MessageType = "data"
	MsgStderrData MessageType = "stderr"
	MsgTCPData    MessageType = "tcp_data"
	MsgFilePut    MessageType = "file_put"
)

// Binary frame types for high-performance data transfer (OpcodeBinary frames)
// Layout: [1 byte type] [1 byte idLen] [idLen bytes: session/forward ID] [payload]
const (
	BinData      byte = 0x01 // Session data (stdin/stdout)
	BinStderr    byte = 0x02 // Session stderr
	BinTCPData   byte = 0x03 // TCP forwarding data
	BinFilePut   byte = 0x04 // File write to device (single-frame payload)
	BinFileStart byte = 0x05 // File write stream start (extended header)
	BinFileChunk byte = 0x06 // File write stream chunk
	BinFileEnd   byte = 0x07 // File write stream end
	BinFileAck   byte = 0x08 // File write stream chunk acknowledged

	// File manager binary frames. Layout:
	// [1 byte type] [1 byte idLen] [idLen bytes task ID] [8 bytes offset BE] [payload]
	BinFileUploadChunk    byte = 0x20
	BinFileUploadAck      byte = 0x21
	BinFileDownloadChunk  byte = 0x22
	BinFileTransferEnd    byte = 0x23
	BinFileTransferCancel byte = 0x24

	BinDesktopFrame byte = 0x30 // Remote desktop encoded frame bytes
)

// File binary extended layout after common header:
// [2 bytes pathLen BE] [pathLen bytes: path] [4 bytes mode BE] [optional file data]

// IceServer is the standard WebRTC ICE server configuration sent to authorized peers.
type IceServer struct {
	URLs       []string `json:"urls"`
	Username   string   `json:"username,omitempty"`
	Credential string   `json:"credential,omitempty"`
}

// Message is the WebSocket protocol message (for text/JSON frames)
type Message struct {
	FileOperations        []string    `json:"fileOperations,omitempty"`
	FileRTC               bool        `json:"fileRTC,omitempty"`
	TerminalRTC           bool        `json:"terminalRTC,omitempty"`
	Type                  MessageType `json:"type"`
	ClientID              string      `json:"clientId,omitempty"`
	DisplayName           string      `json:"displayName,omitempty"` // presentation only; never a routing or identity key
	SessionID             string      `json:"sessionId,omitempty"`
	NativeTelemetry       bool        `json:"nativeTelemetry,omitempty"`
	NativeIO              bool        `json:"nativeIO,omitempty"`
	NativeQUICFingerprint string      `json:"nativeQuicFingerprint,omitempty"`
	ClientVersion         string      `json:"clientVersion,omitempty"`
	ClientOS              string      `json:"clientOS,omitempty"` // GOOS, sent at registration

	// InstanceID identifies this process for diagnostics. DeviceIdentity and
	// ReconnectProof authenticate the persistent device across process restarts.
	InstanceID        string `json:"instanceId,omitempty"`
	DeviceIdentity    string `json:"deviceIdentity,omitempty"`
	ReconnectProof    string `json:"reconnectProof,omitempty"`
	ConfinedDownloads bool   `json:"confinedDownloads,omitempty"` // device enforces DownloadRoot
	CanSelfUpdate     bool   `json:"canSelfUpdate,omitempty"`     // device supports MsgClientUpdate remote update
	CanSwitchFlavor   bool   `json:"canSwitchFlavor,omitempty"`   // device supports switching client flavor (go/rust/nx) via MsgClientUpdate

	// Session creation
	Subsystem string           `json:"subsystem,omitempty"` // "", "sftp"
	Command   string           `json:"command,omitempty"`
	Cwd       string           `json:"cwd,omitempty"` // working directory for exec sessions (optional; ignored by old clients)
	Pty       bool             `json:"pty,omitempty"`
	Env       []string         `json:"env,omitempty"`
	Term      string           `json:"term,omitempty"`
	Rows      int              `json:"rows,omitempty"`
	Cols      int              `json:"cols,omitempty"`
	Modes     map[uint8]uint32 `json:"modes,omitempty"` // SSH terminal modes

	// Auth
	Password string `json:"password,omitempty"`

	// Server info (S->C in MsgRegister response)
	SSHPort  string `json:"sshPort,omitempty"`  // e.g. "8422"
	HTTPHost string `json:"httpHost,omitempty"` // e.g. "1.2.3.4:8080"
	// TunnelBase is the preferred ws(s):// base for tcp-tunnel dial-backs
	// (e.g. "wss://r.example.com"); use when the server's HTTP endpoint is
	// behind a reverse proxy and HTTPHost is not publicly reachable.
	TunnelBase string `json:"tunnelBase,omitempty"`

	// Exit
	ExitCode int `json:"exitCode,omitempty"`

	// TCP forwarding
	ForwardID  string `json:"forwardId,omitempty"`
	ListenID   string `json:"listenId,omitempty"`
	Host       string `json:"host,omitempty"`
	Port       int    `json:"port,omitempty"`
	SourceAddr string `json:"sourceAddr,omitempty"`
	Error      string `json:"error,omitempty"`
	// Tunnel carries a one-shot dial-back path (S->C in tcp_connect). Clients
	// that support it open a dedicated raw WebSocket for the stream instead of
	// framed control-channel forwarding; older clients ignore it.
	Tunnel string `json:"tunnel,omitempty"`

	// File distribution
	FilePath string `json:"filePath,omitempty"`
	FileMode int32  `json:"fileMode,omitempty"`
	Success  bool   `json:"success,omitempty"`

	// File manager
	RequestID string `json:"requestId,omitempty"`
	TaskID    string `json:"taskId,omitempty"`
	Path      string `json:"path,omitempty"`
	// DownloadRoot confines preview reads on the device. The start reply must echo it.
	DownloadRoot string      `json:"downloadRoot,omitempty"`
	ParentPath   string      `json:"parentPath,omitempty"`
	Name         string      `json:"name,omitempty"`
	Size         int64       `json:"size,omitempty"`
	SHA256       string      `json:"sha256,omitempty"`
	PrefixSHA256 string      `json:"prefixSha256,omitempty"`
	Restart      bool        `json:"restart,omitempty"`
	Offset       int64       `json:"offset,omitempty"`
	Length       int64       `json:"length,omitempty"` // download byte limit; zero preserves whole-file/resume behavior
	ModTime      string      `json:"modTime,omitempty"`
	IsDir        bool        `json:"isDir,omitempty"`
	Truncated    bool        `json:"truncated,omitempty"`
	HomePath     string      `json:"homePath,omitempty"`
	FileEntries  []FileEntry `json:"entries,omitempty"`

	// Session management
	SessionType string        `json:"sessionType,omitempty"` // "shell", "exec", "sftp"
	AttachMode  string        `json:"attachMode,omitempty"`  // "monitor" (read-only) or "takeover" (read-write)
	Sessions    []SessionInfo `json:"sessions,omitempty"`

	// Remote desktop
	DesktopCapabilities *DesktopCapabilities       `json:"desktop,omitempty"`
	NativeDesktop       *NativeDesktopCapabilities `json:"nativeDesktop,omitempty"`
	RTCType             string                     `json:"rtcType,omitempty"` // offer, answer, candidate, ready, or close
	RTCData             json.RawMessage            `json:"rtcData,omitempty"`
	// IceServers is present only on authorized RTC offers. A non-nil empty slice
	// explicitly disables STUN/TURN; absence preserves older clients' defaults.
	IceServers          *[]IceServer `json:"iceServers,omitempty"`
	Width               int          `json:"width,omitempty"`
	Height              int          `json:"height,omitempty"`
	Format              string       `json:"format,omitempty"`
	Codec               string       `json:"codec,omitempty"`
	EncoderBackend      string       `json:"encoderBackend,omitempty"`
	EncoderAcceleration string       `json:"encoderAcceleration,omitempty"` // actual encoder: hardware, software, or omitted when unknown
	Description         []byte       `json:"description,omitempty"`
	Source              string       `json:"source,omitempty"`
	Quality             int          `json:"quality,omitempty"`
	OnDemand            bool         `json:"onDemand,omitempty"`
	FPS                 int          `json:"fps,omitempty"`
	InputType           string       `json:"inputType,omitempty"`
	InputBackend        string       `json:"inputBackend,omitempty"`
	ShowCursor          bool         `json:"showCursor,omitempty"`
	X                   int          `json:"x,omitempty"`
	Y                   int          `json:"y,omitempty"`
	Button              int          `json:"button,omitempty"`
	DeltaX              int          `json:"deltaX,omitempty"`
	DeltaY              int          `json:"deltaY,omitempty"`
	Key                 string       `json:"key,omitempty"`
	Code                string       `json:"code,omitempty"`
	CtrlKey             bool         `json:"ctrlKey,omitempty"`
	AltKey              bool         `json:"altKey,omitempty"`
	ShiftKey            bool         `json:"shiftKey,omitempty"`
	MetaKey             bool         `json:"metaKey,omitempty"`
	PointerType         string       `json:"pointerType,omitempty"`
	PointerID           int          `json:"pointerId,omitempty"`
	Pressure            float64      `json:"pressure,omitempty"`
	TiltX               int          `json:"tiltX,omitempty"`
	TiltY               int          `json:"tiltY,omitempty"`
	Twist               int          `json:"twist,omitempty"`

	ClipboardAction string          `json:"clipboardAction,omitempty"`
	Text            string          `json:"text,omitempty"`
	ClipboardItems  []ClipboardItem `json:"clipboardItems,omitempty"`

	// Native Cua request/response; payloads are JSON objects, not base64.
	CuaRequest json.RawMessage `json:"cuaRequest,omitempty"`
	CuaResult  json.RawMessage `json:"cuaResult,omitempty"`

	// Host telemetry & monitoring
	HostProfile       *HostProfile       `json:"hostProfile,omitempty"`
	HostMetrics       *HostMetrics       `json:"hostMetrics,omitempty"`
	MetricsIntervalMs int                `json:"metricsIntervalMs,omitempty"`
	MetricsDetail     bool               `json:"metricsDetail,omitempty"`
	InspectAction     string             `json:"inspectAction,omitempty"`
	InspectPID        int32              `json:"inspectPid,omitempty"`
	InspectResult     *HostInspectResult `json:"inspectResult,omitempty"`

	// Remote client software update
	UpdateTarget       string              `json:"updateTarget,omitempty"`
	UpdateFlavor       string              `json:"updateFlavor,omitempty"` // "", "go", "rust", "nx"
	UpdateServerURL    string              `json:"updateServerUrl,omitempty"`
	ServerUpdateOnly   bool                `json:"serverUpdateOnly,omitempty"`
	ClientUpdateResult *ClientUpdateResult `json:"clientUpdateResult,omitempty"`

	// Legacy fields (text frames)
	Data   string `json:"data,omitempty"`
	Stderr string `json:"stderr,omitempty"`
}

// ClipboardItem is one base64-encoded clipboard representation.
type ClipboardItem struct {
	MIME string `json:"mime"`
	Data string `json:"data"`
}

// DesktopCapabilities describes remote desktop support reported by a device.
type DesktopCapabilities struct {
	AgentVersion    int                   `json:"agentVersion,omitempty"`
	Platform        string                `json:"platform"`
	DisplayServer   string                `json:"displayServer,omitempty"`
	Supported       bool                  `json:"supported"`
	RTC             bool                  `json:"rtc,omitempty"`
	ViewOnly        bool                  `json:"viewOnly"`
	Input           bool                  `json:"input"`
	Clipboard       bool                  `json:"clipboard"`
	Backends        []string              `json:"backends,omitempty"`
	InputBackends   []string              `json:"inputBackends,omitempty"`
	InputOptions    []DesktopInputBackend `json:"inputOptions,omitempty"`
	VideoCodecs     []string              `json:"videoCodecs,omitempty"`
	EncoderBackends []string              `json:"encoderBackends,omitempty"`
	NativeCua       bool                  `json:"nativeCua,omitempty"`
	Reason          string                `json:"reason,omitempty"`
	Sources         []DesktopSource       `json:"sources,omitempty"`
}

// NativeDesktopCapabilities describes a device-hosted remote desktop that uses
// its own transport protocol (for example TailRemote/TailRTC). RDev keeps the
// device session, authentication and reverse tunnel, while the viewer and
// media protocol stay native.
type NativeDesktopCapabilities struct {
	Supported     bool   `json:"supported"`
	Backend       string `json:"backend,omitempty"`
	Version       string `json:"version,omitempty"`
	Platform      string `json:"platform,omitempty"`
	DisplayServer string `json:"displayServer,omitempty"`
	Reason        string `json:"reason,omitempty"`
}

// DesktopInputBackend describes one selectable desktop input backend.
type DesktopInputBackend struct {
	ID       string   `json:"id"`
	Label    string   `json:"label"`
	Kinds    []string `json:"kinds,omitempty"`
	Requires []string `json:"requires,omitempty"`
	Reason   string   `json:"reason,omitempty"`
}

// DesktopSource describes a selectable capture source.
type DesktopSource struct {
	ID      string `json:"id"`
	Label   string `json:"label"`
	Kind    string `json:"kind,omitempty"`
	Backend string `json:"backend,omitempty"`
	X       int    `json:"x,omitempty"`
	Y       int    `json:"y,omitempty"`
	Width   int    `json:"width,omitempty"`
	Height  int    `json:"height,omitempty"`
	Primary bool   `json:"primary,omitempty"`
}

// SessionInfo describes an active session for the management API.
type SessionInfo struct {
	ID         string `json:"id"`
	ClientID   string `json:"clientId"`
	Type       string `json:"type"`    // "shell", "exec", "sftp"
	Command    string `json:"command"` // for exec
	Pty        bool   `json:"pty"`
	Term       string `json:"term"`
	Rows       int    `json:"rows"`
	Cols       int    `json:"cols"`
	CreatedAt  string `json:"createdAt"`
	HasMonitor bool   `json:"hasMonitor"` // true if someone is monitoring
	HasControl bool   `json:"hasControl"` // true if someone has takeover
}

// FileEntry describes one remote filesystem entry for the file manager.
type FileEntry struct {
	Name    string `json:"name"`
	Path    string `json:"path"`
	IsDir   bool   `json:"isDir"`
	Size    int64  `json:"size"`
	ModTime string `json:"modTime"`
}

// --- JSON encoding (for text frames) ---

func Encode(m *Message) ([]byte, error) {
	return json.Marshal(m)
}

func Decode(data []byte) (*Message, error) {
	var m Message
	err := json.Unmarshal(data, &m)
	return &m, err
}

func EncodeData(raw []byte) string {
	return base64.StdEncoding.EncodeToString(raw)
}

func DecodeData(encoded string) ([]byte, error) {
	return base64.StdEncoding.DecodeString(encoded)
}

// --- Binary encoding (for OpcodeBinary frames) ---

// EncodeBinFrame encodes a binary data frame
// Layout: [1 byte type] [1 byte idLen] [idLen bytes ID] [payload]
func EncodeBinFrame(typ byte, id string, payload []byte) []byte {
	idb := []byte(id)
	buf := make([]byte, 2+len(idb)+len(payload))
	buf[0] = typ
	buf[1] = byte(len(idb))
	copy(buf[2:], idb)
	copy(buf[2+len(idb):], payload)
	return buf
}

// DecodeBinFrame decodes a binary data frame
func DecodeBinFrame(raw []byte) (typ byte, id string, payload []byte, err error) {
	if len(raw) < 2 {
		return 0, "", nil, io.ErrUnexpectedEOF
	}
	typ = raw[0]
	idLen := int(raw[1])
	if len(raw) < 2+idLen {
		return 0, "", nil, io.ErrUnexpectedEOF
	}
	id = string(raw[2 : 2+idLen])
	payload = raw[2+idLen:]
	return
}

// EncodeBinFrameOffset encodes a binary frame carrying an int64 byte offset.
func EncodeBinFrameOffset(typ byte, id string, offset int64, payload []byte) []byte {
	idb := []byte(id)
	buf := make([]byte, 2+len(idb)+8+len(payload))
	buf[0] = typ
	buf[1] = byte(len(idb))
	copy(buf[2:], idb)
	binary.BigEndian.PutUint64(buf[2+len(idb):], uint64(offset))
	copy(buf[2+len(idb)+8:], payload)
	return buf
}

// DecodeBinFrameOffset decodes a binary frame carrying an int64 byte offset.
func DecodeBinFrameOffset(raw []byte) (typ byte, id string, offset int64, payload []byte, err error) {
	typ, id, payload, err = DecodeBinFrame(raw)
	if err != nil {
		return 0, "", 0, nil, err
	}
	if len(payload) < 8 {
		return 0, "", 0, nil, io.ErrUnexpectedEOF
	}
	offset = int64(binary.BigEndian.Uint64(payload[:8]))
	payload = payload[8:]
	return
}

// EncodeBinFilePut encodes a single-frame file put binary frame.
// Layout: [0x04] [1 idLen] [id] [2 pathLen BE] [path] [4 mode BE] [file data]
func EncodeBinFilePut(id, path string, mode int32, fileData []byte) []byte {
	buf, pos := encodeBinFileHeader(BinFilePut, id, path, mode, len(fileData))
	copy(buf[pos:], fileData)
	return buf
}

// EncodeBinFileStart encodes the first frame of a streamed file write.
func EncodeBinFileStart(id, path string, mode int32) []byte {
	buf, _ := encodeBinFileHeader(BinFileStart, id, path, mode, 0)
	return buf
}

func encodeBinFileHeader(typ byte, id, path string, mode int32, extra int) ([]byte, int) {
	idb := []byte(id)
	pathb := []byte(path)
	n := 2 + len(idb) + 2 + len(pathb) + 4 + extra
	buf := make([]byte, n)
	pos := 0
	buf[pos] = typ
	pos++
	buf[pos] = byte(len(idb))
	pos++
	copy(buf[pos:], idb)
	pos += len(idb)
	binary.BigEndian.PutUint16(buf[pos:], uint16(len(pathb)))
	pos += 2
	copy(buf[pos:], pathb)
	pos += len(pathb)
	binary.BigEndian.PutUint32(buf[pos:], uint32(mode))
	pos += 4
	return buf, pos
}

// DecodeBinFilePut decodes a file header followed by optional data.
func DecodeBinFilePut(payload []byte) (path string, mode int32, fileData []byte, err error) {
	if len(payload) < 2 {
		return "", 0, nil, io.ErrUnexpectedEOF
	}
	pathLen := int(binary.BigEndian.Uint16(payload[:2]))
	if len(payload) < 2+pathLen+4 {
		return "", 0, nil, io.ErrUnexpectedEOF
	}
	path = string(payload[2 : 2+pathLen])
	mode = int32(binary.BigEndian.Uint32(payload[2+pathLen : 2+pathLen+4]))
	fileData = payload[2+pathLen+4:]
	return
}
