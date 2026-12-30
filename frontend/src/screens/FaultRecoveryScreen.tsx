import React, { useState } from "react";
import { StatusBadge } from "../components/StatusBadge";
import { ApiError, edmApi } from "../services/api";
import {
  DeviceSnapshot,
  RecoveryHistoryResponse,
  ResetResponse,
  formatDateTime,
} from "../types/edm";

interface Props {
  devices: DeviceSnapshot[];
  recovery: RecoveryHistoryResponse;
  adminToken: string;
  demoMode: boolean;
  onRefresh: () => Promise<void>;
}

export const FaultRecoveryScreen: React.FC<Props> = ({
  devices,
  recovery,
  adminToken,
  demoMode,
  onRefresh,
}) => {
  const [busyId, setBusyId] = useState<string | null>(null);
  const [actionResult, setActionResult] = useState<{
    ok: boolean;
    text: string;
  } | null>(null);

  const failingDevices = devices.filter(
    (d) =>
      d.state === "ERROR" ||
      d.health === "CRITICAL" ||
      d.health === "DEGRADED" ||
      d.consecutive_failures > 0
  );

  const handleManualReset = async (deviceId: string) => {
    setBusyId(deviceId);
    setActionResult(null);
    try {
      if (demoMode) {
        setActionResult({
          ok: true,
          text: `[DEMO] Simulated reset for ${deviceId}: SUCCEEDED`,
        });
        return;
      }
      const res: ResetResponse = await edmApi.resetDevice(deviceId, adminToken);
      setActionResult({
        ok: res.status === "SUCCEEDED",
        text: `${res.device_id} -> ${res.status} (code=${res.result_code}): ${res.notes}`,
      });
      await onRefresh();
    } catch (err) {
      const msg =
        err instanceof ApiError
          ? `HTTP ${err.status}: ${err.message}`
          : err instanceof Error
            ? err.message
            : "Reset request failed";
      setActionResult({ ok: false, text: msg });
    } finally {
      setBusyId(null);
    }
  };

  return (
    <div className="space-y-6">
      {actionResult && (
        <div
          className={`rounded-xl border p-4 text-sm ${
            actionResult.ok
              ? "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
              : "border-rose-500/40 bg-rose-500/10 text-rose-200"
          }`}
        >
          {actionResult.text}
        </div>
      )}

      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <div className="mb-4 flex items-center justify-between">
          <h3 className="text-sm font-semibold text-slate-200">
            Active Failures & Manual Recovery Controls
          </h3>
          <span className="text-xs text-slate-400">
            Manual reset requires valid Admin Bearer token
          </span>
        </div>

        <div className="overflow-x-auto">
          <table className="w-full text-left text-xs">
            <thead className="border-b border-slate-800 text-slate-400">
              <tr>
                <th className="py-2 pr-4">Device ID</th>
                <th className="py-2 pr-4">State</th>
                <th className="py-2 pr-4">Health</th>
                <th className="py-2 pr-4">Consecutive Failures</th>
                <th className="py-2 pr-4">Total Failures</th>
                <th className="py-2 text-right">Action</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-800/70">
              {devices.map((d) => {
                const flagged = failingDevices.some((f) => f.device_id === d.device_id);
                return (
                  <tr key={d.device_id} className="hover:bg-slate-800/40">
                    <td className="py-2.5 pr-4 font-mono text-cyan-300">
                      {d.device_id}
                      {flagged && (
                        <span className="ml-2 rounded bg-rose-500/20 px-1.5 py-0.5 text-[10px] text-rose-300">
                          ATTENTION
                        </span>
                      )}
                    </td>
                    <td className="py-2.5 pr-4">
                      <StatusBadge value={d.state} />
                    </td>
                    <td className="py-2.5 pr-4">
                      <StatusBadge value={d.health} />
                    </td>
                    <td className="py-2.5 pr-4 font-mono text-amber-300">
                      {d.consecutive_failures}
                    </td>
                    <td className="py-2.5 pr-4 font-mono text-rose-300">
                      {d.failure_count}
                    </td>
                    <td className="py-2.5 text-right">
                      <button
                        disabled={busyId === d.device_id}
                        onClick={() => void handleManualReset(d.device_id)}
                        className="rounded-lg border border-cyan-500/40 bg-cyan-500/15 px-3 py-1 text-xs font-semibold text-cyan-200 transition hover:bg-cyan-500/25 disabled:opacity-50"
                      >
                        {busyId === d.device_id ? "Resetting..." : "Manual Reset"}
                      </button>
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      </div>

      <div className="grid grid-cols-1 gap-6 lg:grid-cols-2">
        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <h3 className="mb-3 text-sm font-semibold text-slate-200">
            Recent Fault Classifications
          </h3>
          <div className="space-y-2 text-xs">
            {recovery.faults.map((f, idx) => (
              <div
                key={`${f.device_id}-${f.detected_at_ms}-${idx}`}
                className="rounded-lg border border-slate-800 bg-slate-950/60 p-3"
              >
                <div className="flex items-center justify-between">
                  <span className="font-mono font-semibold text-cyan-300">
                    {f.device_id}
                  </span>
                  <span className="rounded bg-rose-500/15 px-2 py-0.5 font-semibold text-rose-300">
                    {f.fault_type}
                  </span>
                </div>
                <div className="mt-1 text-slate-300">{f.detail}</div>
                <div className="mt-1 flex justify-between font-mono text-[11px] text-slate-500">
                  <span>streak={f.consecutive_count} code={f.error_code}</span>
                  <span>{formatDateTime(f.detected_at_ms)}</span>
                </div>
              </div>
            ))}
            {recovery.faults.length === 0 && (
              <div className="py-6 text-center text-slate-500">
                No faults recorded
              </div>
            )}
          </div>
        </div>

        <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <h3 className="mb-3 text-sm font-semibold text-slate-200">
            Recovery History
          </h3>
          <div className="space-y-2 text-xs">
            {recovery.records.map((r) => (
              <div
                key={`${r.attempt_id}-${r.started_at_ms}`}
                className="rounded-lg border border-slate-800 bg-slate-950/60 p-3"
              >
                <div className="flex items-center justify-between">
                  <span className="font-mono font-semibold text-cyan-300">
                    {r.device_id} (#{r.attempt_number})
                  </span>
                  <StatusBadge value={r.status} />
                </div>
                <div className="mt-1 text-slate-300">
                  Strategy: <span className="font-mono text-slate-100">{r.strategy}</span>{" "}
                  | Trigger: <span className="font-mono">{r.trigger_fault}</span>{" "}
                  | Backoff: <span className="font-mono">{r.backoff_ms}ms</span>
                </div>
                <div className="mt-1 text-slate-400">{r.notes}</div>
                <div className="mt-1 font-mono text-[11px] text-slate-500">
                  {formatDateTime(r.finished_at_ms || r.started_at_ms)}
                </div>
              </div>
            ))}
            {recovery.records.length === 0 && (
              <div className="py-6 text-center text-slate-500">
                No recovery attempts recorded
              </div>
            )}
          </div>
        </div>
      </div>
    </div>
  );
};
