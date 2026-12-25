package server

import (
	"bytes"
	"encoding/json"
	"fmt"
	"html"
	"net/http"
	"regexp"
	"strings"
	"time"

	nxweb "rdev/clients/rdev-native/web"
)

func serveNativeViewer(w http.ResponseWriter, r *http.Request, client *ClientConn) {
	prefix := nativeDesktopPathPrefix(client.ID)
	name := strings.TrimPrefix(r.URL.Path, prefix)
	if r.URL.Path == strings.TrimSuffix(prefix, "/") || name == "" || strings.HasPrefix(name, "display/") {
		name = "index.html"
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	data, err := nxweb.Assets.ReadFile(name)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Cache-Control", "private, no-cache")
	w.Header().Set("Referrer-Policy", "no-referrer")
	if name == "index.html" {
		data = injectNativeDesktopBase(data, prefix)
	}
	http.ServeContent(w, r, name, time.Time{}, bytes.NewReader(data))
}

// nativeDesktopRootAttrRE matches root-relative URLs in HTML attributes. The
// The embedded NX viewer build uses absolute paths (/style.css, /app.js),
// which escape the /native-desktop/<device>/ mount unless rewritten.
var nativeDesktopRootAttrRE = regexp.MustCompile(`(?i)\b(href|src|action|poster)(\s*=\s*["'])(/[^"']*)`)

func prefixNativeDesktopRootURLs(body []byte, prefix string) []byte {
	base := strings.TrimSuffix(prefix, "/")
	if base == "" {
		return body
	}
	matches := nativeDesktopRootAttrRE.FindAllSubmatchIndex(body, -1)
	if len(matches) == 0 {
		return body
	}
	out := make([]byte, 0, len(body)+len(matches)*len(base))
	last := 0
	for _, m := range matches {
		urlStart, urlEnd := m[6], m[7]
		raw := body[urlStart:urlEnd]
		out = append(out, body[last:urlStart]...)
		if bytes.HasPrefix(raw, []byte("//")) || bytes.Equal(raw, []byte(base)) || bytes.HasPrefix(raw, []byte(base+"/")) {
			out = append(out, raw...)
		} else {
			out = append(out, base...)
			out = append(out, raw...)
		}
		last = urlEnd
	}
	out = append(out, body[last:]...)
	return out
}

func injectNativeDesktopBase(body []byte, prefix string) []byte {
	marker := []byte("<head>")
	idx := bytes.Index(body, marker)
	if idx < 0 {
		return body
	}
	body = prefixNativeDesktopRootURLs(body, prefix)
	// Recompute the head position in case an attribute before </head> changed
	// length (the head marker itself precedes those attributes and stays put).
	baseHref := html.EscapeString(prefix)
	prefixJSON, _ := json.Marshal(prefix)
	baseJSON, _ := json.Marshal(strings.TrimSuffix(prefix, "/"))
	// The shim runs before the viewer's inline scripts and modules. It keeps
	// root-absolute fetch/XHR/history URLs scoped to the RDev device mount so
	// bundled viewers built for a standalone tailnet host keep working.
	shim := fmt.Sprintf(`<head><base href="%s"><script>window.__trBasePath=%s;(function(){var b=%s,p=b+"/";function mp(u){if(typeof u!=="string")return u;if(u.slice(0,2)==="//")return u;var o=location.origin;if(u.indexOf(o+"/")===0)u=u.slice(o.length);if(u.charAt(0)!=="/"||u===b||u.indexOf(p)===0||u.indexOf("/native-desktop/")===0)return u;return b+u}var f=window.fetch;if(f)window.fetch=function(i,o){if(typeof i==="string")i=mp(i);else if(typeof URL!=="undefined"&&i instanceof URL){var v=mp(i.href);if(v!==i.href)i=v}return f.call(this,i,o)};var x=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(method,url){if(arguments.length>1)arguments[1]=mp(url);return x.apply(this,arguments)};var ps=history.pushState,rs=history.replaceState;history.pushState=function(s,t,u){return ps.call(this,s,t,mp(u))};history.replaceState=function(s,t,u){return rs.call(this,s,t,mp(u))};})();</script>`, baseHref, prefixJSON, baseJSON)
	injected := shim
	out := make([]byte, 0, len(body)+len(injected))
	out = append(out, body[:idx]...)
	out = append(out, injected...)
	out = append(out, body[idx+len(marker):]...)
	return out
}
