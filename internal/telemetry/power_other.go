//go:build !linux && !darwin

package telemetry

func (c *Collector) collectSystemPower() float64 {
	return 0
}
