// 控制台 Worker 里的单向 Opus 流（播放 / 麦克风各一条）。在实际使用 WebCodecs 的线程上探测，
// 不能用时才加载 libopus。模块和编译好的 WASM 由 Worker 共享，编解码器的状态按会话、方向分开。
export interface OpusBackend<T> {
  push(frame: T): void;
  close(): void;
}

interface Options<T> {
  /** 返回 null = WebCodecs 不支持。每个 20 ms 的输出取走一个输入；旧流的回调取不到。 */
  native(next: () => T | undefined, fail: (e: unknown) => void): Promise<OpusBackend<T> | null>;
  wasm(opus: typeof import("libopus-wasm")): Promise<OpusBackend<T>>;
  /** 两种方式都用不了 */
  unsupported(): void;
  maxQueue: number;
}

/** 等待探测、下载或编译时最多保留最近 100 ms，不能把积压带进实时播放 / 转发 */
const WARMUP_FRAMES = 5;

export class OpusStream<T> {
  private readonly options: Options<T>;
  private backend: OpusBackend<T> | null = null;
  /** 等待初始化或已交给 WebCodecs 还没输出的帧。换流时换数组，让旧的异步结果失效。 */
  private queue: T[] | null = null;
  private native = false;

  constructor(options: Options<T>) {
    this.options = options;
  }

  start() {
    this.stop();
    const queue: T[] = [];
    this.queue = queue;
    void this.openNative(queue);
  }

  stop() {
    if (this.queue) this.queue.length = 0;
    this.queue = null;
    this.backend?.close();
    this.backend = null;
  }

  push(frame: T) {
    const q = this.queue;
    if (!q) return;
    if (!this.backend) {
      if (q.length >= WARMUP_FRAMES) q.shift();
      q.push(frame);
      return;
    }
    if (this.native) {
      if (q.length >= this.options.maxQueue) {
        this.start(); // WebCodecs 跟不上，丢掉积压重来
        return;
      }
      q.push(frame);
    }
    try {
      this.backend.push(frame);
    } catch (e) {
      if (this.native) void this.fallback(q, e);
      else this.failed(q, e);
    }
  }

  private async openNative(q: T[]) {
    try {
      const backend = await this.options.native(
        () => this.queue === q ? q.shift() : undefined,
        (e) => void this.fallback(q, e),
      );
      if (this.queue !== q) {
        backend?.close();
        return;
      }
      if (!backend) {
        void this.fallback(q);
        return;
      }
      this.backend = backend;
      this.native = true;
      for (const frame of [...q]) backend.push(frame);
    } catch (e) {
      void this.fallback(q, e);
    }
  }

  private async fallback(previous: T[], error?: unknown) {
    if (this.queue !== previous) return;
    if (error) console.warn("WebCodecs Opus failed, trying libopus", error);
    // 也接住 configure 成功、首包才异步报错的情况。已输出的帧不重复处理。
    const q = previous.slice(-WARMUP_FRAMES);
    this.stop();
    this.queue = q;
    this.native = false;
    try {
      const opus = await import("libopus-wasm");
      if (this.queue !== q) return;
      const backend = await this.options.wasm(opus);
      if (this.queue !== q) {
        backend.close();
        return;
      }
      this.backend = backend;
      for (const frame of q.splice(0)) backend.push(frame);
    } catch (e) {
      this.failed(q, e);
    }
  }

  private failed(q: T[], error: unknown) {
    if (this.queue !== q) return;
    console.warn("libopus failed", error);
    this.stop();
    this.options.unsupported();
  }
}
