// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, expect, it, vi } from "vitest";
const api = vi.hoisted(() => ({ fetchDevices: vi.fn() }));
vi.mock("../ui/lib/api", () => ({ ...api, authURL: path => path, UnauthorizedError: class extends Error {} }));
import { DevicesProvider, useDevices } from "../ui/lib/devices";

afterEach(() => { vi.unstubAllGlobals(); vi.restoreAllMocks(); });

it("refreshes on presence events, coalesces an in-flight change and closes its stream", async () => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  let stream;
  class Events {
    constructor(url) { this.url = url; stream = this; }
    addEventListener(_, fn) { this.change = fn; }
    close = vi.fn();
  }
  vi.stubGlobal("EventSource", Events);
  let resolvePending;
  api.fetchDevices.mockReset().mockResolvedValueOnce([{ id: "first" }])
    .mockImplementationOnce(() => new Promise(resolve => { resolvePending = resolve; }))
    .mockResolvedValue([{ id: "replacement" }]);
  let devices;
  function Consumer() { devices = useDevices().devices; return null; }
  const host = document.createElement("div"); document.body.append(host);
  const root = createRoot(host);
  try {
    await act(async () => root.render(createElement(DevicesProvider, null, createElement(Consumer))));
    expect(devices.map(d => d.id)).toEqual(["first"]);
    expect(stream.url).toBe("/api/clients/events");
    await act(async () => { void stream.change(); });
    await act(async () => { void stream.change(); void stream.change(); });
    expect(api.fetchDevices).toHaveBeenCalledTimes(2);
    await act(async () => resolvePending([]));
    expect(api.fetchDevices).toHaveBeenCalledTimes(3);
    expect(devices.map(d => d.id)).toEqual(["replacement"]);
  } finally {
    await act(async () => root.unmount());
    expect(stream.close).toHaveBeenCalledOnce();
    host.remove(); delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});

it("aborts stalled refreshes, recovers on the next poll, and cancels on unmount", async () => {
  vi.useFakeTimers();
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  vi.stubGlobal('EventSource', undefined);
  const signals=[];
  const stall = signal => new Promise((_,reject)=>{
    signals.push(signal);
    signal.addEventListener('abort',()=>reject(signal.reason),{once:true});
  });
  api.fetchDevices.mockReset().mockImplementationOnce(stall).mockResolvedValueOnce([{id:'recovered'}]).mockImplementation(stall);
  let state;
  function Consumer(){state=useDevices();return null;}
  const root=createRoot(document.createElement('div'));
  try {
    await act(async()=>root.render(createElement(DevicesProvider,null,createElement(Consumer))));
    await act(async()=>vi.advanceTimersByTimeAsync(15000));
    expect(signals[0].aborted).toBe(true);
    expect(state.devices.map(d=>d.id)).toEqual(['recovered']);
    await act(async()=>state.refresh());
    expect(state.devices.map(d=>d.id)).toEqual(['recovered']);
    await act(async()=>root.unmount());
    expect(signals.at(-1).aborted).toBe(true);
  } finally { vi.useRealTimers(); delete globalThis.IS_REACT_ACT_ENVIRONMENT; }
});

