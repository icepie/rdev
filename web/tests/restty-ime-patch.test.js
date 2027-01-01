import { describe, expect, it } from "vitest";
import { JSDOM } from "jsdom";
import {
  RESTTY_IME_SENTINEL,
  installResttyMobileImePatch,
  shouldPatchResttyIme,
} from "../ui/lib/restty-ime-patch";

function setupDom() {
  const dom = new JSDOM("<!doctype html><html><body></body></html>");
  const { window } = dom;
  const { document } = window;
  const canvas = document.createElement("canvas");
  const imeInput = document.createElement("textarea");
  document.body.append(canvas, imeInput);
  return { window, document, canvas, imeInput };
}

describe("Restty mobile/Android IME patch", () => {
  it("activates for Android, iOS, touch tablets (even Desktop UA), and skips pure desktop", () => {
    expect(shouldPatchResttyIme({ userAgent: "Mozilla/5.0 (Linux; Android 15)" })).toBe(true);
    expect(
      shouldPatchResttyIme({
        userAgent: "Mozilla/5.0 (X11; Linux x86_64) Chrome/135.0",
        coarsePointer: true,
      }),
    ).toBe(true);
    expect(
      shouldPatchResttyIme({
        userAgent: "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)",
        coarsePointer: false,
        anyCoarsePointer: true,
        maxTouchPoints: 5,
      }),
    ).toBe(true);
    expect(
      shouldPatchResttyIme({
        userAgent: "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)",
        coarsePointer: false,
        anyCoarsePointer: false,
        maxTouchPoints: 0,
      }),
    ).toBe(false);
  });

  it("handles CJK composition without swallowing the next character when no trailing input fires", async () => {
    const { window, canvas, imeInput } = setupDom();
    const sent = [];
    let clock = 1000;
    const patch = installResttyMobileImePatch({
      canvas,
      imeInput,
      sendData: (d) => sent.push(d),
      now: () => clock,
    });

    // Attach a downstream listener to prove Restty's own listeners are preempted.
    let downstreamFired = 0;
    imeInput.addEventListener("compositionend", () => {
      downstreamFired += 1;
    });

    expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);

    // Android Chrome/Gboard: compositionstart -> update -> compositionend (NO trailing input!)
    imeInput.dispatchEvent(new window.CompositionEvent("compositionstart", { data: "" }));
    imeInput.value = `${RESTTY_IME_SENTINEL}你好`;
    imeInput.dispatchEvent(new window.CompositionEvent("compositionupdate", { data: "你好" }));
    imeInput.dispatchEvent(new window.CompositionEvent("compositionend", { data: "你好" }));

    await Promise.resolve();
    expect(sent).toEqual(["你好"]);
    expect(downstreamFired).toBe(0);
    expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);

    // Next ASCII character typed immediately afterwards MUST NOT be swallowed!
    clock += 120;
    imeInput.value = `${RESTTY_IME_SENTINEL}a`;
    imeInput.dispatchEvent(new window.InputEvent("input", { data: "a", inputType: "insertText" }));
    expect(sent).toEqual(["你好", "a"]);
    expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);

    patch.dispose();
  });

  it("deduplicates trailing input event fired right after compositionend", async () => {
    const { window, canvas, imeInput } = setupDom();
    const sent = [];
    let clock = 2000;
    const patch = installResttyMobileImePatch({
      canvas,
      imeInput,
      sendData: (d) => sent.push(d),
      now: () => clock,
    });

    imeInput.dispatchEvent(new window.CompositionEvent("compositionstart", { data: "" }));
    imeInput.value = `${RESTTY_IME_SENTINEL}世界`;
    imeInput.dispatchEvent(new window.CompositionEvent("compositionend", { data: "世界" }));
    // Trailing input fires 10ms later with the same committed text
    clock += 10;
    imeInput.dispatchEvent(new window.InputEvent("input", { data: "世界", inputType: "insertText" }));

    await Promise.resolve();
    expect(sent).toEqual(["世界"]);
    expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);

    patch.dispose();
  });

  it("sends DEL reliably on repeated Backspace presses using the sentinel", () => {
    const { window, canvas, imeInput } = setupDom();
    const sent = [];
    let clock = 3000;
    const patch = installResttyMobileImePatch({
      canvas,
      imeInput,
      sendData: (d) => sent.push(d),
      now: () => clock,
    });

    // Simulate non-cancelable Android beforeinput + input deleting sentinel
    for (let i = 0; i < 3; i++) {
      clock += 100;
      imeInput.dispatchEvent(
        new window.InputEvent("beforeinput", {
          inputType: "deleteContentBackward",
          cancelable: false,
        }),
      );
      imeInput.value = "";
      imeInput.dispatchEvent(
        new window.InputEvent("input", { inputType: "deleteContentBackward" }),
      );
      expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);
    }
    expect(sent).toEqual(["\x7f", "\x7f", "\x7f"]);

    // Dedupe when both keydown(Backspace) and input(deleteContentBackward) fire together
    clock += 100;
    imeInput.dispatchEvent(new window.KeyboardEvent("keydown", { key: "Backspace", cancelable: true }));
    clock += 5;
    imeInput.value = "";
    imeInput.dispatchEvent(
      new window.InputEvent("input", { inputType: "deleteContentBackward" }),
    );
    expect(sent).toEqual(["\x7f", "\x7f", "\x7f", "\x7f"]);

    patch.dispose();
  });

  it("handles Enter and deduplicates keydown + input line breaks", () => {
    const { window, canvas, imeInput } = setupDom();
    const sent = [];
    let clock = 4000;
    const patch = installResttyMobileImePatch({
      canvas,
      imeInput,
      sendData: (d) => sent.push(d),
      now: () => clock,
    });

    imeInput.dispatchEvent(new window.KeyboardEvent("keydown", { key: "Enter", cancelable: true }));
    clock += 5;
    imeInput.dispatchEvent(new window.InputEvent("input", { inputType: "insertLineBreak" }));
    expect(sent).toEqual(["\r"]);

    clock += 100;
    imeInput.dispatchEvent(new window.InputEvent("input", { inputType: "insertLineBreak" }));
    expect(sent).toEqual(["\r", "\r"]);

    patch.dispose();
  });

  it("focuses imeInput synchronously on canvas click/tap", () => {
    const { window, document, canvas, imeInput } = setupDom();
    const patch = installResttyMobileImePatch({
      canvas,
      imeInput,
      sendData: () => {},
    });

    expect(document.activeElement).not.toBe(imeInput);
    canvas.dispatchEvent(new window.MouseEvent("click", { bubbles: true }));
    expect(document.activeElement).toBe(imeInput);
    expect(imeInput.value).toBe(RESTTY_IME_SENTINEL);

    patch.dispose();
  });
});
