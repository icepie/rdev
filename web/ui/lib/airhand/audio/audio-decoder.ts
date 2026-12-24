// 一个会话的声音解码（在 Worker 里，见 console-worker.ts）：WebCodecs 或 libopus 解码，PCM 经主线程给的端口
// 直接交给音频线程（AudioWorklet，见 audio.ts、audio-worklet.ts），不经过主线程。
import type { PlayerMessage } from "./audio-worklet";
import { AUDIO_CHANNELS, AUDIO_FRAME, AUDIO_RATE } from "../media";
import { OpusStream } from "./opus";

const OPUS: AudioDecoderConfig = { codec: "opus", sampleRate: AUDIO_RATE, numberOfChannels: AUDIO_CHANNELS };

interface Packet {
  start: boolean;
  hostUs: number;
  data: Uint8Array;
}

export class AudioStream {
  /** 音频线程的端口；null = 不播放（收到的包丢掉） */
  private port: MessagePort | null = null;
  /** 音画同步：让声音额外缓冲（换了端口也要带过去） */
  private extraMs = 0;
  private readonly decoder = new OpusStream<Packet>({
    maxQueue: 25,
    unsupported: () => this.post({ type: "unsupported" }),
    native: async (next, fail) => {
      if (typeof AudioDecoder === "undefined" || typeof EncodedAudioChunk === "undefined"
        || !(await AudioDecoder.isConfigSupported(OPUS)).supported) return null;
      const decoder = new AudioDecoder({
        output: (d) => {
          try {
            const planes: Float32Array[] = [];
            for (let c = 0; c < Math.min(d.numberOfChannels, AUDIO_CHANNELS); c++) {
              const p = new Float32Array(d.numberOfFrames);
              d.copyTo(p, { planeIndex: c, format: "f32-planar" });
              planes.push(p);
            }
            // 复制成功才取走输入包。不能用浏览器推算的时间戳，跳过静音段之后就对不上了。
            const packet = next();
            if (packet) this.pcm(packet, planes);
          } catch (e) {
            fail(e);
          } finally {
            d.close();
          }
        },
        error: fail,
      });
      const close = () => { if (decoder.state !== "closed") decoder.close(); };
      try {
        decoder.configure(OPUS);
      } catch (e) {
        close();
        throw e;
      }
      return {
        push: ({ hostUs, data }) => decoder.decode(new EncodedAudioChunk({ type: "key", timestamp: hostUs, data })),
        close,
      };
    },
    wasm: async (opus) => {
      const decoder = await opus.createDecoder({ sampleRate: AUDIO_RATE, channels: AUDIO_CHANNELS, maxFrameSize: AUDIO_FRAME });
      return {
        push: (packet) => {
          let pcm: Float32Array;
          try {
            pcm = decoder.decodeFloat(packet.data);
          } catch (e) {
            // 坏包或超长包只丢这一包，不影响后面的声音。
            if (opus.isOpusError(e) && (e.codeName === "InvalidPacket" || e.codeName === "BufferTooSmall")) return;
            throw e;
          }
          if (pcm.length !== AUDIO_FRAME * AUDIO_CHANNELS) return;
          // libopus 输出左右交错的采样，音频线程需要每个声道一个可转移的数组。
          const left = new Float32Array(AUDIO_FRAME);
          const right = new Float32Array(AUDIO_FRAME);
          for (let i = 0; i < AUDIO_FRAME; i++) {
            left[i] = pcm[2 * i];
            right[i] = pcm[2 * i + 1];
          }
          this.pcm(packet, [left, right]);
        },
        close: () => decoder.free(),
      };
    },
  });

  /** 开始 / 停止播放（主线程打开、关闭了这个会话的声音输出） */
  setPort(port: MessagePort | null) {
    this.port?.close();
    this.port = port;
    if (port) this.decoder.start();
    else this.decoder.stop();
    if (this.extraMs > 0) this.post({ type: "extra", ms: this.extraMs });
  }

  setExtraDelay(ms: number) {
    this.extraMs = ms;
    this.post({ type: "extra", ms });
  }

  /** 新的会话流：解码器与缓冲都从头开始 */
  reset() {
    if (this.port) this.decoder.start();
    this.post({ type: "reset" });
  }

  push(start: boolean, hostUs: number, data: Uint8Array) {
    if (this.port && data.length) this.decoder.push({ start, hostUs, data });
  }

  private post(m: PlayerMessage, transfer: Transferable[] = []) {
    this.port?.postMessage(m, transfer);
  }

  private pcm(packet: Packet, planes: Float32Array[]) {
    // WebCodecs 有时会丢掉开头的编码器前瞻（首包变短）；libopus 输出完整的一包，不修正。
    const skipped = Math.max(0, AUDIO_FRAME - planes[0].length);
    const hostUs = packet.hostUs + (skipped / AUDIO_RATE) * 1e6;
    this.post({ type: "pcm", planes, start: packet.start, hostUs }, planes.map((p) => p.buffer));
  }
}
