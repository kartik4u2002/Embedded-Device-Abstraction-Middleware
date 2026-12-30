import React, { useMemo, useState } from "react";
import { StatusBadge } from "../components/StatusBadge";
import { DeviceSnapshot, EventRecord, formatDateTime } from "../types/edm";

interface Props {
  events: EventRecord[];
  devices: DeviceSnapshot[];
}

function classifyEventCategory(eventType: string): string {
  if (eventType.includes("RECOVERY")) return "RECOVERY";
  if (eventType.includes("FAILURE")) return "FAULT";
  if (eventType.includes("CONFIG")) return "CONFIG";
  return "LIFECYCLE";
}

export const EventManagementScreen: React.FC<Props> = ({ events, devices }) => {
  const [deviceFilter, setDeviceFilter] = useState("ALL");
  const [severityFilter, setSeverityFilter] = useState("ALL");
  const [categoryFilter, setCategoryFilter] = useState("ALL");
  const [dateFilter, setDateFilter] = useState("");

  const filtered = useMemo(() => {
    return events.filter((e) => {
      if (deviceFilter !== "ALL" && e.device_id !== deviceFilter) return false;
      if (severityFilter !== "ALL" && e.severity !== severityFilter) return false;
      if (
        categoryFilter !== "ALL" &&
        classifyEventCategory(e.event_type) !== categoryFilter
      ) {
        return false;
      }
      if (dateFilter) {
        const dStr = new Date(e.timestamp_ms).toISOString().slice(0, 10);
        if (dStr !== dateFilter) return false;
      }
      return true;
    });
  }, [events, deviceFilter, severityFilter, categoryFilter, dateFilter]);

  return (
    <div className="space-y-4">
      <div className="flex flex-wrap items-center gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <select
          value={deviceFilter}
          onChange={(e) => setDeviceFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="ALL">All Devices</option>
          {devices.map((d) => (
            <option key={d.device_id} value={d.device_id}>
              {d.device_id}
            </option>
          ))}
        </select>

        <select
          value={severityFilter}
          onChange={(e) => setSeverityFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="ALL">All Severities</option>
          <option value="INFO">INFO</option>
          <option value="WARNING">WARNING</option>
          <option value="ERROR">ERROR</option>
          <option value="CRITICAL">CRITICAL</option>
        </select>

        <select
          value={categoryFilter}
          onChange={(e) => setCategoryFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="ALL">All Categories</option>
          <option value="LIFECYCLE">Lifecycle</option>
          <option value="FAULT">Fault</option>
          <option value="RECOVERY">Recovery</option>
          <option value="CONFIG">Configuration</option>
        </select>

        <input
          type="date"
          value={dateFilter}
          onChange={(e) => setDateFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        />

        {dateFilter && (
          <button
            onClick={() => setDateFilter("")}
            className="rounded-lg border border-slate-700 px-3 py-1.5 text-xs text-slate-300 hover:bg-slate-800"
          >
            Clear Date
          </button>
        )}

        <span className="ml-auto text-xs text-slate-400">
          Showing {filtered.length} of {events.length} events
        </span>
      </div>

      <div className="overflow-x-auto rounded-xl border border-slate-800 bg-slate-900/70">
        <table className="w-full text-left text-xs">
          <thead className="border-b border-slate-800 text-slate-400">
            <tr>
              <th className="px-4 py-3">ID</th>
              <th className="px-4 py-3">Timestamp</th>
              <th className="px-4 py-3">Category</th>
              <th className="px-4 py-3">Severity</th>
              <th className="px-4 py-3">Device ID</th>
              <th className="px-4 py-3">Event Type</th>
              <th className="px-4 py-3">Message</th>
            </tr>
          </thead>
          <tbody className="divide-y divide-slate-800/70">
            {filtered.map((e) => (
              <tr key={e.event_id} className="hover:bg-slate-800/40">
                <td className="px-4 py-2.5 font-mono text-slate-500">#{e.event_id}</td>
                <td className="px-4 py-2.5 font-mono text-slate-400">
                  {formatDateTime(e.timestamp_ms)}
                </td>
                <td className="px-4 py-2.5 font-semibold text-slate-300">
                  {classifyEventCategory(e.event_type)}
                </td>
                <td className="px-4 py-2.5">
                  <StatusBadge value={e.severity} />
                </td>
                <td className="px-4 py-2.5 font-mono text-cyan-300">
                  {e.device_id || "daemon"}
                </td>
                <td className="px-4 py-2.5 font-medium text-slate-200">
                  {e.event_type}
                </td>
                <td className="px-4 py-2.5 text-slate-300">{e.message}</td>
              </tr>
            ))}
            {filtered.length === 0 && (
              <tr>
                <td colSpan={7} className="py-8 text-center text-slate-500">
                  No events match the active filters
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
};
