import React, { useEffect, useState } from "react";
import {
  Area,
  AreaChart,
  CartesianGrid,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis,
} from "recharts";
import { StatusBadge } from "../components/StatusBadge";
import { edmApi } from "../services/api";
import {
  DeviceHealthMetrics,
  DeviceLatencyPoint,
  DeviceSnapshot,
  formatDateTime,
} from "../types/edm";

interface Props {
  devices: DeviceSnapshot[];
  latencyHistory: Record<string, DeviceLatencyPoint[]>;
  demoMode: boolean;
}

export const DeviceMonitoringScreen: React.FC<Props> = ({
  devices,
  latencyHistory,
  demoMode,
}) => {
  const [selectedId, setSelectedId] = useState<string>("");
  const [metrics, setMetrics] = useState<DeviceHealthMetrics | null>(null);

  useEffect(() => {
    if (!selectedId && devices.length > 0) {
      setSelectedId(devices[0].device_id);
    }
  }, [devices, selectedId]);

  useEffect(() => {
    if (!selectedId) return;
    const d = devices.find((x) => x.device_id === selectedId);
    if (demoMode && d) {
      setMetrics({
        device_id: d.device_id,
        status: d.health,
        state: d.state,
        avg_latency_us: d.last_latency_us,
        last_latency_us: d.last_latency_us,
        success_count: d.success_count,
        failure_count: d.failure_count,
        consecutive_failures: d.consecutive_failures,
        last_success_wall_ms: d.last_comm_ms,
        data_freshness_ms: d.last_comm_ms > 0 ? Math.max(0, Date.now() - d.last_comm_ms) : -1,
      });
      return;
    }
    edmApi
      .getDeviceHealth(selectedId)
      .then(setMetrics)
      .catch(() => setMetrics(null));
  }, [selectedId, devices, demoMode]);

  const series = latencyHistory[selectedId] ?? [];
  const totalOps = (metrics?.success_count ?? 0) + (metrics?.failure_count ?? 0);
  const successRate =
    totalOps > 0 ? (((metrics?.success_count ?? 0) / totalOps) * 100).toFixed(1) : "100.0";
  const failureRate =
    totalOps > 0 ? (((metrics?.failure_count ?? 0) / totalOps) * 100).toFixed(1) : "0.0";

  return (
    <div className="space-y-6">
      <div className="flex flex-wrap items-center justify-between gap-4 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div className="flex items-center gap-3">
          <label className="text-xs font-semibold uppercase text-slate-400">
            Monitored Device
          </label>
          <select
            value={selectedId}
            onChange={(e) => setSelectedId(e.target.value)}
            className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-sm text-cyan-300"
          >
            {devices.map((d) => (
              <option key={d.device_id} value={d.device_id}>
                {d.device_id} ({d.type})
              </option>
            ))}
          </select>
        </div>
        {metrics && (
          <div className="flex items-center gap-2">
            <StatusBadge value={metrics.state} />
            <StatusBadge value={metrics.status} />
          </div>
        )}
      </div>

      <div className="grid grid-cols-2 gap-4 lg:grid-cols-5">
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Last / Avg Latency</div>
          <div className="mt-2 font-mono text-xl font-bold text-cyan-300">
            {metrics?.last_latency_us ?? 0} / {metrics?.avg_latency_us ?? 0} µs
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Success Rate</div>
          <div className="mt-2 font-mono text-xl font-bold text-emerald-400">
            {successRate}%
          </div>
          <div className="text-[11px] text-slate-500">
            {metrics?.success_count ?? 0} ops
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Failure Rate</div>
          <div className="mt-2 font-mono text-xl font-bold text-rose-400">
            {failureRate}%
          </div>
          <div className="text-[11px] text-slate-500">
            {metrics?.failure_count ?? 0} failed ({metrics?.consecutive_failures ?? 0} streak)
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Data Freshness</div>
          <div className="mt-2 font-mono text-xl font-bold text-amber-300">
            {metrics && metrics.data_freshness_ms >= 0
              ? `${metrics.data_freshness_ms} ms`
              : "N/A"}
          </div>
        </div>
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <div className="text-xs uppercase text-slate-400">Last Success</div>
          <div className="mt-2 font-mono text-xs text-slate-200">
            {formatDateTime(metrics?.last_success_wall_ms ?? 0)}
          </div>
        </div>
      </div>

      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <h3 className="mb-4 text-sm font-semibold text-slate-200">
          Communication Latency & Health History (µs)
        </h3>
        <div className="h-72">
          <ResponsiveContainer width="100%" height="100%">
            <AreaChart data={series}>
              <CartesianGrid strokeDasharray="3 3" stroke="#1e293b" />
              <XAxis dataKey="time" stroke="#94a3b8" fontSize={11} />
              <YAxis stroke="#94a3b8" fontSize={11} />
              <Tooltip
                contentStyle={{
                  backgroundColor: "#0f172a",
                  borderColor: "#334155",
                  color: "#f1f5f9",
                }}
              />
              <Area
                type="monotone"
                dataKey="latencyUs"
                name="Latency (µs)"
                stroke="#22d3ee"
                fill="#06b6d4"
                fillOpacity={0.2}
              />
            </AreaChart>
          </ResponsiveContainer>
        </div>
      </div>
    </div>
  );
};