it("streams only changed dashboard rows, falls back after silence and resyncs on visibility", async () => {
  vi.useFakeTimers();
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  const streams = [];
  class Events extends EventTarget {
    constructor(url) { super(); this.url = url; streams.push(this); }
    close = vi.fn();
    emit(name, data = []) {
      this.dispatchEvent(new MessageEvent(name, { data: JSON.stringify(data) }));
    }
  }
  vi.stubGlobal("EventSource", Events);
  const first = { id: "a", sessions: 0, forwards: 0, metrics: { ts: 3, cpu: 1 } };
  const second = { id: "b", desktop: { backends: ["cpu"] }, sessions: 0, forwards: 0 };
  api.fetchDevices.mockReset().mockImplementation(async () => structuredClone([first, second]));
  let state;
  function Consumer() { state = useDevices(); return null; }
  const root = createRoot(document.createElement("div"));
  try {
    await act(async () => root.render(createElement(DevicesProvider, { live: true }, createElement(Consumer))));
    const stream = streams[0];
    expect(stream.url).toBe("/api/clients/events?live=1");
    stream.onopen();
    await act(async () => stream.emit("devices"));
    expect(api.fetchDevices).toHaveBeenCalledTimes(1);
    const oldB = state.devices[1];
    const snapshot = state.snapshot;
    await act(async () => stream.emit("metrics", [{ id: "a", metrics: { ts: 4, cpu: 77 }, sessions: 2 }]));
    expect(state.devices[0].metrics.cpu).toBe(77);
    expect(state.devices[0].sessions).toBe(2);
    expect(state.devices[1]).toBe(oldB);
    expect(state.snapshot).toBe(snapshot);
    await act(async () => vi.advanceTimersByTimeAsync(4000));
    expect(api.fetchDevices).toHaveBeenCalledTimes(1);
    await act(async () => vi.advanceTimersByTimeAsync(2000));
    expect(api.fetchDevices).toHaveBeenLastCalledWith(expect.anything(), { live: true });
    expect(state.devices[1]).toBe(oldB);
    let resolve;
    api.fetchDevices.mockImplementationOnce(() => new Promise(r => { resolve = r; }));
    await act(async () => stream.emit("devices"));
    await act(async () => stream.emit("metrics", [{ id: "a", metrics: { ts: 9, cpu: 55 } }]));
    await act(async () => resolve([first, second]));
    expect(state.devices[0].metrics.cpu).toBe(55);
    expect(state.devices[0].sessions).toBe(0);
    const calls = api.fetchDevices.mock.calls.length;
    const hidden = vi.spyOn(document, "hidden", "get").mockReturnValue(true);
    await act(async () => {
      document.dispatchEvent(new Event("visibilitychange"));
      await vi.advanceTimersByTimeAsync(30000);
    });
    expect(stream.close).toHaveBeenCalledOnce();
    expect(api.fetchDevices).toHaveBeenCalledTimes(calls);
    hidden.mockReturnValue(false);
    await act(async () => { document.dispatchEvent(new Event("visibilitychange")); });
    expect(streams).toHaveLength(2);
    await act(async () => {
      streams[1].onopen();
      streams[1].emit("devices");
      stream.emit("metrics", [{ id: "a", metrics: { ts: 11, cpu: 99 } }]);
    });
    expect(state.devices[0].metrics.cpu).toBe(1);
    const initialCalls = api.fetchDevices.mock.calls.length;
    await act(async () => vi.advanceTimersByTimeAsync(2000));
    expect(api.fetchDevices).toHaveBeenCalledTimes(initialCalls);
    await act(async () => vi.advanceTimersByTimeAsync(2000));
    expect(api.fetchDevices).toHaveBeenCalledTimes(initialCalls + 1);
    expect(api.fetchDevices).toHaveBeenLastCalledWith(expect.anything(), { live: true });
    await act(async () => root.render(createElement(DevicesProvider, null, createElement(Consumer))));
    expect(streams[1].close).toHaveBeenCalledOnce();
    expect(streams.at(-1).url).toBe("/api/clients/events");
  } finally {
    await act(async () => root.unmount());
    vi.useRealTimers();
    delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});

it("keeps updating when a proxy rejects live events, then recovers on a new stream", async () => {
  vi.useFakeTimers();
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  let stream;
  class Events extends EventTarget {
    constructor() { super(); stream = this; }
    close = vi.fn();
  }
  vi.stubGlobal("EventSource", Events);
  api.fetchDevices.mockReset().mockResolvedValue([{ id: "legacy" }]);
  const root = createRoot(document.createElement("div"));
  try {
    await act(async () => root.render(createElement(DevicesProvider, { live: true })));
    const old = stream;
    old.readyState = 2;
    await act(async () => old.onerror());
    expect(api.fetchDevices).toHaveBeenLastCalledWith(expect.anything(), { live: true });
    expect(stream).not.toBe(old);
    stream.onopen();
    stream.dispatchEvent(new MessageEvent("metrics", { data: "[]" }));
    await act(async () => vi.advanceTimersByTimeAsync(4000));
    expect(api.fetchDevices).toHaveBeenCalledTimes(1);
  } finally {
    await act(async () => root.unmount());
    vi.useRealTimers();
    delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});
