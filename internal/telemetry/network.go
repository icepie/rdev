package telemetry

import (
	"net"
	"sort"
	"strings"
	"time"

	"rdev/internal/protocol"

	psnet "github.com/shirou/gopsutil/v4/net"
)

func skipNetworkInterface(name string) bool {
	lower := strings.ToLower(strings.TrimSpace(name))
	if lower == "" || lower == "lo" || strings.HasPrefix(lower, "lo0") || strings.Contains(lower, "loopback") {
		return true
	}
	prefixes := []string{
		"veth", "docker", "br-", "virbr", "cni", "flannel", "cali", "kube",
		"podman", "wg", "tailscale", "utun", "awdl", "llw", "anpi", "ap1",
		"bridge", "gif", "stf", "vEthernet",
	}
	for _, p := range prefixes {
		if strings.HasPrefix(lower, strings.ToLower(p)) {
			return true
		}
	}
	return false
}

func collectInterfaceAddrs() (byName map[string][]string, flat []string) {
	byName = make(map[string][]string)
	ifaces, err := net.Interfaces()
	if err != nil {
		return byName, nil
	}
	seen := make(map[string]struct{})
	for _, iface := range ifaces {
		if iface.Flags&net.FlagUp == 0 || iface.Flags&net.FlagLoopback != 0 {
			continue
		}
		if skipNetworkInterface(iface.Name) {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			var ip net.IP
			switch v := a.(type) {
			case *net.IPNet:
				ip = v.IP
			case *net.IPAddr:
				ip = v.IP
			}
			if ip == nil || ip.IsLoopback() || ip.IsLinkLocalUnicast() || ip.IsLinkLocalMulticast() {
				continue
			}
			s := ip.String()
			byName[iface.Name] = append(byName[iface.Name], s)
			if _, ok := seen[s]; !ok {
				seen[s] = struct{}{}
				flat = append(flat, s)
			}
		}
	}
	sort.Strings(flat)
	return byName, flat
}

func (c *Collector) collectNetwork(intervalKey int, detail bool, now time.Time, out *protocol.HostMetrics) {
	netIO, err := psnet.IOCounters(true)
	if err != nil || len(netIO) == 0 {
		return
	}

	var addrMap map[string][]string
	if detail {
		addrMap, _ = collectInterfaceAddrs()
	}

	c.mu.Lock()
	prevMap, ok := c.lastNetIO[intervalKey]
	if !ok {
		prevMap, ok = c.lastNetIO[DefaultIntervalKey]
	}
	nextMap := make(map[string]netCounterSample, len(netIO))
	var sumRxBps, sumTxBps, sumRxTotal, sumTxTotal uint64
	var ifaceMetrics []protocol.HostNetMetric
	if detail {
		ifaceMetrics = make([]protocol.HostNetMetric, 0, len(netIO))
	}

	for _, v := range netIO {
		if skipNetworkInterface(v.Name) {
			continue
		}
		// Skip completely silent interfaces unless they hold an active IP.
		if v.BytesRecv == 0 && v.BytesSent == 0 && len(addrMap[v.Name]) == 0 {
			continue
		}
		nextMap[v.Name] = netCounterSample{rxBytes: v.BytesRecv, txBytes: v.BytesSent, at: now}
		sumRxTotal += v.BytesRecv
		sumTxTotal += v.BytesSent

		var rxBps, txBps uint64
		if ok {
			if prev, exists := prevMap[v.Name]; exists {
				elapsed := now.Sub(prev.at).Seconds()
				if elapsed > 0.05 {
					rxBps = uint64(float64(saturatingSub(v.BytesRecv, prev.rxBytes)) / elapsed)
					txBps = uint64(float64(saturatingSub(v.BytesSent, prev.txBytes)) / elapsed)
				}
			}
		}
		sumRxBps += rxBps
		sumTxBps += txBps

		if detail {
			ifaceMetrics = append(ifaceMetrics, protocol.HostNetMetric{
				Name:    v.Name,
				Addrs:   addrMap[v.Name],
				RxBps:   rxBps,
				TxBps:   txBps,
				TotalRx: v.BytesRecv,
				TotalTx: v.BytesSent,
			})
		}
	}
	c.lastNetIO[intervalKey] = nextMap
	c.mu.Unlock()

	out.NetRxBps = sumRxBps
	out.NetTxBps = sumTxBps
	out.NetRxTotal = sumRxTotal
	out.NetTxTotal = sumTxTotal
	if detail && len(ifaceMetrics) > 0 {
		sort.Slice(ifaceMetrics, func(i, j int) bool {
			return ifaceMetrics[i].Name < ifaceMetrics[j].Name
		})
		out.NetIfaces = ifaceMetrics
	}
}
