import React, { useState } from "react";
import {
  Activity,
  AlertTriangle,
  Cpu,
  HardDrive,
  ListChecks,
  RefreshCw,
  Settings,
  Terminal,
} from "lucide-react";
import { useMiddlewareStream } from "./hooks/useMiddlewareStream";
import { DeviceConfigScreen } from "./screens/DeviceConfigScreen";
import { DeviceMonitoringScreen } from "./screens/DeviceMonitoringScreen";
import { DeviceRegistryScreen } from "./screens/DeviceRegistryScreen";
import { EventManagementScreen } from "./screens/EventManagementScreen";
import { FaultRecoveryScreen } from "./screens/FaultRecoveryScreen";
import { SystemDiagnosticsScreen } from "./screens/SystemDiagnosticsScreen";
import { SystemOverviewScreen } from "./screens/SystemOverviewScreen";

type ScreenKey =
  | "overview"
  | "registry"
  | "monitoring"
  | "events"
  | "recovery"
  | "config"
  | "diagnostics";

const NAV_ITEMS: Array<{ key: ScreenKey; label: string; icon: React.ReactNode }> = [
  { key: "overview", label: "System Overview", icon: <Cpu className="h-4 w-4" /> },
  { key: "registry", label: "Device Registry", icon: <HardDrive className="h-4 w-4" /> },
  { key: "monitoring", label: "Device Monitoring", icon: <Activity className="h-4 w-4" /> },
  { key: "events", label: "Event Management", icon: <ListChecks className="h-4 w-4" /> },
  { key: "recovery", label: "Faults & Recovery", icon: <AlertTriangle className="h-4 w-4" /> },
  { key: "config", label: "Configuration", icon: <Settings className="h-4 w-4" /> },
  { key: "diagnostics", label: "Diagnostics", icon: <Terminal className="h-4 w-4" /> },
];

