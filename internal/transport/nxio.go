package transport

import (
	"sync"
	"time"

	"github.com/quic-go/quic-go"
	"rdev/internal/protocol"
)

// NXRoute binds a stream to one operation and its original wire identifier.
// Prefixes keep independent PTY, file task and metadata namespaces disjoint.
type NXRoute struct {
	Key    string
	ID     string
	Start  protocol.MessageType
	Result protocol.MessageType
}

func NXRequest(m *protocol.Message) NXRoute {
	switch m.Type {
	case protocol.MsgNewSession:
		if m.Pty && !m.TerminalRTC && m.SessionID != "" {
			return NXRoute{Key: "pty:" + m.SessionID, ID: m.SessionID, Start: m.Type}
		}
	case protocol.MsgFileUploadStart, protocol.MsgFileDownloadStart:
		if m.RTCType == "" && m.TaskID != "" {
			return NXRoute{Key: "file:" + m.TaskID, ID: m.TaskID, Start: m.Type}
		}
	case protocol.MsgFileListRequest, protocol.MsgFileCreate, protocol.MsgFileDelete,
		protocol.MsgFileMkdir, protocol.MsgFileRename, "file_rename_directory":
		if m.RequestID != "" {
			result := m.Type + "_result"
			if m.Type == "file_rename_directory" {
				result = protocol.MsgFileRenameResult
			}
			return NXRoute{Key: "meta:" + m.RequestID, ID: m.RequestID, Start: m.Type, Result: result}
		}
	}
	return NXRoute{}
}

func NXRequestKey(m *protocol.Message) string {
	switch m.Type {
	case protocol.MsgResize, protocol.MsgStdinClose, protocol.MsgClose:
		return "pty:" + m.SessionID
	case protocol.MsgFileUploadEnd, protocol.MsgFileTransferCancel:
		return "file:" + m.TaskID
	}
	return ""
}

func NXResponseKey(m *protocol.Message) string {
	switch m.Type {
	case protocol.MsgExitCode, protocol.MsgClose:
		return "pty:" + m.SessionID
	case protocol.MsgFileDownloadStart, protocol.MsgFileUploadReady, protocol.MsgFileTransferEnd, protocol.MsgFileTransferError:
		return "file:" + m.TaskID
	case protocol.MsgFileListResult, protocol.MsgFileCreateResult, protocol.MsgFileDeleteResult,
		protocol.MsgFileMkdirResult, protocol.MsgFileRenameResult:
		return "meta:" + m.RequestID
	}
	return ""
}

func NXBinaryKey(typ byte, id string) string {
	switch typ {
	case protocol.BinData, protocol.BinStderr:
		return "pty:" + id
	case protocol.BinFileUploadChunk, protocol.BinFileUploadAck, protocol.BinFileDownloadChunk,
		protocol.BinFileTransferEnd, protocol.BinFileTransferCancel:
		return "file:" + id
	}
	return ""
}

func (r NXRoute) Request(m *protocol.Message) bool {
	if NXRequestKey(m) != r.Key {
		return false
	}
	switch r.Start {
	case protocol.MsgNewSession:
		return true
	case protocol.MsgFileUploadStart:
		return true
	case protocol.MsgFileDownloadStart:
		return m.Type == protocol.MsgFileTransferCancel
	}
	return false
}

func (r NXRoute) Response(m *protocol.Message) (valid, final bool) {
	if NXResponseKey(m) != r.Key {
		return false, false
	}
	switch r.Start {
	case protocol.MsgNewSession:
		return m.Type == protocol.MsgExitCode || m.Type == protocol.MsgClose, m.Type == protocol.MsgClose
	case protocol.MsgFileUploadStart, protocol.MsgFileDownloadStart:
		if m.Type == protocol.MsgFileTransferEnd || m.Type == protocol.MsgFileTransferError {
			return true, true
		}
		return (r.Start == protocol.MsgFileUploadStart && m.Type == protocol.MsgFileUploadReady) ||
			(r.Start == protocol.MsgFileDownloadStart && m.Type == protocol.MsgFileDownloadStart), false
	default:
		return m.Type == r.Result, true
	}
}

func (r NXRoute) Binary(raw []byte, fromDevice bool) bool {
	typ, id, _, err := protocol.DecodeBinFrame(raw)
	if err != nil || NXBinaryKey(typ, id) != r.Key {
		return false
	}
	if r.Start == protocol.MsgNewSession {
		return typ == protocol.BinData || (fromDevice && typ == protocol.BinStderr)
	}
	if _, _, _, _, err := protocol.DecodeBinFrameOffset(raw); err != nil {
		return false
	}
	if !fromDevice && typ == protocol.BinFileTransferCancel {
		return r.Start == protocol.MsgFileUploadStart || r.Start == protocol.MsgFileDownloadStart
	}
	switch r.Start {
	case protocol.MsgFileUploadStart:
		return (fromDevice && typ == protocol.BinFileUploadAck) || (!fromDevice && typ == protocol.BinFileUploadChunk)
	case protocol.MsgFileDownloadStart:
		return fromDevice && (typ == protocol.BinFileDownloadChunk || typ == protocol.BinFileTransferEnd)
	}
	return false
}

type NXStream struct {
	*quic.Stream
	Route   NXRoute
	writeMu sync.Mutex
}

func (s *NXStream) WriteFrame(kind byte, data []byte) error {
	s.writeMu.Lock()
	defer s.writeMu.Unlock()
	_ = s.SetWriteDeadline(time.Now().Add(15 * time.Second))
	return WriteFrame(s.Stream, kind, data)
}

func (s *NXStream) Abort() {
	s.CancelRead(1)
	s.CancelWrite(1)
}

func NXTelemetrySample(typ protocol.MessageType) bool {
	switch typ {
	case protocol.MsgHostProfile, protocol.MsgHostMetrics, protocol.MsgHostInspectResult:
		return true
	default:
		return false
	}
}

func NXTelemetryCommand(typ protocol.MessageType) bool {
	return typ == protocol.MsgMetricsSubscribe || typ == protocol.MsgHostInspect
}
