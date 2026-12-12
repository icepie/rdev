import {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useMemo,
  useState,
  type ReactNode,
} from "react";
import { authURL, fetchDevices, UnauthorizedError, type DeviceInfo } from "./api";
import { mergeDashboardUpdates, reconcileDevices, type DashboardUpdate } from "./device-updates";

interface DevicesCtx {
  devices: DeviceInfo[];
  /** Last full list, for metadata such as versions and region counts. */
  snapshot: DeviceInfo[];
  error: string;
  loading: boolean;
  refresh: () => void;
}

const Ctx = createContext<DevicesCtx>({
  devices: [], snapshot: [], error: "", loading: true, refresh: () => {},
});

export function DevicesProvider({ children, live = false }: { children: ReactNode; live?: boolean }) {
  const [{ devices, snapshot }, setList] = useState<Pick<DevicesCtx, "devices" | "snapshot">>(
    { devices: [], snapshot: [] },
  );
  const [error, setError] = useState("");
  const [loading, setLoading] = useState(true);
  const [tick, setTick] = useState(0);
  const refresh = useCallback(() => {
    setLoading(true);
    setTick(n => n + 1);
  }, []);

  useEffect(() => {
    let cancelled = false;
    let active: AbortController | null = null;
    let dirty = false;
    let connected = false;
    let lastLoaded = 0;
    let lastBatch = 0;
    let openedAt = 0;
    let events: EventSource | null = null;
    // Keep only the newest update per ID if a slower snapshot overlaps SSE.
    let pending = new Map<string, DashboardUpdate>();
    const closeStream = () => {
      events?.close();
      events = null;
      connected = false;
      lastBatch = 0;
      openedAt = 0;
      pending.clear();
    };
    let eventURL = "";
    const connectEvents = () => {
      if (typeof EventSource === "undefined" || document.hidden) return;
      const url = authURL(live ? "/api/clients/events?live=1" : "/api/clients/events");
      if (events && url === eventURL && events.readyState !== 2 /* CLOSED */) return;
      closeStream();
      eventURL = url;
      let stream: EventSource;
      try {
        stream = new EventSource(url);
      } catch {
        // Browsers that disable EventSource still support snapshot polling.
        return;
      }
      events = stream;
      stream.onopen = () => {
        if (events !== stream) return;
        connected = true;
        openedAt = Date.now();
      };
      stream.onerror = () => {
        if (events === stream) {
          connected = false;
          lastBatch = 0;
          if (live && !active && !lastLoaded) void load(true);
        }
      };
      stream.addEventListener("devices", () => {
        if (events !== stream) return;
        pending.clear();
        void load();
      });
      if (!live) return;
      stream.addEventListener("metrics", event => {
        if (events !== stream || document.hidden) return;
        let batch: DashboardUpdate[];
        try {
          batch = JSON.parse(event.data);
          if (!Array.isArray(batch) || !batch.every(d => d && typeof d.id === "string" && "metrics" in d)) return;
        } catch {
          return;
        }
        lastBatch = Date.now();
        if (!batch.length) return;
        const updates = new Map(batch.map(d => [d.id, d]));
        if (active) for (const [id, patch] of updates) pending.set(id, patch);
        setList(previous => {
          const devices = mergeDashboardUpdates(previous.devices, updates);
          return devices === previous.devices ? previous : { ...previous, devices };
        });
      });
    };
    const load = async (pollLive = false) => {
      if (cancelled || document.hidden) return;
      if (active) {
        dirty = true;
        return;
      }
      dirty = false;
      const controller = new AbortController();
      active = controller;
      const timeout = setTimeout(() => controller.abort(new Error("Device list request timed out")), 15000);
      try {
        const list = pollLive
          ? await fetchDevices(controller.signal, { live: true })
          : await fetchDevices(controller.signal);
        if (cancelled || active !== controller) return;
        const patches = pending;
        pending = new Map();
        const next = Array.isArray(list) ? list : [];
        setList(previous => {
          const snapshot = reconcileDevices(previous.devices, next);
          const devices = mergeDashboardUpdates(snapshot, patches);
          return snapshot === previous.snapshot && devices === previous.devices ? previous : { snapshot, devices };
        });
        setError("");
        lastLoaded = Date.now();
        // fetchDevices may have refreshed the authentication token.
        connectEvents();
      } catch (e) {
        if (!cancelled && active === controller && !(e instanceof UnauthorizedError)) {
          lastLoaded = 0;
          setError(e instanceof Error ? e.message : String(e));
        }
      } finally {
        clearTimeout(timeout);
        if (active === controller) {
          active = null;
          pending.clear();
          setLoading(false);
          if (dirty) void load();
        }
      }
    };
    // Live streams start with a devices invalidation, also on reconnect.
    // Let that event trigger the initial snapshot instead of fetching twice.
    const start = () => {
      if (live) connectEvents();
      if (!events) void load(live);
    };
    start();
    // An open legacy stream only sends presence. Require actual metrics
    // heartbeats before suppressing polling and periodically reconcile metadata.
    const timer = setInterval(() => {
      if (document.hidden || active) return;
      const now = Date.now();
      // Allow the first scheduled batch to arrive before treating a
      // presence-only server as legacy.
      const missingBatch = !lastBatch ? now - openedAt >= 3000 : now - lastBatch >= 6000;
      if (live && (!lastLoaded || !connected || missingBatch)) {
        void load(true);
      } else if (!connected || now - lastLoaded >= (live ? 120000 : 15000)) {
        void load();
      }
    }, live ? 2000 : 3000);
    const onVisible = () => {
      if (document.hidden) {
        closeStream();
        active?.abort();
        active = null;
      } else {
        start();
      }
    };
    document.addEventListener("visibilitychange", onVisible);
    return () => {
      cancelled = true;
      active?.abort();
      active = null;
      clearInterval(timer);
      closeStream();
      document.removeEventListener("visibilitychange", onVisible);
    };
  }, [tick, live]);

  const value = useMemo(() => ({ devices, snapshot, error, loading, refresh }),
    [devices, snapshot, error, loading, refresh]);
  return <Ctx.Provider value={value}>{children}</Ctx.Provider>;
}

export function useDevices(): DevicesCtx {
  return useContext(Ctx);
}
