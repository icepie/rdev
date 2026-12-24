//! Low-latency H.264 screen-content encoder for Airhand protocol using Cisco OpenH264.
//!
//! Features:
//! - Even-dimension alignment & optional `max_short` downscaling
//! - Fast RGB -> I420 (YUV 4:2:0) conversion
//! - Dynamic bitrate & forced IDR keyframe support
//! - Zero B-frames, real-time low-latency rate control

use anyhow::{Context, Result};
use image::{imageops, RgbImage};
use openh264::encoder::{BitRate, Encoder, EncoderConfig, FrameRate, FrameType, UsageType};
use openh264::formats::YUVBuffer;

pub struct EncodedVideoFrame {
    pub data: Vec<u8>,
    pub keyframe: bool,
    pub width: u16,
    pub height: u16,
}

pub struct AirhandH264Encoder {
    encoder: Option<Encoder>,
    width: usize,
    height: usize,
    bitrate_kbps: u32,
    fps: u32,
    yuv_buf: Vec<u8>,
}

impl AirhandH264Encoder {
    pub fn new(bitrate_kbps: u32, fps: u32) -> Self {
        Self {
            encoder: None,
            width: 0,
            height: 0,
            bitrate_kbps: bitrate_kbps.clamp(600, 50_000),
            fps: fps.clamp(10, 120),
            yuv_buf: Vec::new(),
        }
    }

    pub fn update_params(&mut self, bitrate_kbps: u32, fps: u32) {
        let next_br = bitrate_kbps.clamp(600, 50_000);
        let next_fps = fps.clamp(10, 120);
        // Reconfigure encoder if bitrate changed significantly (>15%) or FPS changed.
        let br_diff = (next_br as i64 - self.bitrate_kbps as i64).abs();
        if br_diff * 100 > (self.bitrate_kbps as i64).max(1) * 15 || next_fps != self.fps {
            self.bitrate_kbps = next_br;
            self.fps = next_fps;
            self.encoder = None;
        }
    }

    pub fn encode_rgb(
        &mut self,
        rgb: &RgbImage,
        max_short: u32,
        force_keyframe: bool,
    ) -> Result<EncodedVideoFrame> {
        let (target_w, target_h) = compute_even_dimensions(rgb.width(), rgb.height(), max_short);
        let scaled_owned;
        let src: &RgbImage = if target_w != rgb.width() || target_h != rgb.height() {
            scaled_owned =
                imageops::resize(rgb, target_w, target_h, imageops::FilterType::Triangle);
            &scaled_owned
        } else {
            rgb
        };

        let w = src.width() as usize;
        let h = src.height() as usize;

        if self.encoder.is_none() || self.width != w || self.height != h {
            let cfg = EncoderConfig::new()
                .usage_type(UsageType::ScreenContentRealTime)
                .bitrate(BitRate::from_bps(self.bitrate_kbps * 1000))
                .max_frame_rate(FrameRate::from_hz(self.fps as f32))
                .skip_frames(false);
            let enc = Encoder::with_api_config(openh264::OpenH264API::from_source(), cfg)
                .context("init OpenH264 encoder")?;
            self.encoder = Some(enc);
            self.width = w;
            self.height = h;
        }

        let yuv_len = w * h * 3 / 2;
        if self.yuv_buf.len() != yuv_len {
            self.yuv_buf.resize(yuv_len, 0);
        }
        rgb_to_i420(src.as_raw(), w, h, &mut self.yuv_buf);
        let yuv = YUVBuffer::from_vec(self.yuv_buf.clone(), w, h);

        let enc = self.encoder.as_mut().unwrap();
        if force_keyframe {
            enc.force_intra_frame();
        }
        let bitstream = enc.encode(&yuv).context("OpenH264 encode frame")?;
        let keyframe = matches!(bitstream.frame_type(), FrameType::IDR | FrameType::I);
        let data = bitstream.to_vec();
        Ok(EncodedVideoFrame {
            data,
            keyframe,
            width: w as u16,
            height: h as u16,
        })
    }
}

pub fn compute_even_dimensions(src_w: u32, src_h: u32, max_short: u32) -> (u32, u32) {
    let mut w = src_w.max(64);
    let mut h = src_h.max(64);
    if max_short >= 240 {
        let short = w.min(h);
        if short > max_short {
            let scale = (max_short as f64) / (short as f64);
            w = ((w as f64) * scale).round() as u32;
            h = ((h as f64) * scale).round() as u32;
        }
    }
    // Clamp to OpenH264 Level 5.2 practical bounds and align to even numbers.
    if w > 3840 || h > 2160 {
        let scale = (3840.0 / w as f64).min(2160.0 / h as f64);
        w = ((w as f64) * scale).round() as u32;
        h = ((h as f64) * scale).round() as u32;
    }
    w = (w & !1).max(64);
    h = (h & !1).max(64);
    (w, h)
}

/// Fast BT.601 RGB24 -> I420 (planar YUV 4:2:0) integer conversion.
fn rgb_to_i420(rgb: &[u8], w: usize, h: usize, out: &mut [u8]) {
    let y_size = w * h;
    let uv_w = w / 2;
    let uv_size = uv_w * (h / 2);
    let (y_plane, uv_planes) = out.split_at_mut(y_size);
    let (u_plane, v_plane) = uv_planes.split_at_mut(uv_size);

    for row in 0..h {
        let row_rgb = &rgb[row * w * 3..(row + 1) * w * 3];
        let row_y = &mut y_plane[row * w..(row + 1) * w];
        for (col, y_out) in row_y.iter_mut().enumerate().take(w) {
            let i = col * 3;
            let r = row_rgb[i] as i32;
            let g = row_rgb[i + 1] as i32;
            let b = row_rgb[i + 2] as i32;
            *y_out = (((66 * r + 129 * g + 25 * b + 128) >> 8) + 16).clamp(0, 255) as u8;
        }
    }

    for row in (0..h).step_by(2) {
        let r0 = &rgb[row * w * 3..(row + 1) * w * 3];
        let r1 = &rgb[(row + 1) * w * 3..(row + 2) * w * 3];
        let uv_row = row / 2;
        for col in (0..w).step_by(2) {
            let i0 = col * 3;
            let i1 = (col + 1) * 3;
            let r = (r0[i0] as i32 + r0[i1] as i32 + r1[i0] as i32 + r1[i1] as i32) >> 2;
            let g = (r0[i0 + 1] as i32 + r0[i1 + 1] as i32 + r1[i0 + 1] as i32 + r1[i1 + 1] as i32)
                >> 2;
            let b = (r0[i0 + 2] as i32 + r0[i1 + 2] as i32 + r1[i0 + 2] as i32 + r1[i1 + 2] as i32)
                >> 2;
            let idx = uv_row * uv_w + (col / 2);
            u_plane[idx] = (((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128).clamp(0, 255) as u8;
            v_plane[idx] = (((112 * r - 94 * g - 18 * b + 128) >> 8) + 128).clamp(0, 255) as u8;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_synthetic_rgb_to_annexb_h264() {
        let mut img = RgbImage::new(320, 240);
        for (x, y, p) in img.enumerate_pixels_mut() {
            *p = image::Rgb([(x % 256) as u8, (y % 256) as u8, 128]);
        }
        let mut enc = AirhandH264Encoder::new(2000, 30);
        let frame = enc.encode_rgb(&img, 0, true).expect("encode keyframe");
        assert!(frame.keyframe);
        assert_eq!((frame.width, frame.height), (320, 240));
        assert!(frame.data.len() > 16);
        // Annex-B start code
        assert_eq!(&frame.data[..4], &[0, 0, 0, 1]);
    }
}
