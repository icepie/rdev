//! Airhand v10 wire protocol primitives:
//! - 24-byte LE Media Packet header (`kind=1 Video`, `kind=2 Cursor`, `kind=3 Audio`)
//! - 9-byte QUIC unidirectional stream header (`session_id u64 LE | lane u8`)
//! - 9-byte QUIC datagram header (`session_id u64 LE | kind u8`)
//! - Compact binary Ack (`[0xA1][stream u8][seq u32 LE][capture_us u64 LE]`)
//! - Control JSON messages (`hello`, `quality`, `input`, `keyframe`, `display`, `clipboard`, `ping`)

use serde::{Deserialize, Serialize};

pub const AIRHAND_ALPN: &[u8] = b"rdev-airhand-v1";

pub const MEDIA_HEADER_LEN: usize = 24;
pub const MEDIA_KIND_VIDEO: u8 = 1;
pub const MEDIA_KIND_CURSOR: u8 = 2;
pub const MEDIA_KIND_AUDIO: u8 = 3;

pub const CODEC_H264: u8 = 0;
pub const CODEC_H265: u8 = 1;
pub const CODEC_AV1: u8 = 2;

pub const QUIC_HEADER_LEN: usize = 9;
pub const LANE_CONTROL: u8 = 0;
pub const LANE_BULK: u8 = 1;
pub const LANE_VIDEO_START: u8 = 2;

pub const DATAGRAM_AUDIO: u8 = 0;
pub const DATAGRAM_CONTROL: u8 = 1;

pub const ACK_MAGIC: u8 = 0xA1;
pub const ACK_PACKET_LEN: usize = 14;

// Fallback WS mux frame types (matching server/internal/module/tunnel/airhand_quic.go)
pub const WS_FRAME_OPEN: u8 = 1;
pub const WS_FRAME_CONTROL_TEXT: u8 = 2;
pub const WS_FRAME_MEDIA_BINARY: u8 = 3;
pub const WS_FRAME_CLOSE: u8 = 4;
pub const WS_FRAME_DATAGRAM_CTRL: u8 = 5;
pub const WS_FRAME_DATAGRAM_AUD: u8 = 6;

pub const CURSOR_FLAG_VISIBLE: u8 = 1 << 0;
pub const CURSOR_FLAG_NEW_SHAPE: u8 = 1 << 1;
pub const CURSOR_FLAG_CACHED_SHAPE: u8 = 1 << 2;
pub const CURSOR_FLAG_IN_FRAME: u8 = 1 << 3;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VideoPacketHeader {
    pub seq: u32,
    pub stream: u8,
    pub keyframe: bool,
    pub codec: u8,
    pub width: u16,
    pub height: u16,
    pub capture_us: u64,
}

impl VideoPacketHeader {
    pub fn encode(&self) -> [u8; MEDIA_HEADER_LEN] {
        let mut h = [0u8; MEDIA_HEADER_LEN];
        h[0] = MEDIA_KIND_VIDEO;
        h[1] = if self.keyframe { 1 } else { 0 };
        h[2] = self.codec;
        h[3] = MEDIA_HEADER_LEN as u8;
        h[4..8].copy_from_slice(&self.seq.to_le_bytes());
        h[8..10].copy_from_slice(&self.width.to_le_bytes());
        h[10..12].copy_from_slice(&self.height.to_le_bytes());
        h[12] = self.stream;
        h[16..24].copy_from_slice(&self.capture_us.to_le_bytes());
        h
    }
}

pub fn encode_video_packet(hdr: &VideoPacketHeader, bitstream: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(MEDIA_HEADER_LEN + bitstream.len());
    out.extend_from_slice(&hdr.encode());
    out.extend_from_slice(bitstream);
    out
}

