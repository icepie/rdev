package server

import (
	"encoding/json"
	"net"
	"net/http"
	"net/url"
	"strings"
)

type clientDownloadItem struct {
	ID        string `json:"id"`
	OS        string `json:"os"`     // windows | macos | linux | android
	Arch      string `json:"arch"`   // amd64 | arm64 | win7 | universal
	Flavor    string `json:"flavor"` // go | rs | nx | android
	Label     string `json:"label"`
	Asset     string `json:"asset"`
	ProxyURL  string `json:"proxyUrl"`
	DirectURL string `json:"directUrl"`
	GUI       bool   `json:"gui"`
	Note      string `json:"note,omitempty"`
}

type clientDownloadsResponse struct {
	ConnectServer string               `json:"connectServer"`
	SchemePrefix  string               `json:"schemePrefix"`
	Items         []clientDownloadItem `json:"items"`
}

func (s *Server) resolvedConnectServer(r *http.Request) string {
	if pub := strings.TrimSpace(s.PublicServer); pub != "" {
		return pub
	}
	origin, err := url.Parse("http://" + r.Host)
	if err != nil || origin.Hostname() == "" {
		return ""
	}
	scheme := "ws://"
	if r.TLS != nil || strings.EqualFold(strings.TrimSpace(strings.Split(r.Header.Get("X-Forwarded-Proto"), ",")[0]), "https") {
		scheme = "wss://"
	}
	endpoints := make([]string, 0, 3)
	if s.TCPPort != "" {
		endpoints = append(endpoints, "tcp://"+net.JoinHostPort(origin.Hostname(), s.TCPPort))
	}
	if s.KCPPort != "" {
		endpoints = append(endpoints, "kcp://"+net.JoinHostPort(origin.Hostname(), s.KCPPort))
	}
	endpoints = append(endpoints, scheme+r.Host)
	return strings.Join(endpoints, ",")
}

func makeDownloadItem(id, osName, arch, flavor, label, asset string, gui bool, note string) clientDownloadItem {
	q := url.QueryEscape(asset)
	return clientDownloadItem{
		ID:        id,
		OS:        osName,
		Arch:      arch,
		Flavor:    flavor,
		Label:     label,
		Asset:     asset,
		ProxyURL:  "/download-release-proxy?asset=" + q + "&tag=latest",
		DirectURL: "/download-release?asset=" + q + "&tag=latest",
		GUI:       gui,
		Note:      note,
	}
}

// HandleClientDownloadsAPI returns the recommended server connect string and
// downloadable desktop/mobile client packages.
func (s *Server) HandleClientDownloadsAPI(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		w.Header().Set("Allow", "GET, HEAD")
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if s.AdminToken != "" && !s.authOK(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	resp := clientDownloadsResponse{
		ConnectServer: s.resolvedConnectServer(r),
		Items: []clientDownloadItem{
			makeDownloadItem("win-amd64-rs", "windows", "amd64", "rs", "Windows (x64 · Rust)", "rdev-client-rs-windows-amd64.zip", false, "高性能远程桌面与 CLI"),
			makeDownloadItem("win-arm64-rs", "windows", "arm64", "rs", "Windows (ARM64 · Rust)", "rdev-client-rs-windows-arm64.zip", false, "原生 ARM64 CLI"),
			makeDownloadItem("win-win7-rs", "windows", "win7", "rs", "Windows 7 (x64 · Rust)", "rdev-client-rs-windows-win7-amd64.zip", false, "Win7 兼容包"),
			makeDownloadItem("win-amd64-go", "windows", "amd64", "go", "Windows (x64 · Go)", "rdev-client-windows-amd64.exe", false, "单文件免解压 CLI"),
			makeDownloadItem("win-arm64-go", "windows", "arm64", "go", "Windows (ARM64 · Go)", "rdev-client-windows-arm64.exe", false, "单文件免解压 CLI"),
			makeDownloadItem("mac-arm64-rs", "macos", "arm64", "rs", "macOS (Apple Silicon · Rust)", "rdev-client-rs-darwin-arm64.tar.gz", false, "M1/M2/M3/M4 原生支持"),
			makeDownloadItem("mac-amd64-rs", "macos", "amd64", "rs", "macOS (Intel · Rust)", "rdev-client-rs-darwin-amd64.tar.gz", false, "Intel Mac"),
			makeDownloadItem("mac-arm64-go", "macos", "arm64", "go", "macOS (Apple Silicon · Go)", "rdev-client-darwin-arm64", false, "单文件 CLI"),
			makeDownloadItem("mac-amd64-go", "macos", "amd64", "go", "macOS (Intel · Go)", "rdev-client-darwin-amd64", false, "单文件 CLI"),
			makeDownloadItem("linux-amd64-rs", "linux", "amd64", "rs", "Linux (x64 · Rust)", "rdev-client-rs-linux-amd64.tar.gz", false, "高性能远程桌面与 CLI"),
			makeDownloadItem("linux-arm64-rs", "linux", "arm64", "rs", "Linux (ARM64 · Rust)", "rdev-client-rs-linux-arm64.tar.gz", false, "ARM64 服务端/开发板"),
			makeDownloadItem("linux-amd64-go", "linux", "amd64", "go", "Linux (x64 · Go)", "rdev-client-linux-amd64", false, "单文件 CLI"),
			makeDownloadItem("linux-arm64-go", "linux", "arm64", "go", "Linux (ARM64 · Go)", "rdev-client-linux-arm64", false, "单文件 CLI"),
			makeDownloadItem("linux-amd64-nx", "linux", "amd64", "nx", "Linux (x64 · NX)", "rdev-native-linux-amd64", false, "原生 C CLI"),
			makeDownloadItem("win-amd64-nx", "windows", "amd64", "nx", "Windows (x64 · NX)", "rdev-native-windows-amd64.exe", false, "原生 C++ CLI"),
			makeDownloadItem("mac-arm64-nx", "macos", "arm64", "nx", "macOS (Apple Silicon · NX)", "rdev-native-darwin-arm64", false, "原生 Swift CLI"),
			makeDownloadItem("android-apk", "android", "universal", "android", "Android APK", "rdev-android-apk-debug.apk", true, "Android 移动端客户端"),
		},
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.Method != http.MethodHead {
		_ = json.NewEncoder(w).Encode(resp)
	}
}
