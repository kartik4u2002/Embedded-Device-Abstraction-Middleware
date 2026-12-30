import React from "react";

const TONE_MAP: Record<string, string> = {
  ACTIVE: "bg-emerald-500/15 text-emerald-300 border-emerald-500/30",
  READY: "bg-cyan-500/15 text-cyan-300 border-cyan-500/30",
  INITIALIZING: "bg-sky-500/15 text-sky-300 border-sky-500/30",
  DISCOVERED: "bg-indigo-500/15 text-indigo-300 border-indigo-500/30",
  ERROR: "bg-rose-500/15 text-rose-300 border-rose-500/30",
  DISCONNECTED: "bg-slate-600/25 text-slate-300 border-slate-600/40",
  HEALTHY: "bg-emerald-500/15 text-emerald-300 border-emerald-500/30",
  DEGRADED: "bg-amber-500/15 text-amber-300 border-amber-500/30",
  CRITICAL: "bg-rose-500/15 text-rose-300 border-rose-500/30",
  OFFLINE: "bg-slate-600/25 text-slate-400 border-slate-600/40",
  INFO: "bg-sky-500/15 text-sky-300 border-sky-500/30",
  WARNING: "bg-amber-500/15 text-amber-300 border-amber-500/30",
  SUCCEEDED: "bg-emerald-500/15 text-emerald-300 border-emerald-500/30",
  FAILED: "bg-rose-500/15 text-rose-300 border-rose-500/30",
  SKIPPED: "bg-slate-600/25 text-slate-300 border-slate-600/40",
};

export const StatusBadge: React.FC<{ value: string }> = ({ value }) => {
  const cls =
    TONE_MAP[value] ?? "bg-slate-700/40 text-slate-200 border-slate-600/50";
  return (
    <span
      className={`inline-flex items-center rounded border px-2 py-0.5 text-[11px] font-semibold tracking-wide ${cls}`}
    >
      {value}
    </span>
  );
};
