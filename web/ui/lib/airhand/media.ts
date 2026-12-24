// Airhand v10 binary media packet & Ack wire helpers.
// Byte-for-byte compatible with `client-rs/src/airhand/proto.rs` and `sqlpxc/airhand`.

export const AIRHAND_HEADER_LEN = 24;
export const AIRHAND_KIND_VIDEO = 1;
export const AIRHAND_KIND_CURSOR = 2;
export const AIRHAND_KIND_AUDIO = 3;
export const AUDIO_RATE = 48000;
export const AUDIO_CHANNELS = 2;
export const AUDIO_FRAME = 960;

export const AIRHAND_ACK_MAGIC = 0xa1;
export const AIRHAND_ACK_LEN = 14;

export type AirhandCodec = 'h264' | 'h265' | 'av1';

const CODEC_TABLE: AirhandCodec[] = ['h264', 'h265', 'av1'];

export interface AirhandVideoHeader {
  seq: number;
  stream: number;
  keyframe: boolean;
  codec: AirhandCodec;
  width: number;
  height: number;
  captureUs: number;
}

export interface AirhandCursorHeader {
  visible: boolean;
  inFrame: boolean;
  slot: number;
  cached: boolean;
  shape: { width: number; height: number; hotX: number; hotY: number } | null;
}

export function airhandHeaderLen(dv: DataView): number {
  if (dv.byteLength < AIRHAND_HEADER_LEN) return 0;
  const n = dv.getUint8(3);
  return n >= AIRHAND_HEADER_LEN && n <= dv.byteLength ? n : 0;
}

export function airhandPacketKind(dv: DataView): number {
  return airhandHeaderLen(dv) === 0 ? 0 : dv.getUint8(0);
}

export function airhandPayload(pkt: Uint8Array, dv: DataView): Uint8Array {
  const off = airhandHeaderLen(dv);
  return off === 0 ? new Uint8Array(0) : pkt.subarray(off);
}

export function parseAirhandVideoHeader(dv: DataView): AirhandVideoHeader | null {
  if (airhandPacketKind(dv) !== AIRHAND_KIND_VIDEO) return null;
  const codec = CODEC_TABLE[dv.getUint8(2)];
  if (!codec) return null;
  return {
    seq: dv.getUint32(4, true),
    stream: dv.getUint8(12),
    keyframe: (dv.getUint8(1) & 1) !== 0,
    codec,
    width: dv.getUint16(8, true),
    height: dv.getUint16(10, true),
    captureUs: Number(dv.getBigUint64(16, true)),
  };
}

export function parseAirhandAudioHeader(dv: DataView) {
  if (airhandPacketKind(dv) !== AIRHAND_KIND_AUDIO) return null;
  return {
    seq: dv.getUint32(4, true),
    start: (dv.getUint8(1) & 1) !== 0,
    captureUs: Number(dv.getBigUint64(16, true)),
  };
}

export function parseAirhandCursorHeader(dv: DataView): AirhandCursorHeader | null {
  if (airhandPacketKind(dv) !== AIRHAND_KIND_CURSOR) return null;
  const flags = dv.getUint8(1);
  return {
    visible: (flags & 1) !== 0,
    inFrame: (flags & 8) !== 0,
    slot: dv.getUint8(2),
    cached: (flags & 4) !== 0,
    shape:
      (flags & 2) !== 0
        ? {
            width: dv.getUint16(8, true),
            height: dv.getUint16(10, true),
            hotX: dv.getUint16(12, true),
            hotY: dv.getUint16(14, true),
          }
        : null,
  };
}

export function encodeAirhandAck(stream: number, seq: number, captureUs: number): Uint8Array {
  const buf = new Uint8Array(AIRHAND_ACK_LEN);
  const dv = new DataView(buf.buffer);
  dv.setUint8(0, AIRHAND_ACK_MAGIC);
  dv.setUint8(1, stream & 0xff);
  dv.setUint32(2, seq >>> 0, true);
  dv.setBigUint64(6, BigInt(Math.max(0, Math.trunc(captureUs))), true);
  return buf;
}

export function supportsWebCodecs(): boolean {
  return (
    typeof window !== 'undefined' &&
    typeof (window as unknown as { VideoDecoder?: unknown }).VideoDecoder === 'function' &&
    typeof (window as unknown as { EncodedVideoChunk?: unknown }).EncodedVideoChunk === 'function'
  );
}

/**
 * Split an Annex-B H.264 bitstream (`00 00 01` or `00 00 00 01` start codes) into raw NAL units.
 */
