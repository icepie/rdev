//! Airhand remote desktop protocol & engine for `rdev-client-rs`.
//!
//! Wire-compatible with `sqlpxc/airhand`'s 24-byte LE media packet format,
//! 9-byte QUIC session stream headers (`session_id u64 LE | lane u8`),
//! 9-byte QUIC datagram headers (`session_id u64 LE | kind u8`),
//! Ack-based congestion control, OpenH264 low-latency screen encoding,
//! and Opus system audio streaming.

pub mod audio;
pub mod capture;
pub mod encoder;
pub mod flow;
pub mod proto;
pub mod service;
pub mod tunnel;

use std::net::SocketAddr;

/// Derive the loopback Airhand local service port from the GPU desktop local
/// address (e.g. `127.0.0.1:1701` -> `127.0.0.1:1901`), staying clear of
/// `rdev-desktop` (`1701..=1720`).
pub fn helper_airhand_addr(gpu_desktop_addr: SocketAddr) -> SocketAddr {
    let port = if gpu_desktop_addr.port() <= u16::MAX - 200 {
        gpu_desktop_addr.port() + 200
    } else {
        gpu_desktop_addr.port().saturating_sub(200).max(1024)
    };
    SocketAddr::new(gpu_desktop_addr.ip(), port)
}
