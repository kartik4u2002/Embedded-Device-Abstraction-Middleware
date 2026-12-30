import { useCallback, useEffect, useRef, useState } from "react";
import { edmApi } from "../services/api";
import {
  DEMO_DEVICES,
  DEMO_EVENTS,
  DEMO_RECOVERY,
  DEMO_SYSTEM_HEALTH,
} from "../services/demoData";
import {
  DeviceLatencyPoint,
  DeviceSnapshot,
  EventRecord,
  RecoveryHistoryResponse,
  SystemHealthMetrics,
  TelemetryPoint,
  formatTimestamp,
} from "../types/edm";

export interface MiddlewareStreamState {
  devices: DeviceSnapshot[];
  system: SystemHealthMetrics | null;
  events: EventRecord[];
  recovery: RecoveryHistoryResponse;
  telemetryHistory: TelemetryPoint[];
  latencyHistory: Record<string, DeviceLatencyPoint[]>;
  wsConnected: boolean;
  daemonOnline: boolean;
  error: string | null;
  refreshNow: () => Promise<void>;
}

export function useMiddlewareStream(demoMode: boolean): MiddlewareStreamState {
  const [devices, setDevices] = useState<DeviceSnapshot[]>([]);
  const [system, setSystem] = useState<SystemHealthMetrics | null>(null);
  const [events, setEvents] = useState<EventRecord[]>([]);
  const [recovery, setRecovery] = useState<RecoveryHistoryResponse>({
    records: [],
    faults: [],
  });
  const [telemetryHistory, setTelemetryHistory] = useState<TelemetryPoint[]>([]);
  const [latencyHistory, setLatencyHistory] = useState<Record<string, DeviceLatencyPoint[]>>({});
  const [wsConnected, setWsConnected] = useState(false);
  const [daemonOnline, setDaemonOnline] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const wsRef = useRef<WebSocket | null>(null);

  const pushTelemetrySample = useCallback(
    (sys: SystemHealthMetrics, devs: DeviceSnapshot[]) => {
      const label = formatTimestamp(Date.now());
      setTelemetryHistory((prev) => [
        ...prev.slice(-29),
        {
          time: label,
          cpu: Number(sys.cpu_usage_pct.toFixed(2)),
          rssMb: Number((sys.rss_memory_kb / 1024).toFixed(2)),
          queueSize: sys.event_queue_size,
        },
      ]);

      setLatencyHistory((prev) => {
        const next: Record<string, DeviceLatencyPoint[]> = { ...prev };
        for (const d of devs) {
          const total = d.success_count + d.failure_count;
          const rate = total > 0 ? Math.round((d.success_count / total) * 100) : 100;
          const existing = next[d.device_id] ?? [];
          next[d.device_id] = [
            ...existing.slice(-29),
            {
              time: label,
              latencyUs: d.last_latency_us,
              successRate: rate,
            },
          ];
        }
        return next;
      });
    },
    []
  );

  const refreshNow = useCallback(async () => {
    if (demoMode) {
      setDevices(DEMO_DEVICES);
      setSystem(DEMO_SYSTEM_HEALTH);
      setEvents(DEMO_EVENTS);
      setRecovery(DEMO_RECOVERY);
      setDaemonOnline(true);
      setError(null);
      pushTelemetrySample(DEMO_SYSTEM_HEALTH, DEMO_DEVICES);
      return;
    }

    try {
      const [devs, sys, evts, rec] = await Promise.all([
        edmApi.listDevices(),
        edmApi.getSystemHealth(),
        edmApi.listAllEvents(100),
        edmApi.listAllRecovery(100),
      ]);
      setDevices(devs.devices);
      setSystem(sys);
      setEvents(evts.events);
      setRecovery(rec);
      setDaemonOnline(true);
      setError(null);
      pushTelemetrySample(sys, devs.devices);
    } catch (err) {
      setDaemonOnline(false);
      setError(err instanceof Error ? err.message : "Unable to reach backend gateway");
    }
  }, [demoMode, pushTelemetrySample]);

  useEffect(() => {
    if (demoMode) {
      void refreshNow();
      const timer = window.setInterval(() => {
        pushTelemetrySample(DEMO_SYSTEM_HEALTH, DEMO_DEVICES);
      }, 2000);
      return () => window.clearInterval(timer);
    }

    let cancelled = false;
    let reconnectTimer: number | undefined;

    const connectWs = () => {
      if (cancelled) return;
      const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
      const url = `${proto}//${window.location.host}/ws/events`;
      const ws = new WebSocket(url);
      wsRef.current = ws;

      ws.onopen = () => {
        if (cancelled) return;
        setWsConnected(true);
        setError(null);
      };

      ws.onmessage = (msg) => {
        if (cancelled) return;
        try {
          const data = JSON.parse(msg.data);
          if (data.kind === "snapshot") {
            setSystem(data.system);
            setDevices(data.devices ?? []);
            setEvents(data.events ?? []);
            setDaemonOnline(true);
            setError(null);
            if (data.system) {
              pushTelemetrySample(data.system, data.devices ?? []);
            }
          } else if (data.kind === "telemetry") {
            setSystem(data.system);
            setDevices(data.devices ?? []);
            setDaemonOnline(true);
            setError(null);
            if (data.system) {
              pushTelemetrySample(data.system, data.devices ?? []);
            }
          } else if (data.kind === "event" && data.event) {
            setEvents((prev) => {
              const filtered = prev.filter((e) => e.event_id !== data.event.event_id);
              return [data.event, ...filtered].slice(0, 150);
            });
          } else if (data.kind === "daemon_offline") {
            setDaemonOnline(false);
            setError(data.message ?? "Middleware daemon offline");
          }
        } catch {
          /* ignore malformed WS message */
        }
      };

      ws.onclose = () => {
        if (cancelled) return;
        setWsConnected(false);
        reconnectTimer = window.setTimeout(connectWs, 2000);
      };

      ws.onerror = () => {
        setWsConnected(false);
      };
    };

    void refreshNow();
    connectWs();

    const recoveryTimer = window.setInterval(() => {
      if (!cancelled) {
        edmApi
          .listAllRecovery(100)
          .then((rec) => setRecovery(rec))
          .catch(() => {});
      }
    }, 3000);

    return () => {
      cancelled = true;
      if (reconnectTimer) window.clearTimeout(reconnectTimer);
      window.clearInterval(recoveryTimer);
      wsRef.current?.close();
    };
  }, [demoMode, pushTelemetrySample, refreshNow]);

  return {
    devices,
    system,
    events,
    recovery,
    telemetryHistory,
    latencyHistory,
    wsConnected,
    daemonOnline,
    error,
    refreshNow,
  };
}
