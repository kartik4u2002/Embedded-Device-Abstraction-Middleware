import React from "react";
import {
  Bar,
  BarChart,
  Cell,
  Pie,
  PieChart,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis,
} from "recharts";
import { StatusBadge } from "../components/StatusBadge";
import {
  DeviceSnapshot,
  EventRecord,
  RecoveryHistoryResponse,
  SystemHealthMetrics,
  formatTimestamp,
  formatUptime,
} from "../types/edm";

interface Props {
  system: SystemHealthMetrics | null;
  devices: DeviceSnapshot[];
  events: EventRecord[];
  recovery: RecoveryHistoryResponse;
}

const HEALTH_COLORS: Record<string, string> = {
  HEALTHY: "#10b981",
  DEGRADED: "#f59e0b",
  CRITICAL: "#f43f5e",
  OFFLINE: "#64748b",
  UNKNOWN: "#6366f1",
};

export const SystemOverviewScreen: React.FC<Props> = ({
  system,
  devices,
  events,
  recovery,
}) => {
  const healthDist = ["HEALTHY", "DEGRADED", "CRITICAL", "OFFLINE", "UNKNOWN"]
    .map((k) => ({
      name: k,
      value: devices.filter((d) => d.health === k).length,
    }))
    .filter((d) => d.value > 0);

  const typeDist = ["IIO", "V4L2", "TTY", "VIRTUAL_CHAR"]
    .map((t) => ({
      name: t,
      count: devices.filter((d) => d.type === t).length,
    }))
    .filter((d) => d.count > 0);

  const cards = [
    { label: "Total Devices", value: system?.total_devices ?? devices.length, tone: "text-slate-100" },
    { label: "Active Devices", value: system?.active_devices ?? 0, tone: "text-emerald-400" },
    { label: "Disconnected", value: system?.disconnected_devices ?? 0, tone: "text-slate-400" },
    { label: "In Error", value: system?.error_devices ?? 0, tone: "text-rose-400" },
    { label: "Processed Events", value: system?.events_processed ?? events.length, tone: "text-sky-400" },
    { label: "Recovery Attempts", value: recovery.records.length, tone: "text-amber-400" },
  ];

  return (
    <div className="space-y-6">
      <div className="grid grid-cols-2 gap-4 md:grid-cols-3 xl:grid-cols-6">
        {cards.map((c) => (
          <div
            key={c.label}
            className="rounded-xl border border-slate-800 bg-slate-900/70 p-4 shadow-sm"
          >
            <div className="text-xs font-medium uppercase tracking-wider text-slate-400">
              {c.label}
            </div>
            <div className={`mt-2 text-2xl font-bold tabular-nums ${c.tone}`}>
              {c.value}
            </div>
          </div>
        ))}
      </div>

      <div className="grid grid-cols-1 gap-4 md:grid-cols-4">
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Daemon Status</div>
          <div className="mt-2 flex items-center gap-2">
            <StatusBadge value={system?.daemon_status ?? "UNKNOWN"} />
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Middleware Uptime</div>
          <div className="mt-2 font-mono text-xl font-semibold text-slate-100">
            {formatUptime(system?.uptime_ms ?? 0)}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">CPU Utilization</div>
          <div className="mt-2 font-mono text-xl font-semibold text-cyan-300">
            {(system?.cpu_usage_pct ?? 0).toFixed(2)}%
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Memory (VmRSS)</div>
          <div className="mt-2 font-mono text-xl font-semibold text-indigo-300">
            {((system?.rss_memory_kb ?? 0) / 1024).toFixed(2)} MiB
          </div>
        </div>
      </div>

      <div className="grid grid-cols-1 gap-6 lg:grid-cols-2">
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <h3 className="mb-4 text-sm font-semibold text-slate-200">
            Device Health Distribution
          </h3>
          <div className="h-64">
            {healthDist.length === 0 ? (
              <div className="flex h-full items-center justify-center text-sm text-slate-500">
                No devices reported
              </div>
            ) : (
              <ResponsiveContainer width="100%" height="100%">
                <PieChart>
                  <Pie
                    data={healthDist}
                    dataKey="value"
                    nameKey="name"
                    cx="50%"
                    cy="50%"
                    innerRadius={55}
                    outerRadius={88}
                    paddingAngle={3}
                  >
                    {healthDist.map((entry) => (
                      <Cell
                        key={entry.name}
                        fill={HEALTH_COLORS[entry.name] ?? "#6366f1"}
                      />
                    ))}
                  </Pie>
                  <Tooltip
                    contentStyle={{
                      backgroundColor: "#0f172a",
                      borderColor: "#334155",
                      color: "#f1f5f9",
                    }}
                  />
                </PieChart>
              </ResponsiveContainer>
            )}
          </div>
          <div className="mt-2 flex flex-wrap justify-center gap-4 text-xs">
            {healthDist.map((h) => (
              <span key={h.name} className="flex items-center gap-1.5 text-slate-300">
                <span
                  className="inline-block h-2.5 w-2.5 rounded-full"
                  style={{ backgroundColor: HEALTH_COLORS[h.name] ?? "#6366f1" }}
                />
                {h.name}: {h.value}
              </span>
            ))}
          </div>
        </div>

        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <h3 className="mb-4 text-sm font-semibold text-slate-200">
            Discovered Devices by Adapter Type
          </h3>
          <div className="h-64">
            <ResponsiveContainer width="100%" height="100%">
              <BarChart data={typeDist}>
                <XAxis dataKey="name" stroke="#94a3b8" fontSize={12} />
                <YAxis allowDecimals={false} stroke="#94a3b8" fontSize={12} />
                <Tooltip
                  contentStyle={{
                    backgroundColor: "#0f172a",
                    borderColor: "#334155",
                    color: "#f1f5f9",
                  }}
                />
                <Bar dataKey="count" fill="#38bdf8" radius={[6, 6, 0, 0]} />
              </BarChart>
            </ResponsiveContainer>
          </div>
        </div>
      </div>

      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <h3 className="mb-3 text-sm font-semibold text-slate-200">
          Recent System Events
        </h3>
        <div className="overflow-x-auto">
          <table className="w-full text-left text-xs">
            <thead className="border-b border-slate-800 text-slate-400">
              <tr>
                <th className="py-2 pr-4">Time</th>
                <th className="py-2 pr-4">Severity</th>
                <th className="py-2 pr-4">Device</th>
                <th className="py-2 pr-4">Event</th>
                <th className="py-2">Message</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-800/70">
              {events.slice(0, 10).map((e) => (
                <tr key={e.event_id} className="hover:bg-slate-800/40">
                  <td className="py-2 pr-4 font-mono text-slate-400">
                    {formatTimestamp(e.timestamp_ms)}
                  </td>
                  <td className="py-2 pr-4">
                    <StatusBadge value={e.severity} />
                  </td>
                  <td className="py-2 pr-4 font-mono text-cyan-300">
                    {e.device_id || "daemon"}
                  </td>
                  <td className="py-2 pr-4 font-medium text-slate-200">{e.event_type}</td>
                  <td className="py-2 text-slate-300">{e.message}</td>
                </tr>
              ))}
              {events.length === 0 && (
                <tr>
                  <td colSpan={5} className="py-6 text-center text-slate-500">
                    No events recorded yet
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </div>
    </div>
  );
};
