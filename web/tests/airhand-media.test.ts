import { describe, expect, it } from 'vitest';
import {
  AIRHAND_ACK_LEN,
  AIRHAND_ACK_MAGIC,
  AIRHAND_HEADER_LEN,
  AIRHAND_KIND_CURSOR,
  AIRHAND_KIND_AUDIO,
  AIRHAND_KIND_VIDEO,
  airhandPacketKind,
  airhandPayload,
  encodeAirhandAck,
  extractH264CodecString,
  parseAirhandCursorHeader,
  parseAirhandAudioHeader,
  parseAirhandVideoHeader,
} from '../ui/lib/airhand/media';

describe('Airhand binary media protocol parity', () => {
  it('parses 24-byte LE video packet matching client-rs/src/airhand/proto.rs', () => {
    const pkt = new Uint8Array(AIRHAND_HEADER_LEN + 5);
    const dv = new DataView(pkt.buffer);
    dv.setUint8(0, AIRHAND_KIND_VIDEO);
    dv.setUint8(1, 1); // keyframe
    dv.setUint8(2, 0); // h264
    dv.setUint8(3, AIRHAND_HEADER_LEN);
    dv.setUint32(4, 42, true);
    dv.setUint16(8, 1920, true);
    dv.setUint16(10, 1080, true);
    dv.setUint8(12, 1); // stream 1
    dv.setBigUint64(16, 1234567890n, true);
    pkt.set([0, 0, 0, 1, 0x67], AIRHAND_HEADER_LEN);

    expect(airhandPacketKind(dv)).toBe(AIRHAND_KIND_VIDEO);
    const hdr = parseAirhandVideoHeader(dv);
    expect(hdr).toEqual({
      seq: 42,
      stream: 1,
      keyframe: true,
      codec: 'h264',
      width: 1920,
      height: 1080,
      captureUs: 1234567890,
    });
    expect(Array.from(airhandPayload(pkt, dv))).toEqual([0, 0, 0, 1, 0x67]);
  });

  it('parses an Opus audio packet with sequence, start flag and capture time', () => {
    const pkt = new Uint8Array(AIRHAND_HEADER_LEN + 3);
    const dv = new DataView(pkt.buffer);
    dv.setUint8(0, AIRHAND_KIND_AUDIO);
    dv.setUint8(1, 1);
    dv.setUint8(3, AIRHAND_HEADER_LEN);
    dv.setUint32(4, 72, true);
    dv.setBigUint64(16, 123456n, true);
    pkt.set([0xFC, 0x01, 0x02], AIRHAND_HEADER_LEN);
    expect(parseAirhandAudioHeader(dv)).toEqual({ seq: 72, start: true, captureUs: 123456 });
    expect(Array.from(airhandPayload(pkt, dv))).toEqual([0xFC, 0x01, 0x02]);
  });

  it('parses 24-byte cursor packet with shape & hotspot', () => {
    const pkt = new Uint8Array(AIRHAND_HEADER_LEN + 8);
    const dv = new DataView(pkt.buffer);
    dv.setUint8(0, AIRHAND_KIND_CURSOR);
    dv.setUint8(1, 1 | 2); // visible + new shape
    dv.setUint8(2, 5); // slot 5
    dv.setUint8(3, AIRHAND_HEADER_LEN);
    dv.setUint16(8, 2, true);
    dv.setUint16(10, 1, true);
    dv.setUint16(12, 1, true);
    dv.setUint16(14, 0, true);

    const ch = parseAirhandCursorHeader(dv);
    expect(ch).toEqual({
      visible: true,
      inFrame: false,
      slot: 5,
      cached: false,
      shape: { width: 2, height: 1, hotX: 1, hotY: 0 },
    });
  });

  it('encodes 14-byte compact Ack matching Rust decode_frame_ack', () => {
    const ack = encodeAirhandAck(2, 99, 555000);
    expect(ack.byteLength).toBe(AIRHAND_ACK_LEN);
    const dv = new DataView(ack.buffer);
    expect(dv.getUint8(0)).toBe(AIRHAND_ACK_MAGIC);
    expect(dv.getUint8(1)).toBe(2);
    expect(dv.getUint32(2, true)).toBe(99);
    expect(dv.getBigUint64(6, true)).toBe(555000n);
  });

  it('extracts H.264 codec string from Annex-B SPS NAL', () => {
    const annexB = new Uint8Array([0, 0, 0, 1, 0x67, 0x42, 0xc0, 0x28, 0xda]);
    expect(extractH264CodecString(annexB)).toBe('avc1.42c028');
  });
});
