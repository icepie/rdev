//go:build !linux && !windows && !darwin

package telemetry

import "rdev/internal/protocol"

type gpuCollector struct{}

func newGPUCollector() *gpuCollector { return &gpuCollector{} }

func (g *gpuCollector) info() []protocol.HostGPUInfo { return nil }

func (g *gpuCollector) collect() []protocol.HostGPUMetric { return nil }

func (g *gpuCollector) collectProcessGPU() map[int32]float64 { return nil }
