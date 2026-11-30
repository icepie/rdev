//go:build !linux

package telemetry

import "rdev/internal/protocol"

type gpuCollector struct{}

func newGPUCollector() *gpuCollector { return &gpuCollector{} }

func (g *gpuCollector) info() []protocol.HostGPUInfo { return nil }

func (g *gpuCollector) collect() []protocol.HostGPUMetric { return nil }
