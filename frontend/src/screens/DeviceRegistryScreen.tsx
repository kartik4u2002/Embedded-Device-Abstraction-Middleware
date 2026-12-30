import React, { useEffect, useMemo, useState } from "react";
import { StatusBadge } from "../components/StatusBadge";
import { edmApi } from "../services/api";
import { DEMO_DEFAULT_POLICY } from "../services/demoData";
import {
  DeviceDetailResponse,
  DeviceSnapshot,
  EventRecord,
  decodeCapabilities,
  formatDateTime,
} from "../types/edm";

interface Props {
  devices: DeviceSnapshot[];
  events: EventRecord[];
  demoMode: boolean;
}

export const DeviceRegistryScreen: React.FC<Props> = ({
  devices,
  events,
  demoMode,
}) => {
  const [search, setSearch] = useState("");
  const [typeFilter, setTypeFilter] = useState("ALL");
  const [stateFilter, setStateFilter] = useState("ALL");
  const [sortBy, setSortBy] = useState<"device_id" | "state" | "last_latency_us">("device_id");
  const [selectedId, setSelectedId] = useState<string | null>(null);
  const [detail, setDetail] = useState<DeviceDetailResponse | null>(null);
  const [devEvents, setDevEvents] = useState<EventRecord[]>([]);

  const filtered = useMemo(() => {
    const q = search.trim().toLowerCase();
    return devices
      .filter((d) => {
        if (typeFilter !== "ALL" && d.type !== typeFilter) return false;
        if (stateFilter !== "ALL" && d.state !== stateFilter) return false;
        if (!q) return true;
        return (
          d.device_id.toLowerCase().includes(q) ||
          d.name.toLowerCase().includes(q) ||
          d.dev_path.toLowerCase().includes(q) ||
          d.vendor.toLowerCase().includes(q)
        );
      })
      .sort((a, b) => {
        if (sortBy === "last_latency_us") {
          return b.last_latency_us - a.last_latency_us;
        }
        return String(a[sortBy]).localeCompare(String(b[sortBy]));
      });
  }, [devices, search, typeFilter, stateFilter, sortBy]);

  useEffect(() => {
    if (!selectedId) {
      setDetail(null);
      setDevEvents([]);
      return;
    }
    if (demoMode) {
      const found = devices.find((d) => d.device_id === selectedId);
      if (found) {
        setDetail({ device: found, config: DEMO_DEFAULT_POLICY });
        setDevEvents(events.filter((e) => e.device_id === selectedId));
      }
      return;
    }
    edmApi
      .getDevice(selectedId)
      .then(setDetail)
      .catch(() => setDetail(null));
    edmApi
      .getDeviceEvents(selectedId, 30)
      .then((res) => setDevEvents(res.events))
      .catch(() => setDevEvents(events.filter((e) => e.device_id === selectedId)));
  }, [selectedId, devices, events, demoMode]);

  return (
    <div className="space-y-4">
      <div className="flex flex-wrap items-center gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <input
          type="text"
          value={search}
          onChange={(e) => setSearch(e.target.value)}
          placeholder="Search device ID, name, path, vendor..."
          className="min-w-[220px] flex-1 rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-100 placeholder-slate-500 focus:border-cyan-500 focus:outline-none"
        />
        <select
          value={typeFilter}
          onChange={(e) => setTypeFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="ALL">All Types</option>
          <option value="IIO">IIO</option>
          <option value="V4L2">V4L2</option>
          <option value="TTY">TTY</option>
          <option value="VIRTUAL_CHAR">VIRTUAL_CHAR</option>
        </select>
        <select
          value={stateFilter}
          onChange={(e) => setStateFilter(e.target.value)}
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="ALL">All States</option>
          <option value="ACTIVE">ACTIVE</option>
          <option value="READY">READY</option>
          <option value="DISCOVERED">DISCOVERED</option>
          <option value="ERROR">ERROR</option>
          <option value="DISCONNECTED">DISCONNECTED</option>
        </select>
        <select
          value={sortBy}
          onChange={(e) =>
            setSortBy(e.target.value as "device_id" | "state" | "last_latency_us")
          }
          className="rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 text-sm text-slate-200"
        >
          <option value="device_id">Sort: Device ID</option>
          <option value="state">Sort: Lifecycle State</option>
          <option value="last_latency_us">Sort: Latency</option>
        </select>
      </div>

      <div className="grid grid-cols-1 gap-6 xl:grid-cols-3">
        <div className="overflow-x-auto rounded-xl border border-slate-800 bg-slate-900/70 xl:col-span-2">
          <table className="w-full text-left text-xs">
            <thead className="border-b border-slate-800 text-slate-400">
              <tr>
                <th className="px-4 py-3">Device ID</th>
                <th className="px-4 py-3">Type / Interface</th>
                <th className="px-4 py-3">Device Path</th>
                <th className="px-4 py-3">State</th>
                <th className="px-4 py-3">Health</th>
                <th className="px-4 py-3">Avail</th>
                <th className="px-4 py-3">Capabilities</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-800/70">
              {filtered.map((d) => (
                <tr
                  key={d.device_id}
                  onClick={() => setSelectedId(d.device_id)}
                  className={`cursor-pointer transition hover:bg-slate-800/50 ${
                    selectedId === d.device_id ? "bg-slate-800/80" : ""
                  }`}
                >
                  <td className="px-4 py-3">
                    <div className="font-mono font-semibold text-cyan-300">
                      {d.device_id}
                    </div>
                    <div className="text-[11px] text-slate-400">{d.name}</div>
                  </td>
                  <td className="px-4 py-3">
                    <div className="font-medium text-slate-200">{d.type}</div>
                    <div className="text-[11px] text-slate-400">{d.iface}</div>
                  </td>
                  <td className="px-4 py-3 font-mono text-slate-300">{d.dev_path}</td>
                  <td className="px-4 py-3">
                    <StatusBadge value={d.state} />
                  </td>
                  <td className="px-4 py-3">
                    <StatusBadge value={d.health} />
                  </td>
                  <td className="px-4 py-3">
                    <span
                      className={
                        d.available ? "text-emerald-400" : "text-slate-500"
                      }
                    >
                      {d.available ? "Yes" : "No"}
                    </span>
                  </td>
                  <td className="px-4 py-3">
                    <div className="flex flex-wrap gap-1">
                      {decodeCapabilities(d.capabilities).map((cap) => (
                        <span
                          key={cap}
                          className="rounded bg-slate-800 px-1.5 py-0.5 font-mono text-[10px] text-slate-300"
                        >
                          {cap}
                        </span>
                      ))}
                    </div>
                  </td>
                </tr>
              ))}
              {filtered.length === 0 && (
                <tr>
                  <td colSpan={7} className="py-8 text-center text-slate-500">
                    No matching devices in registry
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>

        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
          <h3 className="text-sm font-semibold text-slate-200">
            Device Details & Lifecycle History
          </h3>
          {!detail ? (
            <p className="mt-4 text-xs text-slate-400">
              Select a device row to inspect metadata, adapter policy, and lifecycle events.
            </p>
          ) : (
            <div className="mt-3 space-y-4 text-xs">
              <div className="space-y-1.5 rounded-lg bg-slate-950/70 p-3">
                <div>
                  <span className="text-slate-400">ID:</span>{" "}
                  <span className="font-mono text-cyan-300">{detail.device.device_id}</span>
                </div>
                <div>
                  <span className="text-slate-400">Vendor / Model:</span>{" "}
                  <span>{detail.device.vendor} / {detail.device.model}</span>
                </div>
                <div className="break-all">
                  <span className="text-slate-400">Sysfs:</span>{" "}
                  <span className="font-mono text-slate-300">{detail.device.sysfs_path || "—"}</span>
                </div>
                <div>
                  <span className="text-slate-400">Last Comm:</span>{" "}
                  <span>{formatDateTime(detail.device.last_comm_ms)}</span>
                </div>
              </div>

              <div>
                <h4 className="mb-2 font-semibold text-slate-300">Lifecycle History</h4>
                <div className="max-h-72 space-y-2 overflow-y-auto pr-1">
                  {devEvents.map((e) => (
                    <div
                      key={e.event_id}
                      className="rounded border border-slate-800 bg-slate-950/50 p-2"
                    >
                      <div className="flex items-center justify-between">
                        <span className="font-semibold text-slate-200">{e.event_type}</span>
                        <StatusBadge value={e.severity} />
                      </div>
                      <div className="mt-1 text-slate-400">{e.message}</div>
                      <div className="mt-1 font-mono text-[10px] text-slate-500">
                        {formatDateTime(e.timestamp_ms)}
                      </div>
                    </div>
                  ))}
                  {devEvents.length === 0 && (
                    <div className="text-slate-500">No lifecycle events recorded.</div>
                  )}
                </div>
              </div>
            </div>
          )}
        </div>
      </div>
    </div>
  );
};
