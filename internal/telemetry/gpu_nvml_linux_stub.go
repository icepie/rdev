//go:build linux && !amd64 && !arm64

package telemetry

import "rdev/internal/protocol"

type nvmlCollector struct{}

func newNVMLCollector() *nvmlCollector { return nil }

func (n *nvmlCollector) info() []protocol.HostGPUInfo { return nil }

func (n *nvmlCollector) collect() []protocol.HostGPUMetric { return nil }

func (n *nvmlCollector) collectProcessGPU() map[int32]float64 { return nil }
