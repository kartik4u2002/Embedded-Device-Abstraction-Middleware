import React, { useEffect, useState } from "react";
import {
  CartesianGrid,
  Legend,
  Line,
  LineChart,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis,
} from "recharts";
import { StatusBadge } from "../components/StatusBadge";
import { edmApi } from "../services/api";
import {
  DeviceSnapshot,
  EventRecord,
  GatewayHealthResponse,
  SystemHealthMetrics,
  TelemetryPoint,
  formatTimestamp,
  formatUptime,
} from "../types/edm";

interface Props {
  system: SystemHealthMetrics | null;
  devices: DeviceSnapshot[];
  events: EventRecord[];
  telemetryHistory: TelemetryPoint[];
  wsConnected: boolean;
  daemonOnline: boolean;
  demoMode: boolean;
}

export const SystemDiagnosticsScreen: React.FC<Props> = ({
  system,
  devices,
  events,
  telemetryHistory,
  wsConnected,
  daemonOnline,
  demoMode,
}) => {
  const [gwHealth, setGwHealth] = useState<GatewayHealthResponse | null>(null);

  useEffect(() => {
    if (demoMode) {
      setGwHealth({
        gateway_status: "OK",
        daemon_connected: true,
        socket_path: "/tmp/edm-daemon.sock (demo)",
        daemon_uptime_ms: system?.uptime_ms ?? 0,
      });
      return;
    }
    edmApi
      .getGatewayHealth()
      .then(setGwHealth)
      .catch(() => setGwHealth(null));
  }, [demoMode, system?.uptime_ms]);

  const totalCommFailures = devices.reduce((acc, d) => acc + d.failure_count, 0);

  return (
    <div className="space-y-6">
      <div className="grid grid-cols-2 gap-4 md:grid-cols-3 xl:grid-cols-6">
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Daemon Uptime</div>
          <div className="mt-2 font-mono text-lg font-bold text-slate-100">
            {formatUptime(system?.uptime_ms ?? 0)}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Active Threads</div>
          <div className="mt-2 font-mono text-lg font-bold text-cyan-300">
            {system?.active_threads ?? 0}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Event Queue Size</div>
          <div className="mt-2 font-mono text-lg font-bold text-indigo-300">
            {system?.event_queue_size ?? 0}
          </div>
          <div className="text-[11px] text-slate-500">
            dropped={system?.events_dropped ?? 0}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">IPC / UDS Status</div>
          <div className="mt-2">
            <StatusBadge value={daemonOnline ? "HEALTHY" : "OFFLINE"} />
          </div>
          <div className="mt-1 truncate font-mono text-[10px] text-slate-500">
            {gwHealth?.socket_path ?? "/tmp/edm-daemon.sock"}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">WebSocket Stream</div>
          <div className="mt-2">
            <StatusBadge value={wsConnected || demoMode ? "ACTIVE" : "DISCONNECTED"} />
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Comm Errors</div>
          <div className="mt-2 font-mono text-lg font-bold text-rose-400">
            {totalCommFailures}
          </div>
        </div>
      </div>

      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <h3 className="mb-4 text-sm font-semibold text-slate-200">
          Daemon CPU (%) & Memory Consumption (MiB)
        </h3>
        <div className="h-72">
          <ResponsiveContainer width="100%" height="100%">
            <LineChart data={telemetryHistory}>
              <CartesianGrid strokeDasharray="3 3" stroke="#1e293b" />
              <XAxis dataKey="time" stroke="#94a3b8" fontSize={11} />
              <YAxis yAxisId="left" stroke="#22d3ee" fontSize={11} />
              <YAxis yAxisId="right" orientation="right" stroke="#818cf8" fontSize={11} />
              <Tooltip
                contentStyle={{
                  backgroundColor: "#0f172a",
                  borderColor: "#334155",
                  color: "#f1f5f9",
                }}
              />
              <Legend />
              <Line
                yAxisId="left"
                type="monotone"
                dataKey="cpu"
                name="CPU (%)"
                stroke="#22d3ee"
                strokeWidth={2}
                dot={false}
              />
              <Line
                yAxisId="right"
                type="monotone"
                dataKey="rssMb"
                name="VmRSS (MiB)"
                stroke="#818cf8"
                strokeWidth={2}
                dot={false}
              />
            </LineChart>
          </ResponsiveContainer>
        </div>
      </div>

      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <h3 className="mb-3 text-sm font-semibold text-slate-200">
          Middleware Diagnostic Stream
        </h3>
        <div className="max-h-72 overflow-y-auto rounded-lg bg-slate-950 p-3 font-mono text-xs">
          {events.slice(0, 40).map((e) => (
            <div key={e.event_id} className="py-1 text-slate-300">
              <span className="text-slate-500">[{formatTimestamp(e.timestamp_ms)}]</span>{" "}
              <span
                className={
                  e.severity === "ERROR" || e.severity === "CRITICAL"
                    ? "text-rose-400"
                    : e.severity === "WARNING"
                      ? "text-amber-300"
                      : "text-emerald-400"
                }
              >
                {e.severity}
              </span>{" "}
              <span className="text-cyan-300">{e.device_id || "daemon"}</span>{" "}
              <span className="text-slate-200">{e.event_type}</span>: {e.message}
            </div>
          ))}
          {events.length === 0 && (
            <div className="text-slate-500">No diagnostic entries available.</div>
          )}
        </div>
      </div>
    </div>
  );
};
