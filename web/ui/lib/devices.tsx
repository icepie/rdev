import {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useMemo,
  useRef,
  useState,
  type ReactNode,
} from "react";
import { authURL, fetchDevices, UnauthorizedError, type DeviceInfo } from "./api";

interface DevicesCtx {
  devices: DeviceInfo[];
  error: string;
  loading: boolean;
  refresh: () => void;
  poll: (live?: boolean) => void;
}

const Ctx = createContext<DevicesCtx>({ devices: [], error: "", loading: true, refresh: () => {}, poll: () => {} });

export function DevicesProvider({ children }: { children: ReactNode }) {
  const [devices, setDevices] = useState<DeviceInfo[]>([]);
  const [error, setError] = useState("");
  const [loading, setLoading] = useState(true);
  const [tick, setTick] = useState(0);
  const loadRef = useRef<((live?: boolean) => void) | null>(null);

  const refresh = useCallback(() => {
    setLoading(true);
    setTick((n) => n + 1);
  }, []);

  const poll = useCallback((live = false) => {
    loadRef.current?.(live);
  }, []);

  useEffect(() => {
    let cancelled = false;
    let inFlight = false;
    let dirty = false;
    let dirtyLive = false;
    let streamConnected = false;
    let lastLoaded = 0;
    let events: EventSource | null = null;
    let eventURL = "";
    let activeRequest: AbortController | null = null;
    const connectEvents = () => {
      if (typeof EventSource === "undefined") return;
      const url = authURL("/api/clients/events");
      if (events && url === eventURL) return;
      events?.close();
      streamConnected = false;
      eventURL = url;
      events = new EventSource(url);
      events.onopen = () => { streamConnected = true; };
      events.onerror = () => { streamConnected = false; };
      events.addEventListener("devices", () => { void load(false); });
    };
    const load = async (live = false) => {
      if (cancelled || document.hidden) return;
      if (inFlight) {
        dirty = true;
        dirtyLive = dirtyLive || live;
        return;
      }
      dirty = false;
      dirtyLive = false;
      inFlight = true;
      const controller = new AbortController();
      activeRequest = controller;
      const timeout = setTimeout(() => controller.abort(new Error("Device list request timed out")), 15000);
      try {
        const list = live
          ? await fetchDevices(controller.signal, { live: true })
          : await fetchDevices(controller.signal);
        if (cancelled) return;
        const next = Array.isArray(list) ? list : [];
        setDevices(previous => JSON.stringify(previous) === JSON.stringify(next) ? previous : next);
        setError("");
        lastLoaded = Date.now();
        // Auth may have been refreshed by fetchDevices. Reconnect with that
        // token rather than endlessly retrying an expired stream URL.
        connectEvents();
      } catch (e) {
        if (!cancelled && !(e instanceof UnauthorizedError)) {
          setError(e instanceof Error ? e.message : String(e));
        }
      } finally {
        clearTimeout(timeout);
        if (activeRequest === controller) activeRequest = null;
        inFlight = false;
        if (!cancelled) {
          setLoading(false);
          if (dirty) {
            const nextLive = dirtyLive;
            dirty = false;
            dirtyLive = false;
            void load(nextLive);
          }
        }
      }
    };
    loadRef.current = (live = false) => { void load(live); };
    void load(false);
    // Fast fallback for old servers/proxies; healthy streams only poll
    // occasional session counters, which do not emit presence changes.
    const timer = setInterval(() => {
      if (!streamConnected || Date.now() - lastLoaded >= 15000) void load(false);
    }, 3000);
    const onVisible = () => { void load(false); };
    document.addEventListener("visibilitychange", onVisible);
    return () => {
      cancelled = true;
      loadRef.current = null;
      activeRequest?.abort();
      clearInterval(timer);
      events?.close();
      document.removeEventListener("visibilitychange", onVisible);
    };
  }, [tick]);

  const value = useMemo(() => ({ devices, error, loading, refresh, poll }), [devices, error, loading, refresh, poll]);
  return <Ctx.Provider value={value}>{children}</Ctx.Provider>;
}

export function useDevices(): DevicesCtx {
  return useContext(Ctx);
}
