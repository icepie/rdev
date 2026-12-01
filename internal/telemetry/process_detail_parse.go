package telemetry

import (
	"encoding/hex"
	"fmt"
	"net"
	"sort"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

// parseProcNetTable parses /proc/net/{tcp,tcp6,udp,udp6} lines and returns
// connections whose socket inode is present in targetInodes.
func parseProcNetTable(proto string, raw string, targetInodes map[uint64]struct{}) ([]protocol.HostProcessConnection, []int) {
	if len(targetInodes) == 0 {
		return nil, nil
	}
	isV6 := strings.HasSuffix(proto, "6")
	isUDP := strings.HasPrefix(proto, "udp")
	var conns []protocol.HostProcessConnection
	portSet := make(map[int]struct{})

	lines := strings.Split(raw, "\n")
	for i, line := range lines {
		if i == 0 {
			continue // header
		}
		fields := strings.Fields(line)
		if len(fields) < 10 {
			continue
		}
		inode, err := strconv.ParseUint(fields[9], 10, 64)
		if err != nil || inode == 0 {
			continue
		}
		if _, ok := targetInodes[inode]; !ok {
			continue
		}
		localAddr, localPort, ok := decodeProcNetAddr(fields[1], isV6)
		if !ok {
			continue
		}
		remoteAddr, remotePort, _ := decodeProcNetAddr(fields[2], isV6)
		state := decodeProcNetState(fields[3], isUDP)
		if (state == "LISTEN" || (isUDP && remotePort == 0)) && localPort > 0 {
			portSet[localPort] = struct{}{}
		}
		if remotePort == 0 {
			remoteAddr = ""
		}
		conns = append(conns, protocol.HostProcessConnection{
			Proto:      proto,
			LocalAddr:  localAddr,
			RemoteAddr: remoteAddr,
			State:      state,
		})
	}
	return conns, sortedIntSet(portSet)
}

func decodeProcNetAddr(hexAddrPort string, isV6 bool) (string, int, bool) {
	parts := strings.SplitN(hexAddrPort, ":", 2)
	if len(parts) != 2 {
		return "", 0, false
	}
	port64, err := strconv.ParseUint(parts[1], 16, 16)
	if err != nil {
		return "", 0, false
	}
	port := int(port64)
	ipBytes, err := hex.DecodeString(parts[0])
	if err != nil {
		return "", 0, false
	}
	var ip net.IP
	if !isV6 && len(ipBytes) == 4 {
		// Linux /proc/net/tcp stores IPv4 in little-endian 32-bit word.
		ip = net.IPv4(ipBytes[3], ipBytes[2], ipBytes[1], ipBytes[0])
	} else if isV6 && len(ipBytes) == 16 {
		// Linux /proc/net/tcp6 stores IPv6 as four little-endian 32-bit words.
		out := make([]byte, 16)
		for w := 0; w < 4; w++ {
			off := w * 4
			out[off+0] = ipBytes[off+3]
			out[off+1] = ipBytes[off+2]
			out[off+2] = ipBytes[off+1]
			out[off+3] = ipBytes[off+0]
		}
		ip = net.IP(out)
	} else {
		return "", 0, false
	}
	if ip.IsUnspecified() {
		if isV6 {
			return fmt.Sprintf("[::]:%d", port), port, true
		}
		return fmt.Sprintf("0.0.0.0:%d", port), port, true
	}
	return net.JoinHostPort(ip.String(), strconv.Itoa(port)), port, true
}

func decodeProcNetState(hexState string, isUDP bool) string {
	switch strings.ToUpper(strings.TrimSpace(hexState)) {
	case "01":
		return "ESTABLISHED"
	case "02":
		return "SYN_SENT"
	case "03":
		return "SYN_RECV"
	case "04":
		return "FIN_WAIT1"
	case "05":
		return "FIN_WAIT2"
	case "06":
		return "TIME_WAIT"
	case "07":
		if isUDP {
			return "UNCONN"
		}
		return "CLOSE"
	case "08":
		return "CLOSE_WAIT"
	case "09":
		return "LAST_ACK"
	case "0A":
		return "LISTEN"
	case "0B":
		return "CLOSING"
	default:
		return ""
	}
}

// parseSystemdInhibitor parses a /run/systemd/inhibit/* key=value file and
// returns a human-readable reason if it belongs to targetPID.
func parseSystemdInhibitor(raw string, targetPID int32) string {
	var pid int32
	var what, who, why string
	for _, line := range strings.Split(raw, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		k, v, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		switch k {
		case "PID":
			if n, err := strconv.Atoi(strings.TrimSpace(v)); err == nil {
				pid = int32(n)
			}
		case "WHAT":
			what = strings.TrimSpace(v)
		case "WHO":
			who = strings.TrimSpace(v)
		case "WHY":
			why = strings.TrimSpace(v)
		}
	}
	if pid == 0 || pid != targetPID {
		return ""
	}
	parts := make([]string, 0, 3)
	if what != "" {
		parts = append(parts, what)
	}
	if why != "" {
		parts = append(parts, why)
	} else if who != "" {
		parts = append(parts, who)
	}
	return strings.Join(parts, ": ")
}

// parseLsofConnections parses `lsof -nP -a -p <pid> -i` output (macOS fallback).
func parseLsofConnections(raw string) ([]protocol.HostProcessConnection, []int) {
	var conns []protocol.HostProcessConnection
	portSet := make(map[int]struct{})
	for i, line := range strings.Split(raw, "\n") {
		if i == 0 {
			continue
		}
		fields := strings.Fields(line)
		if len(fields) < 9 {
			continue
		}
		ipType := strings.ToLower(fields[4]) // IPv4 | IPv6
		proto := strings.ToLower(fields[7])  // TCP | UDP
		if proto != "tcp" && proto != "udp" {
			continue
		}
		if ipType == "ipv6" {
			proto += "6"
		}
		nameField := fields[8]
		state := ""
		if len(fields) >= 10 {
			s := strings.Trim(fields[9], "()")
			state = strings.ToUpper(s)
		}
		localAddr := nameField
		remoteAddr := ""
		if left, right, ok := strings.Cut(nameField, "->"); ok {
			localAddr = left
			remoteAddr = right
		}
		if state == "LISTEN" || (strings.HasPrefix(proto, "udp") && remoteAddr == "") {
			if p := extractPort(localAddr); p > 0 {
				portSet[p] = struct{}{}
			}
		}
		conns = append(conns, protocol.HostProcessConnection{
			Proto:      proto,
			LocalAddr:  localAddr,
			RemoteAddr: remoteAddr,
			State:      state,
		})
	}
	return conns, sortedIntSet(portSet)
}

// parsePmsetAssertions extracts sleep-prevention assertions held by targetPID
// from `pmset -g assertions`.
func parsePmsetAssertions(raw string, targetPID int32) []string {
	prefix := fmt.Sprintf("pid %d(", targetPID)
	seen := make(map[string]struct{})
	var reasons []string
	for _, line := range strings.Split(raw, "\n") {
		trimmed := strings.TrimSpace(line)
		if !strings.HasPrefix(trimmed, prefix) {
			continue
		}
		// Example: pid 123(caffeinate): [0x...] 00:05:12 PreventUserIdleSystemSleep named: "reason"
		_, rest, ok := strings.Cut(trimmed, "] ")
		if !ok {
			continue
		}
		fields := strings.Fields(rest)
		if len(fields) < 2 {
			continue
		}
		kind := fields[1]
		label := kind
		if idx := strings.Index(rest, "named:"); idx >= 0 {
			name := strings.Trim(strings.TrimSpace(rest[idx+len("named:"):]), `"`)
			if name != "" {
				label = kind + ": " + name
			}
		}
		if _, dup := seen[label]; !dup {
			seen[label] = struct{}{}
			reasons = append(reasons, label)
		}
	}
	return reasons
}

func extractPort(addr string) int {
	idx := strings.LastIndex(addr, ":")
	if idx < 0 || idx+1 >= len(addr) {
		return 0
	}
	p, err := strconv.Atoi(addr[idx+1:])
	if err != nil || p <= 0 || p > 65535 {
		return 0
	}
	return p
}

func sortedIntSet(set map[int]struct{}) []int {
	if len(set) == 0 {
		return nil
	}
	out := make([]int, 0, len(set))
	for v := range set {
		out = append(out, v)
	}
	sort.Ints(out)
	return out
}

func sortConnections(conns []protocol.HostProcessConnection) {
	sort.Slice(conns, func(i, j int) bool {
		li := conns[i].State == "LISTEN"
		lj := conns[j].State == "LISTEN"
		if li != lj {
			return li
		}
		if conns[i].Proto != conns[j].Proto {
			return conns[i].Proto < conns[j].Proto
		}
		if conns[i].LocalAddr != conns[j].LocalAddr {
			return conns[i].LocalAddr < conns[j].LocalAddr
		}
		return conns[i].RemoteAddr < conns[j].RemoteAddr
	})
}
