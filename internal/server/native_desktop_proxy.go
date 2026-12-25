package server

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"log"
	"net/http"
	"strings"
)

func buildNativeDesktopRawRequest(r *http.Request, deviceID string, websocketUpgrade bool) ([]byte, string, error) {
	targetPath := strings.TrimPrefix(r.URL.Path, nativeDesktopProxyPrefix+"/"+deviceID)
	if targetPath == "" {
		targetPath = "/"
	}
	if !strings.HasPrefix(targetPath, "/") {
		targetPath = "/" + targetPath
	}
	if r.URL.RawQuery != "" {
		targetPath += "?" + r.URL.RawQuery
	}

	var out bytes.Buffer
	fmt.Fprintf(&out, "%s %s HTTP/1.1\r\n", r.Method, targetPath)
	out.WriteString("Host: 127.0.0.1\r\n")
	for key, values := range r.Header {
		if strings.EqualFold(key, "Host") ||
			strings.EqualFold(key, "X-Forwarded-For") ||
			strings.EqualFold(key, "X-TailRemote-Local") ||
			strings.EqualFold(key, "X-RDev-Token") ||
			strings.EqualFold(key, "X-RDev-Tunnel") ||
			strings.EqualFold(key, "Authorization") {
			continue
		}
		if strings.EqualFold(key, "Cookie") {
			for _, value := range values {
				if cookie := stripNativeDesktopAuthCookie(value); cookie != "" {
					fmt.Fprintf(&out, "Cookie: %s\r\n", cookie)
				}
			}
			continue
		}
		if !websocketUpgrade && strings.EqualFold(key, "Accept-Encoding") {
			continue
		}
		if strings.EqualFold(key, "Connection") {
			continue
		}
		for _, value := range values {
			fmt.Fprintf(&out, "%s: %s\r\n", key, value)
		}
	}
	if websocketUpgrade {
		out.WriteString("Connection: Upgrade\r\n")
	} else {
		out.WriteString("Connection: close\r\n")
	}
	out.WriteString("\r\n")
	if r.Body != nil {
		body, err := io.ReadAll(io.LimitReader(r.Body, gpuDesktopRequestBodyLimit+1))
		if err != nil {
			return nil, "", err
		}
		if len(body) > gpuDesktopRequestBodyLimit {
			return nil, "", fmt.Errorf("%w (limit %d bytes)", errGPUDesktopRequestTooLarge, gpuDesktopRequestBodyLimit)
		}
		_, _ = out.Write(body)
	}
	return out.Bytes(), targetPath, nil
}

func stripNativeDesktopAuthCookie(header string) string {
	parts := strings.Split(header, ";")
	kept := parts[:0]
	for _, part := range parts {
		name, _, _ := strings.Cut(strings.TrimSpace(part), "=")
		if name == nativeDesktopAuthCookie || name == nativePasswordCookie {
			continue
		}
		if strings.TrimSpace(part) != "" {
			kept = append(kept, strings.TrimSpace(part))
		}
	}
	return strings.Join(kept, "; ")
}

func nativeDesktopStreamReader(stream *gpuDesktopStream, tunnel *gpuDesktopTunnel) *gpuDesktopStreamReader {
	return &gpuDesktopStreamReader{stream: stream, tunnel: tunnel, idle: gpuDesktopTunnelReadWait}
}

func proxyNativeDesktopHTTP(w http.ResponseWriter, r *http.Request, tunnel *gpuDesktopTunnel, deviceID string) {
	stream, err := tunnel.openStream()
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadGateway)
		return
	}
	defer tunnel.sendClose(stream.id)

	rawReq, targetPath, err := buildNativeDesktopRawRequest(r, deviceID, false)
	if err != nil {
		if errors.Is(err, errGPUDesktopRequestTooLarge) {
			http.Error(w, err.Error(), http.StatusRequestEntityTooLarge)
			return
		}
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	if !tunnel.sendData(stream.id, rawReq) {
		http.Error(w, "native desktop tunnel send failed", http.StatusBadGateway)
		return
	}

	reader := nativeDesktopStreamReader(stream, tunnel)
	resp, err := http.ReadResponse(bufio.NewReaderSize(reader, gpuDesktopResponseHeaderSize), r)
	if err != nil {
		writeGPUDesktopProxyError(w, err, "response headers")
		return
	}
	defer resp.Body.Close()

	for key, values := range resp.Header {
		if strings.EqualFold(key, "Content-Length") ||
			strings.EqualFold(key, "Transfer-Encoding") ||
			strings.EqualFold(key, "Connection") {
			continue
		}
		for _, value := range values {
			w.Header().Add(key, value)
		}
	}
	w.WriteHeader(resp.StatusCode)
	if _, err := io.Copy(w, resp.Body); err != nil {
		if r.Context().Err() == nil {
			log.Printf("native desktop response truncated: device=%s path=%s err=%v", deviceID, targetPath, err)
		}
		panic(http.ErrAbortHandler)
	}
}

func (s *Server) proxyNativeDesktopWebSocket(w http.ResponseWriter, r *http.Request, tunnel *gpuDesktopTunnel, deviceID string) {
	stream, err := tunnel.openStream()
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadGateway)
		return
	}
	defer tunnel.sendClose(stream.id)

	rawReq, _, err := buildNativeDesktopRawRequest(r, deviceID, true)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	hijacker, ok := w.(http.Hijacker)
	if !ok {
		http.Error(w, "websocket hijack unsupported", http.StatusInternalServerError)
		return
	}
	clientConn, clientBuf, err := hijacker.Hijack()
	if err != nil {
		return
	}
	defer clientConn.Close()

	if !tunnel.sendData(stream.id, rawReq) {
		return
	}
	go func() {
		defer tunnel.sendClose(stream.id)
		_, _ = io.Copy(tunnelWriter{tunnel: tunnel, streamID: stream.id}, clientBuf.Reader)
	}()
	for {
		data, ok := <-stream.data
		if !ok {
			return
		}
		stream.release(data)
		if err := writeGPUDesktopBrowser(clientConn, data); err != nil {
			log.Printf("native desktop browser write failed: device=%s stream=%d bytes=%d err=%v", deviceID, stream.id, len(data), err)
			return
		}
	}
}

type tunnelWriter struct {
	tunnel   *gpuDesktopTunnel
	streamID uint64
}

func (w tunnelWriter) Write(p []byte) (int, error) {
	if !w.tunnel.sendData(w.streamID, p) {
		return 0, io.ErrClosedPipe
	}
	return len(p), nil
}