pub fn encode_audio_packet(seq: u32, start: bool, capture_us: u64, opus: &[u8]) -> Vec<u8> {
    let mut header = [0; MEDIA_HEADER_LEN];
    header[0] = MEDIA_KIND_AUDIO;
    header[1] = u8::from(start);
    header[3] = MEDIA_HEADER_LEN as u8;
    header[4..8].copy_from_slice(&seq.to_le_bytes());
    header[16..24].copy_from_slice(&capture_us.to_le_bytes());
    let mut packet = Vec::with_capacity(header.len() + opus.len());
    packet.extend_from_slice(&header);
    packet.extend_from_slice(opus);
    packet
}

pub fn encode_cursor_packet(
    visible: bool,
    in_frame: bool,
    slot: u8,
    cached: bool,
    shape: Option<(u16, u16, u16, u16, &[u8])>,
) -> Vec<u8> {
    let mut flags = 0u8;
    if visible {
        flags |= CURSOR_FLAG_VISIBLE;
    }
    if in_frame {
        flags |= CURSOR_FLAG_IN_FRAME;
    }
    let extra_len = if let Some((_, _, _, _, rgba)) = shape {
        flags |= CURSOR_FLAG_NEW_SHAPE;
        rgba.len()
    } else if cached {
        flags |= CURSOR_FLAG_CACHED_SHAPE;
        0
    } else {
        0
    };
    let mut out = Vec::with_capacity(MEDIA_HEADER_LEN + extra_len);
    let mut h = [0u8; MEDIA_HEADER_LEN];
    h[0] = MEDIA_KIND_CURSOR;
    h[1] = flags;
    h[2] = slot;
    h[3] = MEDIA_HEADER_LEN as u8;
    if let Some((w, ht, hot_x, hot_y, _)) = shape {
        h[8..10].copy_from_slice(&w.to_le_bytes());
        h[10..12].copy_from_slice(&ht.to_le_bytes());
        h[12..14].copy_from_slice(&hot_x.to_le_bytes());
        h[14..16].copy_from_slice(&hot_y.to_le_bytes());
    }
    out.extend_from_slice(&h);
    if let Some((_, _, _, _, rgba)) = shape {
        out.extend_from_slice(rgba);
    }
    out
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrameAck {
    pub stream: u8,
    pub seq: u32,
    pub capture_us: u64,
}

pub fn decode_frame_ack(buf: &[u8]) -> Option<FrameAck> {
    if buf.len() < ACK_PACKET_LEN || buf[0] != ACK_MAGIC {
        return None;
    }
    let stream = buf[1];
    let seq = u32::from_le_bytes([buf[2], buf[3], buf[4], buf[5]]);
    let capture_us = u64::from_le_bytes([
        buf[6], buf[7], buf[8], buf[9], buf[10], buf[11], buf[12], buf[13],
    ]);
    Some(FrameAck {
        stream,
        seq,
        capture_us,
    })
}

pub fn encode_quic_session_header(session_id: u64, lane: u8) -> [u8; QUIC_HEADER_LEN] {
    let mut b = [0u8; QUIC_HEADER_LEN];
    b[..8].copy_from_slice(&session_id.to_le_bytes());
    b[8] = lane;
    b
}

pub fn encode_ws_mux_frame(frame_type: u8, session_id: u64, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(9 + payload.len());
    out.push(frame_type);
    out.extend_from_slice(&session_id.to_le_bytes());
    out.extend_from_slice(payload);
    out
}

pub fn decode_ws_mux_frame(data: &[u8]) -> Option<(u8, u64, &[u8])> {
    if data.len() < 9 {
        return None;
    }
    let ft = data[0];
    let sid = u64::from_le_bytes([
        data[1], data[2], data[3], data[4], data[5], data[6], data[7], data[8],
    ]);
    Some((ft, sid, &data[9..]))
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct QualitySettings {
    #[serde(default = "default_fps")]
    pub fps: u32,
    #[serde(default = "default_bitrate_kbps")]
    pub bitrate_kbps: u32,
    #[serde(default)]
    pub max_short: u32,
    #[serde(default = "default_true")]
    pub adaptive: bool,
    #[serde(default = "default_codec")]
    pub codec: String,
    #[serde(default)]
    pub draw_cursor: bool,
    #[serde(default)]
    pub video_paused: bool,
}

fn default_fps() -> u32 {
    60
}
fn default_bitrate_kbps() -> u32 {
    8000
}
fn default_true() -> bool {
    true
}
fn default_codec() -> String {
    "h264".to_string()
}

impl Default for QualitySettings {
    fn default() -> Self {
        Self {
            fps: 60,
            bitrate_kbps: 8000,
            max_short: 0,
            adaptive: true,
            codec: "h264".to_string(),
            draw_cursor: false,
            video_paused: false,
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(tag = "type", rename_all = "camelCase")]
pub enum AirhandInputEvent {
    #[serde(rename = "mouseMove")]
    MouseMove {
        x: f64,
        y: f64,
        #[serde(default)]
        stream: u8,
    },
    #[serde(rename = "mouseDelta")]
    MouseDelta { dx: i32, dy: i32 },
    #[serde(rename = "mouseButton")]
    MouseButton { button: String, down: bool },
    #[serde(rename = "wheel")]
    Wheel {
        #[serde(default)]
        dx: f64,
        #[serde(default)]
        dy: f64,
    },
    #[serde(rename = "key")]
    Key {
        #[serde(default)]
        code: String,
        #[serde(default)]
        key: String,
        down: bool,
    },
    #[serde(rename = "text")]
    Text { text: String },
    #[serde(rename = "releaseAll")]
    ReleaseAll,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(tag = "type", rename_all = "camelCase")]
pub enum AirhandClientMsg {
    Hello {
        #[serde(default)]
        codecs: Vec<String>,
        #[serde(default)]
        quality: Option<QualitySettings>,
    },
    Quality {
        #[serde(flatten)]
        quality: QualitySettings,
    },
    Keyframe,
    Audio {
        enabled: bool,
    },
    Display {
        #[serde(default)]
        source: String,
        #[serde(default)]
        index: usize,
    },
    Input {
        events: Vec<AirhandInputEvent>,
    },
    Clipboard {
        action: String,
        #[serde(default)]
        text: String,
    },
    Ping {
        #[serde(default)]
        t: u64,
    },
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn video_header_matches_airhand_v10_layout() {
        let hdr = VideoPacketHeader {
            seq: 42,
            stream: 1,
            keyframe: true,
            codec: CODEC_H264,
            width: 1920,
            height: 1080,
            capture_us: 1_234_567_890,
        };
        let pkt = encode_video_packet(&hdr, &[0, 0, 0, 1, 0x67]);
        assert_eq!(pkt.len(), 29);
        assert_eq!(pkt[0], MEDIA_KIND_VIDEO);
        assert_eq!(pkt[1], 1);
        assert_eq!(pkt[2], CODEC_H264);
        assert_eq!(pkt[3], 24);
        assert_eq!(u32::from_le_bytes(pkt[4..8].try_into().unwrap()), 42);
        assert_eq!(u16::from_le_bytes(pkt[8..10].try_into().unwrap()), 1920);
        assert_eq!(u16::from_le_bytes(pkt[10..12].try_into().unwrap()), 1080);
        assert_eq!(pkt[12], 1);
        assert_eq!(
            u64::from_le_bytes(pkt[16..24].try_into().unwrap()),
            1_234_567_890
        );
        assert_eq!(&pkt[24..], &[0, 0, 0, 1, 0x67]);
    }

    #[test]
    fn ack_roundtrip() {
        let mut raw = [0u8; ACK_PACKET_LEN];
        raw[0] = ACK_MAGIC;
        raw[1] = 2;
        raw[2..6].copy_from_slice(&99u32.to_le_bytes());
        raw[6..14].copy_from_slice(&555_000u64.to_le_bytes());
        let ack = decode_frame_ack(&raw).expect("valid ack");
        assert_eq!(ack.stream, 2);
        assert_eq!(ack.seq, 99);
        assert_eq!(ack.capture_us, 555_000);
    }
}