export function splitAnnexBNals(annexB: Uint8Array): Uint8Array[] {
  const nals: Uint8Array[] = [];
  let i = 0;
  const len = annexB.length;
  const findStart = (from: number): { pos: number; scLen: number } | null => {
    for (let j = from; j + 2 < len; j++) {
      if (annexB[j] === 0 && annexB[j + 1] === 0) {
        if (annexB[j + 2] === 1) return { pos: j, scLen: 3 };
        if (j + 3 < len && annexB[j + 2] === 0 && annexB[j + 3] === 1) return { pos: j, scLen: 4 };
      }
    }
    return null;
  };
  let cur = findStart(0);
  while (cur) {
    const start = cur.pos + cur.scLen;
    const next = findStart(start);
    const end = next ? next.pos : len;
    if (end > start) {
      nals.push(annexB.subarray(start, end));
    }
    i = end;
    cur = next;
  }
  void i;
  return nals;
}

/**
 * Build an ISO/IEC 14496-15 `avcC` decoder configuration record from SPS (NAL 7) and PPS (NAL 8).
 */
export function buildAvcCFromAnnexB(annexB: Uint8Array): { avcC: Uint8Array; codec: string } | null {
  const nals = splitAnnexBNals(annexB);
  const sps = nals.find((n) => n.length >= 4 && (n[0] & 0x1f) === 7);
  const pps = nals.find((n) => n.length >= 1 && (n[0] & 0x1f) === 8);
  if (!sps || !pps) return null;

  const p = sps[1].toString(16).padStart(2, '0');
  const c = sps[2].toString(16).padStart(2, '0');
  const l = sps[3].toString(16).padStart(2, '0');
  const codec = `avc1.${p}${c}${l}`;

  const out = new Uint8Array(11 + sps.length + pps.length);
  let o = 0;
  out[o++] = 1; // configurationVersion
  out[o++] = sps[1]; // AVCProfileIndication
  out[o++] = sps[2]; // profile_compatibility
  out[o++] = sps[3]; // AVCLevelIndication
  out[o++] = 0xff; // 6 bits reserved + lengthSizeMinusOne = 3 (4-byte length prefix)
  out[o++] = 0xe1; // 3 bits reserved + numOfSequenceParameterSets = 1
  out[o++] = (sps.length >> 8) & 0xff;
  out[o++] = sps.length & 0xff;
  out.set(sps, o);
  o += sps.length;
  out[o++] = 1; // numOfPictureParameterSets = 1
  out[o++] = (pps.length >> 8) & 0xff;
  out[o++] = pps.length & 0xff;
  out.set(pps, o);
  return { avcC: out, codec };
}

/**
 * Convert an Annex-B H.264 frame into AVCC 4-byte length-prefixed format for WebCodecs `VideoDecoder`.
 */
export function annexBToAvcc(annexB: Uint8Array): Uint8Array {
  const nals = splitAnnexBNals(annexB);
  let total = 0;
  for (const n of nals) total += 4 + n.length;
  const out = new Uint8Array(total);
  const dv = new DataView(out.buffer);
  let o = 0;
  for (const n of nals) {
    dv.setUint32(o, n.length, false);
    o += 4;
    out.set(n, o);
    o += n.length;
  }
  return out;
}

/**
 * Extract the H.264 codec string (e.g. `avc1.42e01f`) from an Annex-B bitstream's SPS NAL unit.
 * Falls back to Baseline/Constrained Baseline Level 4.1 (`avc1.42e029`) when SPS is not found.
 */
export function extractH264CodecString(annexB: Uint8Array): string {
  const parsed = buildAvcCFromAnnexB(annexB);
  if (parsed) return parsed.codec;
  for (let i = 0; i + 7 < annexB.length; i++) {
    let nalStart = -1;
    if (annexB[i] === 0 && annexB[i + 1] === 0 && annexB[i + 2] === 1) {
      nalStart = i + 3;
    } else if (
      annexB[i] === 0 &&
      annexB[i + 1] === 0 &&
      annexB[i + 2] === 0 &&
      annexB[i + 3] === 1
    ) {
      nalStart = i + 4;
    }
    if (nalStart > 0 && nalStart + 3 < annexB.length) {
      const nalType = annexB[nalStart] & 0x1f;
      if (nalType === 7) {
        const p = annexB[nalStart + 1].toString(16).padStart(2, '0');
        const c = annexB[nalStart + 2].toString(16).padStart(2, '0');
        const l = annexB[nalStart + 3].toString(16).padStart(2, '0');
        return `avc1.${p}${c}${l}`;
      }
    }
  }
  return 'avc1.42e029';
}
