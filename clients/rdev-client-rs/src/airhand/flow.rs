//! Airhand-style congestion control & adaptive bitrate controller.
//!
//! Tracks in-flight frame bytes (`budget = bitrate * (rtt + 50ms)`) and RTT from
//! browser FrameAcks, skipping new frames when the network is backed up so latency
//! never builds up, and backing off bitrate smoothly on congestion.

use std::collections::VecDeque;

const MIN_BITRATE_KBPS: u32 = 600;
const MAX_BITRATE_KBPS: u32 = 50_000;
const EXTRA_BUDGET_MS: f64 = 50.0;
const MIN_INFLIGHT_BYTES: usize = 64 * 1024;

#[derive(Debug, Clone, Copy)]
struct InFlightFrame {
    seq: u32,
    bytes: usize,
    sent_us: u64,
}

#[derive(Debug)]
pub struct FlowController {
    target_bitrate_kbps: u32,
    current_bitrate_kbps: u32,
    adaptive: bool,
    rtt_ms: f64,
    min_rtt_ms: f64,
    in_flight: VecDeque<InFlightFrame>,
    in_flight_bytes: usize,
    acked_frames: u64,
    skipped_frames: u64,
}

impl FlowController {
    pub fn new(bitrate_kbps: u32, adaptive: bool) -> Self {
        let br = bitrate_kbps.clamp(MIN_BITRATE_KBPS, MAX_BITRATE_KBPS);
        Self {
            target_bitrate_kbps: br,
            current_bitrate_kbps: br,
            adaptive,
            rtt_ms: 25.0,
            min_rtt_ms: 15.0,
            in_flight: VecDeque::with_capacity(32),
            in_flight_bytes: 0,
            acked_frames: 0,
            skipped_frames: 0,
        }
    }

    pub fn set_target(&mut self, bitrate_kbps: u32, adaptive: bool) {
        self.target_bitrate_kbps = bitrate_kbps.clamp(MIN_BITRATE_KBPS, MAX_BITRATE_KBPS);
        self.adaptive = adaptive;
        if !adaptive || self.current_bitrate_kbps > self.target_bitrate_kbps {
            self.current_bitrate_kbps = self.target_bitrate_kbps;
        }
    }

    pub fn current_bitrate_kbps(&self) -> u32 {
        self.current_bitrate_kbps
    }

    pub fn rtt_ms(&self) -> f64 {
        self.rtt_ms
    }

    pub fn skipped_frames(&self) -> u64 {
        self.skipped_frames
    }

    pub fn in_flight_budget_bytes(&self) -> usize {
        let window_sec = (self.rtt_ms.clamp(5.0, 400.0) + EXTRA_BUDGET_MS) / 1000.0;
        let bytes = ((self.current_bitrate_kbps as f64) * 1000.0 / 8.0) * window_sec;
        (bytes as usize).max(MIN_INFLIGHT_BYTES)
    }

    /// Returns true if we have budget to send a new frame; otherwise records a skip.
    pub fn can_send(&mut self, now_us: u64, is_keyframe: bool) -> bool {
        // Expire stale unacked entries older than 1.5s so a dropped Ack never stalls forever.
        while let Some(front) = self.in_flight.front() {
            if now_us.saturating_sub(front.sent_us) > 1_500_000 {
                let popped = self.in_flight.pop_front().unwrap();
                self.in_flight_bytes = self.in_flight_bytes.saturating_sub(popped.bytes);
            } else {
                break;
            }
        }
        if is_keyframe {
            return true;
        }
        if self.in_flight_bytes <= self.in_flight_budget_bytes() {
            true
        } else {
            self.skipped_frames += 1;
            if self.adaptive {
                self.current_bitrate_kbps = ((self.current_bitrate_kbps as f64) * 0.92)
                    .round()
                    .max(MIN_BITRATE_KBPS as f64)
                    as u32;
            }
            false
        }
    }

    pub fn on_frame_sent(&mut self, seq: u32, bytes: usize, now_us: u64) {
        self.in_flight.push_back(InFlightFrame {
            seq,
            bytes,
            sent_us: now_us,
        });
        self.in_flight_bytes = self.in_flight_bytes.saturating_add(bytes);
    }

    pub fn on_ack(&mut self, seq: u32, capture_us: u64, now_us: u64) {
        self.acked_frames += 1;
        while let Some(front) = self.in_flight.front() {
            if front.seq <= seq {
                let popped = self.in_flight.pop_front().unwrap();
                self.in_flight_bytes = self.in_flight_bytes.saturating_sub(popped.bytes);
            } else {
                break;
            }
        }
        if now_us >= capture_us {
            let sample_ms = ((now_us - capture_us) as f64) / 1000.0;
            if sample_ms > 0.1 && sample_ms < 5000.0 {
                self.rtt_ms = self.rtt_ms * 0.8 + sample_ms * 0.2;
                if sample_ms < self.min_rtt_ms {
                    self.min_rtt_ms = sample_ms;
                }
                if self.adaptive {
                    let queueing = self.rtt_ms - self.min_rtt_ms;
                    if queueing > 60.0 {
                        self.current_bitrate_kbps = ((self.current_bitrate_kbps as f64) * 0.85)
                            .round()
                            .max(MIN_BITRATE_KBPS as f64)
                            as u32;
                    } else if queueing < 20.0
                        && self.current_bitrate_kbps < self.target_bitrate_kbps
                    {
                        self.current_bitrate_kbps = ((self.current_bitrate_kbps as f64) * 1.04
                            + 60.0)
                            .round()
                            .min(self.target_bitrate_kbps as f64)
                            as u32;
                    }
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn skips_frames_when_inflight_exceeds_budget_and_recovers_on_ack() {
        let mut fc = FlowController::new(4000, true);
        let t0 = 1_000_000u64;
        assert!(fc.can_send(t0, false));
        fc.on_frame_sent(1, 500_000, t0);
        // Way above budget -> should skip delta frame, but allow keyframe
        assert!(!fc.can_send(t0 + 10_000, false));
        assert!(fc.can_send(t0 + 10_000, true));
        assert_eq!(fc.skipped_frames(), 1);
        // Ack clears in-flight window
        fc.on_ack(1, t0, t0 + 20_000);
        assert!(fc.can_send(t0 + 25_000, false));
    }
}