export function App() {
  const [screen, setScreen] = useState<ScreenKey>("overview");
  const [demoMode, setDemoMode] = useState(false);
  const [adminToken, setAdminToken] = useState("edm-admin-dev-token");

  const stream = useMiddlewareStream(demoMode);
  const currentTitle = NAV_ITEMS.find((n) => n.key === screen)?.label ?? "";

  return (
    <div className="flex min-h-screen flex-col bg-slate-950 text-slate-100 lg:flex-row">
      <aside className="w-full border-b border-slate-800 bg-slate-900/90 p-4 lg:w-64 lg:border-b-0 lg:border-r">
        <div className="mb-6 flex items-center gap-2.5 px-2">
          <div className="flex h-8 w-8 items-center justify-center rounded-lg bg-cyan-500/20 font-mono text-sm font-bold text-cyan-300">
            EDM
          </div>
          <div>
            <div className="text-sm font-bold tracking-tight text-slate-100">
              Device Middleware
            </div>
            <div className="text-[11px] text-slate-400">Linux HAL & Daemon</div>
          </div>
        </div>

        <nav className="flex gap-1 overflow-x-auto lg:flex-col">
          {NAV_ITEMS.map((item) => {
            const active = screen === item.key;
            return (
              <button
                key={item.key}
                onClick={() => setScreen(item.key)}
                className={`flex shrink-0 items-center gap-2.5 rounded-lg px-3 py-2 text-left text-xs font-medium transition ${
                  active
                    ? "bg-cyan-500/15 text-cyan-300"
                    : "text-slate-400 hover:bg-slate-800 hover:text-slate-200"
                }`}
              >
                {item.icon}
                <span>{item.label}</span>
              </button>
            );
          })}
        </nav>

        <div className="mt-6 hidden space-y-3 border-t border-slate-800 pt-4 text-xs lg:block">
          <div>
            <label className="block text-[11px] uppercase text-slate-400">
              Admin Token
            </label>
            <input
              type="password"
              value={adminToken}
              onChange={(e) => setAdminToken(e.target.value)}
              className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 font-mono text-xs text-slate-200"
            />
          </div>

          <label className="flex cursor-pointer items-center justify-between rounded-lg border border-slate-800 bg-slate-950/60 px-3 py-2">
            <span className="text-slate-300">Demo Mode</span>
            <input
              type="checkbox"
              checked={demoMode}
              onChange={(e) => setDemoMode(e.target.checked)}
              className="h-4 w-4 accent-cyan-500"
            />
          </label>
        </div>
      </aside>

      <main className="flex-1 p-4 md:p-6">
        <header className="mb-6 flex flex-wrap items-center justify-between gap-4 border-b border-slate-800 pb-4">
          <div>
            <h1 className="text-lg font-bold text-slate-100">{currentTitle}</h1>
            <p className="text-xs text-slate-400">
              Unix Domain Socket IPC -&gt; FastAPI Gateway -&gt; React Telemetry Console
            </p>
          </div>

          <div className="flex flex-wrap items-center gap-3 text-xs">
            {demoMode && (
              <span className="rounded-full border border-amber-500/40 bg-amber-500/15 px-3 py-1 font-semibold text-amber-300">
                DEMO / SIMULATION MODE
              </span>
            )}
            <span
              className={`rounded-full border px-3 py-1 font-medium ${
                stream.daemonOnline
                  ? "border-emerald-500/40 bg-emerald-500/10 text-emerald-300"
                  : "border-rose-500/40 bg-rose-500/10 text-rose-300"
              }`}
            >
              Daemon: {stream.daemonOnline ? "Connected" : "Offline"}
            </span>
            {!demoMode && (
              <span
                className={`rounded-full border px-3 py-1 font-medium ${
                  stream.wsConnected
                    ? "border-cyan-500/40 bg-cyan-500/10 text-cyan-300"
                    : "border-slate-700 bg-slate-800 text-slate-400"
                }`}
              >
                WS: {stream.wsConnected ? "Live" : "Reconnecting"}
              </span>
            )}
            <button
              onClick={() => void stream.refreshNow()}
              className="inline-flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-900 px-3 py-1.5 text-slate-200 hover:bg-slate-800"
            >
              <RefreshCw className="h-3.5 w-3.5" />
              Refresh
            </button>
          </div>
        </header>

        {stream.error && !demoMode && (
          <div className="mb-5 flex flex-wrap items-center justify-between gap-3 rounded-xl border border-rose-500/40 bg-rose-500/10 px-4 py-3 text-xs text-rose-200">
            <span>
              Backend / Daemon unavailable ({stream.error}). Start{" "}
              <code className="font-mono">edm-daemon</code> &amp;{" "}
              <code className="font-mono">uvicorn api.app.main:app</code>, or enable Demo Mode.
            </span>
            <button
              onClick={() => setDemoMode(true)}
              className="rounded border border-amber-400/50 bg-amber-500/20 px-2.5 py-1 font-semibold text-amber-200 hover:bg-amber-500/30"
            >
              Enable Demo Mode
            </button>
          </div>
        )}

        {screen === "overview" && (
          <SystemOverviewScreen
            system={stream.system}
            devices={stream.devices}
            events={stream.events}
            recovery={stream.recovery}
          />
        )}
        {screen === "registry" && (
          <DeviceRegistryScreen
            devices={stream.devices}
            events={stream.events}
            demoMode={demoMode}
          />
        )}
        {screen === "monitoring" && (
          <DeviceMonitoringScreen
            devices={stream.devices}
            latencyHistory={stream.latencyHistory}
            demoMode={demoMode}
          />
        )}
        {screen === "events" && (
          <EventManagementScreen events={stream.events} devices={stream.devices} />
        )}
        {screen === "recovery" && (
          <FaultRecoveryScreen
            devices={stream.devices}
            recovery={stream.recovery}
            adminToken={adminToken}
            demoMode={demoMode}
            onRefresh={stream.refreshNow}
          />
        )}
        {screen === "config" && (
          <DeviceConfigScreen
            devices={stream.devices}
            adminToken={adminToken}
            demoMode={demoMode}
            onRefresh={stream.refreshNow}
          />
        )}
        {screen === "diagnostics" && (
          <SystemDiagnosticsScreen
            system={stream.system}
            devices={stream.devices}
            events={stream.events}
            telemetryHistory={stream.telemetryHistory}
            wsConnected={stream.wsConnected}
            daemonOnline={stream.daemonOnline}
            demoMode={demoMode}
          />
        )}
      </main>
    </div>
  );
}

export default App;
