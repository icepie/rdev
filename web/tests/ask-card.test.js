// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { expect, it, vi } from "vitest";
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
import { AskCard } from "../ui/components/agent/ask-card";

it.each([["click", false], ["Enter", false], ["click", true], ["Enter", true]])("submits text with %s (options=%s) without treating IME confirmation as submission", async (method, hasOptions) => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  const host = document.createElement("div");
  document.body.append(host);
  const root = createRoot(host);
  const onAnswer = vi.fn();
  try {
    await act(async () => root.render(createElement(AskCard, {
      item: { kind: "ask", id: "question", question: "Which path?", options: hasOptions ? [{ label: "Preset" }] : [], answer: null },
      onAnswer, t: key => key,
    })));
    const submit = [...host.querySelectorAll("button")].find(button => button.textContent === "agent.askSubmit");
    expect(submit.disabled).toBe(true);
    if (hasOptions) {
      await act(async () => [...host.querySelectorAll("button")].find(button => button.textContent === "agent.askOther").click());
    }
    const input = host.querySelector("textarea");
    const edit = value => act(async () => {
      Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, "value").set.call(input, value);
      input.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await edit("   ");
    expect(submit.disabled).toBe(true);
    await edit("  /项目  ");
    expect(submit.disabled).toBe(false);
    for (const flags of [{ isComposing: true }, { keyCode: 229 }, { shiftKey: true }]) {
      await act(async () => input.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter", bubbles: true, ...flags })));
    }
    expect(onAnswer).not.toHaveBeenCalled();
    await act(async () => method === "click" ? submit.click() : input.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter", bubbles: true })));
    expect(onAnswer).toHaveBeenCalledExactlyOnceWith("question", "/项目");
  } finally {
    await act(async () => root.unmount());
    host.remove();
    delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});

it("keeps option identity separate from labels and focuses Other only after selection", async () => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  const host = document.createElement("div");
  document.body.append(host);
  const root = createRoot(host);
  const onAnswer = vi.fn();
  try {
    await act(async () => root.render(createElement(AskCard, {
      item: { kind: "ask", id: "question", question: "Choose", options: [{ label: "__other__" }, { label: "__other__" }], answer: null },
      onAnswer, t: key => key,
    })));
    const options = host.querySelectorAll('[role="radiogroup"] button');
    const submit = [...host.querySelectorAll("button")].find(button => button.textContent === "agent.askSubmit");
    expect(host.querySelector("textarea")).toBeNull();
    await act(async () => options[1].click());
    expect(options[0].getAttribute("role")).toBe("radio");
    expect(options[0].getAttribute("aria-checked")).toBe("false");
    expect(options[1].getAttribute("aria-checked")).toBe("true");
    expect(host.querySelector("textarea")).toBeNull();
    await act(async () => submit.click());
    expect(onAnswer).toHaveBeenCalledExactlyOnceWith("question", "__other__");
    await act(async () => options[2].click());
    const input = host.querySelector("textarea");
    expect(document.activeElement).toBe(input);
    expect(submit.disabled).toBe(true);
    for (const flags of [{ ctrlKey: true }, { metaKey: true }, { altKey: true }, { keyCode: 229 }]) {
      await act(async () => options[2].dispatchEvent(new KeyboardEvent("keydown", { key: "1", bubbles: true, ...flags })));
      expect(options[2].getAttribute("aria-checked")).toBe("true");
    }
    await act(async () => options[2].dispatchEvent(new KeyboardEvent("keydown", { key: "1", bubbles: true })));
    expect(options[0].getAttribute("aria-checked")).toBe("true");
    expect(host.querySelector("textarea")).toBeNull();
  } finally {
    await act(async () => root.unmount());
    host.remove();
    delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});
