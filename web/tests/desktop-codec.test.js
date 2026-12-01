import { describe, expect, it } from "vitest";
import {
  desktopDecoderStatus,
  goDesktopHardwareBackends,
  resolveGoDesktopCodecRequest,
} from "../ui/lib/desktop-media";
import { videoDecoderHardwareAcceleration } from "../ui/lib/desktop-h264";

describe("Go desktop manual encoder & web decoder controls", () => {
  it("resolves format and encoderBackend across auto, hardware, cpu, and mjpeg", () => {
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "auto",
        decoderMode: "auto",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: true,
      }),
    ).toEqual({
      format: "h264",
      encoderBackend: "",
    });
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "auto",
        decoderMode: "auto",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: false,
      }),
    ).toEqual({
      format: "mjpeg",
      encoderBackend: "mjpeg",
    });
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "hardware",
        decoderMode: "auto",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: true,
      }),
    ).toEqual({
      format: "h264",
      encoderBackend: "hardware",
    });
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "cpu",
        decoderMode: "auto",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: true,
      }),
    ).toEqual({
      format: "h264",
      encoderBackend: "cpu",
    });
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "mjpeg",
        decoderMode: "auto",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: true,
      }),
    ).toEqual({
      format: "mjpeg",
      encoderBackend: "mjpeg",
    });
    expect(
      resolveGoDesktopCodecRequest({
        encoderBackend: "hardware",
        decoderMode: "mjpeg",
        videoCodecs: ["h264", "mjpeg"],
        hasVideoDecoder: true,
      }),
    ).toEqual({
      format: "mjpeg",
      encoderBackend: "mjpeg",
    });
  });

  it("maps decoderMode to WebCodecs hardwareAcceleration hints", () => {
    expect(videoDecoderHardwareAcceleration("auto")).toBe("no-preference");
    expect(videoDecoderHardwareAcceleration("webcodecs-hw")).toBe("prefer-hardware");
    expect(videoDecoderHardwareAcceleration("webcodecs-sw")).toBe("prefer-software");
  });

  it("lists hardware encoder backends excluding cpu/software/jpeg", () => {
    expect(goDesktopHardwareBackends(["nvenc", "vaapi", "cpu", "jpeg"])).toEqual([
      "nvenc",
      "vaapi",
    ]);
    expect(goDesktopHardwareBackends(["cpu"])).toEqual([]);
  });

  it("formats decoder status text for h264 and mjpeg modes", () => {
    const t = (k) => k;
    expect(desktopDecoderStatus("h264", "webcodecs-hw", t)).toBe(
      "desktop.decoderWebCodecsHW",
    );
    expect(desktopDecoderStatus("h264", "webcodecs-sw", t)).toBe(
      "desktop.decoderWebCodecsSW",
    );
    expect(desktopDecoderStatus("mjpeg", "auto", t)).toBe("desktop.decoderMJPEG");
  });
});
