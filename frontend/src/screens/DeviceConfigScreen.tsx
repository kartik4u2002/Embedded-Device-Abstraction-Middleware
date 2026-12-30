import React, { useEffect, useState } from "react";
import { ApiError, edmApi } from "../services/api";
import { DEMO_DEFAULT_POLICY } from "../services/demoData";
import { DevicePolicyConfig, DeviceSnapshot } from "../types/edm";

interface Props {
  devices: DeviceSnapshot[];
  adminToken: string;
  demoMode: boolean;
  onRefresh: () => Promise<void>;
}

export const DeviceConfigScreen: React.FC<Props> = ({
  devices,
  adminToken,
  demoMode,
  onRefresh,
}) => {
  const [selectedId, setSelectedId] = useState("");
  const [form, setForm] = useState<DevicePolicyConfig>(DEMO_DEFAULT_POLICY);
  const [saving, setSaving] = useState(false);
  const [feedback, setFeedback] = useState<{ ok: boolean; text: string } | null>(
    null
  );

  useEffect(() => {
    if (!selectedId && devices.length > 0) {
      setSelectedId(devices[0].device_id);
    }
  }, [devices, selectedId]);

  useEffect(() => {
    if (!selectedId) return;
    if (demoMode) {
      setForm(DEMO_DEFAULT_POLICY);
      return;
    }
    edmApi
      .getDevice(selectedId)
      .then((res) => setForm(res.config))
      .catch(() => {});
  }, [selectedId, demoMode]);

  const validateLocal = (c: DevicePolicyConfig): string | null => {
    if (c.monitor_interval_ms < 100 || c.monitor_interval_ms > 3600000) {
      return "Monitoring interval must be between 100 ms and 3,600,000 ms.";
    }
    if (c.comm_timeout_ms < 10 || c.comm_timeout_ms > 60000) {
      return "Communication timeout must be between 10 ms and 60,000 ms.";
    }
    if (c.max_retry_attempts < 0 || c.max_retry_attempts > 20) {
      return "Max retries must be between 0 and 20.";
    }
    if (c.recovery_max_backoff_ms < c.recovery_base_backoff_ms) {
      return "Max backoff must be >= Base backoff.";
    }
    if (c.recovery_jitter_pct < 0 || c.recovery_jitter_pct > 50) {
      return "Jitter % must be between 0 and 50.";
    }
    if (c.fault_threshold < 1 || c.fault_threshold > 100) {
      return "Fault threshold must be between 1 and 100.";
    }
    return null;
  };

  const handleSubmit = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!selectedId) return;

    const valErr = validateLocal(form);
    if (valErr) {
      setFeedback({ ok: false, text: valErr });
      return;
    }

    setSaving(true);
    setFeedback(null);
    try {
      if (demoMode) {
        setFeedback({
          ok: true,
          text: `[DEMO] Saved configuration for ${selectedId}`,
        });
        return;
      }
      const updated = await edmApi.configureDevice(selectedId, form, adminToken);
      setForm(updated);
      setFeedback({
        ok: true,
        text: `Applied and persisted policy to ${selectedId} via IPC + SQLite.`,
      });
      await onRefresh();
    } catch (err) {
      const msg =
        err instanceof ApiError
          ? `HTTP ${err.status}: ${err.message}`
          : err instanceof Error
            ? err.message
            : "Failed to update configuration";
      setFeedback({ ok: false, text: msg });
    } finally {
      setSaving(false);
    }
  };

  return (
    <div className="mx-auto max-w-3xl space-y-6">
      <div className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <label className="block text-xs font-semibold uppercase text-slate-400">
          Target Device
        </label>
        <select
          value={selectedId}
          onChange={(e) => setSelectedId(e.target.value)}
          className="mt-2 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-cyan-300"
        >
          {devices.map((d) => (
            <option key={d.device_id} value={d.device_id}>
              {d.device_id} — {d.name} ({d.type})
            </option>
          ))}
        </select>
      </div>

      {feedback && (
        <div
          className={`rounded-xl border p-4 text-sm ${
            feedback.ok
              ? "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
              : "border-rose-500/40 bg-rose-500/10 text-rose-200"
          }`}
        >
          {feedback.text}
        </div>
      )}

      <form
        onSubmit={(e) => void handleSubmit(e)}
        className="space-y-5 rounded-xl border border-slate-800 bg-slate-900/70 p-6"
      >
        <h3 className="text-sm font-semibold text-slate-200">
          Monitoring & Recovery Policy Parameters
        </h3>

        <div className="grid grid-cols-1 gap-4 md:grid-cols-2">
          <div>
            <label className="block text-xs text-slate-400">
              Monitoring Interval (ms, 100..3600000)
            </label>
            <input
              type="number"
              value={form.monitor_interval_ms}
              onChange={(e) =>
                setForm({ ...form, monitor_interval_ms: Number(e.target.value) })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Communication Timeout (ms, 10..60000)
            </label>
            <input
              type="number"
              value={form.comm_timeout_ms}
              onChange={(e) =>
                setForm({ ...form, comm_timeout_ms: Number(e.target.value) })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Max Retry Attempts (0..20)
            </label>
            <input
              type="number"
              value={form.max_retry_attempts}
              onChange={(e) =>
                setForm({ ...form, max_retry_attempts: Number(e.target.value) })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Fault Threshold (consecutive failures, 1..100)
            </label>
            <input
              type="number"
              value={form.fault_threshold}
              onChange={(e) =>
                setForm({ ...form, fault_threshold: Number(e.target.value) })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Base Recovery Backoff (ms, 50..300000)
            </label>
            <input
              type="number"
              value={form.recovery_base_backoff_ms}
              onChange={(e) =>
                setForm({
                  ...form,
                  recovery_base_backoff_ms: Number(e.target.value),
                })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Max Recovery Backoff (ms, 50..300000)
            </label>
            <input
              type="number"
              value={form.recovery_max_backoff_ms}
              onChange={(e) =>
                setForm({
                  ...form,
                  recovery_max_backoff_ms: Number(e.target.value),
                })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div>
            <label className="block text-xs text-slate-400">
              Recovery Jitter (%, 0..50)
            </label>
            <input
              type="number"
              value={form.recovery_jitter_pct}
              onChange={(e) =>
                setForm({ ...form, recovery_jitter_pct: Number(e.target.value) })
              }
              className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-2 font-mono text-sm text-slate-100"
            />
          </div>

          <div className="flex items-center gap-3 pt-5">
            <input
              id="rec-enabled"
              type="checkbox"
              checked={form.recovery_enabled}
              onChange={(e) =>
                setForm({ ...form, recovery_enabled: e.target.checked })
              }
              className="h-4 w-4 rounded border-slate-600 bg-slate-950 text-cyan-500"
            />
            <label htmlFor="rec-enabled" className="text-sm text-slate-200">
              Enable Automatic Recovery Engine
            </label>
          </div>
        </div>

        <div className="flex justify-end border-t border-slate-800 pt-4">
          <button
            type="submit"
            disabled={saving || !selectedId}
            className="rounded-lg bg-cyan-500 px-4 py-2 text-sm font-semibold text-slate-950 transition hover:bg-cyan-400 disabled:opacity-50"
          >
            {saving ? "Applying..." : "Apply Policy to Middleware"}
          </button>
        </div>
      </form>
    </div>
  );
};
