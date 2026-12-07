// The login item (ADR 0023, decision 7): `geometryview service on` keeps a launcher running for
// the person, from when they log in, so their programs, extensions and the Mac app find one. A
// LaunchAgent on the Mac, a systemd user service on Linux. Off by default; `off` takes it away.
//
// The launcher it runs is this one, by the paths it has now: Node's and this package's. One run
// from npx's cache, which npm may clear, is refused: install it first.

import { execFile } from "node:child_process";
import { existsSync, mkdirSync, rmSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

export const kLabel = "com.aalok.geometryview.launcher";
const kUnit = "geometryview.service";

const run = (command, args) => new Promise((done) => {
  execFile(command, args, (error, stdout, stderr) => done({ code: error ? (error.code ?? 1) : 0, stdout, stderr }));
});

/// What the service runs: Node and this package's command, with `--service`.
export function serviceCommand({ node = process.execPath,
                                 bin = resolve(dirname(fileURLToPath(import.meta.url)), "../bin/geometryview.mjs") } = {}) {
  return [node, bin, "--service"];
}

const escape = (text) => text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");

/// The LaunchAgent's property list.
export function launchAgent({ command, environment, log }) {
  const strings = (list) => list.map((item) => `    <string>${escape(item)}</string>`).join("\n");
  const variables = Object.entries(environment)
    .map(([key, value]) => `    <key>${escape(key)}</key>\n    <string>${escape(value)}</string>`).join("\n");
  return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<!-- GeometryView's launcher, kept running: geometryview service on. Take it away with
     geometryview service off. -->
<plist version="1.0">
<dict>
  <key>Label</key>
  <string>${kLabel}</string>
  <key>ProgramArguments</key>
  <array>
${strings(command)}
  </array>
  <key>EnvironmentVariables</key>
  <dict>
${variables}
  </dict>
  <key>RunAtLoad</key>
  <true/>
  <key>KeepAlive</key>
  <dict>
    <key>SuccessfulExit</key>
    <false/>
  </dict>
  <key>ThrottleInterval</key>
  <integer>10</integer>
  <key>StandardOutPath</key>
  <string>${escape(log)}</string>
  <key>StandardErrorPath</key>
  <string>${escape(log)}</string>
</dict>
</plist>
`;
}

/// The systemd user unit.
export function systemdUnit({ command, environment }) {
  const quoted = (text) => `"${text.replace(/\\/g, "\\\\").replace(/"/g, '\\"')}"`;
  return `# GeometryView's launcher, kept running: geometryview service on. Take it away with
# geometryview service off.
[Unit]
Description=GeometryView's launcher

[Service]
ExecStart=${command.map(quoted).join(" ")}
${Object.entries(environment).map(([key, value]) => `Environment=${quoted(`${key}=${value}`)}`).join("\n")}
Restart=on-failure
RestartSec=10

[Install]
WantedBy=default.target
`;
}

/// The service's places and tools on this computer. Tests give their own.
export function serviceHost({ platform = process.platform, home = homedir(), uid = process.getuid?.() ?? 0,
                              launchctl = "launchctl", systemctl = "systemctl", exec = run } = {}) {
  return {
    platform,
    uid,
    agent: join(home, "Library/LaunchAgents", `${kLabel}.plist`),
    unit: join(process.env.XDG_CONFIG_HOME ?? join(home, ".config"), "systemd/user", kUnit),
    launchctl: (...args) => exec(launchctl, args),
    systemctl: (...args) => exec(systemctl, ["--user", ...args]),
  };
}

/// Turns the service on: writes it, and starts it now. Returns what to tell the person.
export async function serviceOn({ host = serviceHost(), command = serviceCommand(), launcherHome, path = process.env.PATH } = {}) {
  if (command.some((part) => /[\\/]_npx[\\/]/.test(part))) {
    throw new Error("This launcher runs from npx's cache, which npm may clear. Install it first, " +
                    "npm install -g geometryview, then run geometryview service on.");
  }
  const environment = { PATH: path ?? "/usr/bin:/bin", ...(launcherHome ? { GEOMETRYVIEW_HOME: launcherHome } : {}) };
  if (host.platform === "darwin") {
    const log = join(launcherHome ?? join(homedir(), ".geometryview"), "logs", "launcher.log");
    mkdirSync(dirname(log), { recursive: true, mode: 0o700 });
    mkdirSync(dirname(host.agent), { recursive: true });
    await host.launchctl("bootout", `gui/${host.uid}/${kLabel}`); // an earlier one, if any
    writeFileSync(host.agent, launchAgent({ command, environment, log }), { mode: 0o644 });
    const started = await host.launchctl("bootstrap", `gui/${host.uid}`, host.agent);
    if (started.code !== 0) throw new Error(`launchctl could not start it: ${started.stderr.trim() || started.code}`);
    return `GeometryView's launcher now runs from when you log in (${host.agent}).`;
  }
  if (host.platform === "linux") {
    mkdirSync(dirname(host.unit), { recursive: true });
    writeFileSync(host.unit, systemdUnit({ command, environment }), { mode: 0o644 });
    await host.systemctl("daemon-reload");
    const started = await host.systemctl("enable", "--now", kUnit);
    if (started.code !== 0) throw new Error(`systemctl could not start it: ${started.stderr.trim() || started.code}`);
    return `GeometryView's launcher now runs from when you log in (${host.unit}).`;
  }
  throw new Error("The service is offered on macOS and Linux.");
}

/// Turns the service off: stops it, and takes it away. Returns what to tell the person.
export async function serviceOff({ host = serviceHost() } = {}) {
  if (host.platform === "darwin") {
    const had = existsSync(host.agent);
    await host.launchctl("bootout", `gui/${host.uid}/${kLabel}`);
    rmSync(host.agent, { force: true });
    return had ? "GeometryView's launcher no longer runs from when you log in." : "The service was off.";
  }
  if (host.platform === "linux") {
    const had = existsSync(host.unit);
    await host.systemctl("disable", "--now", kUnit);
    rmSync(host.unit, { force: true });
    await host.systemctl("daemon-reload");
    return had ? "GeometryView's launcher no longer runs from when you log in." : "The service was off.";
  }
  throw new Error("The service is offered on macOS and Linux.");
}

/// Whether the service is on, and running: `{ on, running, where }`.
export async function serviceStatus({ host = serviceHost() } = {}) {
  if (host.platform === "darwin") {
    const on = existsSync(host.agent);
    const loaded = on && (await host.launchctl("print", `gui/${host.uid}/${kLabel}`));
    return { on, running: Boolean(loaded && loaded.code === 0 && /state = running/.test(loaded.stdout)), where: host.agent };
  }
  if (host.platform === "linux") {
    const on = existsSync(host.unit);
    const active = on && (await host.systemctl("is-active", kUnit));
    return { on, running: Boolean(active && active.stdout.trim() === "active"), where: host.unit };
  }
  return { on: false, running: false, where: null };
}
