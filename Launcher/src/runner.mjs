// The programs the launcher starts (ADR 0023, decision 7): each enabled package's outside program
// for this platform, started as its manifest asks (`start`): once enabled, once a model is open,
// or when asked. Each is given a token of its own in its environment, with the launcher's port,
// so it needn't read run.json, and the hub knows it by its package's id. Its output goes to
// ~/.geometryview/logs/<id>.log. The launcher stops them all as it stops.

import { spawn as nodeSpawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { accessSync, closeSync, constants, existsSync, mkdirSync, openSync, realpathSync, writeSync } from "node:fs";
import { join, resolve, sep } from "node:path";
import { shared } from "./shared.mjs";

const { outsideFor, platformKey } = await import(shared("api/manifest.js"));

const kLogBytes = 4 << 20;
const kCrashes = 3; // in kCrashWindowMs, and it is left stopped
const kCrashWindowMs = 5 * 60_000;
const kRestartMs = 2000; // after a crash, and the next
const kStopMs = 3000;
// What a program from a catalogue is given of the launcher's environment: what programs need to
// run, and none of the person's tokens and keys. One the person linked from a folder of their own
// gets it all, as their own programs do.
const kEnvironment = new RegExp("^(PATH|HOME|USER|LOGNAME|SHELL|LANG|LANGUAGE|LC_[A-Z]+|TZ|TMPDIR|TEMP|TMP|TERM|" +
  "SystemRoot|SystemDrive|windir|ComSpec|PATHEXT|USERPROFILE|APPDATA|LOCALAPPDATA|ProgramData|ProgramFiles|" +
  "ProgramFiles\\(x86\\)|HOMEDRIVE|HOMEPATH|NUMBER_OF_PROCESSORS|PROCESSOR_ARCHITECTURE|GEOMETRYVIEW_[A-Z_]+)$", "i");

export class Runner {
  #packages;
  #home;
  #port;
  #platform;
  #spawn;
  #env;
  #restartMs;
  #modelOpen = false;
  #programs = new Map(); // id to { id, name, version, start, token, child, state, why, crashes, stopping, done }
  #tokens = new Map(); // token to id
  #closed = false;
  #telling = null;
  /// Called, a moment after, as programs start, stop, end or fail: the hub shows their state.
  onchange = null;

  /// `packages` is the store (packages.mjs); `home` the launcher's folder; `port` where programs
  /// connect. `spawn`, `env` and `restartMs` are Node's and its own, unless a test gives others.
  constructor({ packages, home, port, platform = platformKey(process.platform, process.arch), spawn = nodeSpawn,
                env = process.env, restartMs = kRestartMs }) {
    this.#restartMs = restartMs;
    this.#packages = packages;
    this.#home = home;
    this.#port = port;
    this.#platform = platform;
    this.#spawn = spawn;
    this.#env = env;
  }

  /// The program a token was given to: `{ id, name, version, hooks }`, or null.
  identify(token) {
    const id = typeof token === "string" ? this.#tokens.get(token) : undefined;
    const program = id ? this.#programs.get(id) : null;
    return program && program.token === token
      ? { id, name: program.name, version: program.version, hooks: program.hooks } : null;
  }

  /// The installed packages' outside programs, and how each is: `{ id, name, version, start,
  /// enabled, state, why, pid, log }`, state one of running, stopped, exited, failed or waiting.
  list() {
    return this.#packages.list().flatMap((entry) => {
      const outside = outsideFor(entry.manifest, this.#platform);
      if (!outside && !(entry.problems.length > 0 && this.#programs.has(entry.id))) return [];
      const program = this.#programs.get(entry.id);
      const state = program?.state ?? (!entry.enabled ? "disabled" : outside?.start === "asked" ? "stopped"
        : outside?.start === "model" && !this.#modelOpen ? "waiting" : "stopped");
      return [{ id: entry.id, name: entry.manifest?.name ?? entry.id, version: entry.version,
                start: outside?.start ?? "enabled", enabled: entry.enabled, state, why: program?.why ?? "",
                ...(program?.child?.pid && program.state === "running" ? { pid: program.child.pid } : {}),
                log: this.#log(entry.id) }];
    });
  }

  /// A model is open in the viewer: programs that wait for one start.
  modelOpened() {
    if (this.#modelOpen) return;
    this.#modelOpen = true;
    this.reconcile();
    this.#changed();
  }

  /// Starts and stops programs to match what is installed and enabled now.
  reconcile() {
    if (this.#closed) return;
    const wanted = new Map();
    for (const entry of this.#packages.list()) {
      const outside = entry.enabled ? outsideFor(entry.manifest, this.#platform) : null;
      if (outside) wanted.set(entry.id, { entry, outside });
    }
    for (const [id, program] of this.#programs) {
      const want = wanted.get(id);
      const changed = !want || want.entry.version !== program.version || want.entry.folder !== program.folder;
      if (changed && (program.state === "running" || program.state === "restarting")) this.#stop(program, "");
      if (changed) {
        this.#programs.delete(id);
        this.#changed();
      }
    }
    for (const [id, { entry, outside }] of wanted) {
      const program = this.#programs.get(id);
      if (program) continue; // running, or ended this run: started again only when asked
      if (outside.start === "enabled" || (outside.start === "model" && this.#modelOpen)) this.#run(entry, outside);
    }
  }

  /// Starts a program the person asked for, whatever its manifest's `start`. Resolves once it has
  /// started; rejects, saying why, if it can't.
  async start(id) {
    const entry = this.#packages.get(id);
    if (!entry) throw new Error(`There is no package ${id} installed.`);
    if (!entry.manifest) throw new Error(`${id} can't run: ${entry.problems.join(" ")}`);
    if (!entry.enabled) throw new Error(`${entry.manifest.name} is disabled.`);
    const outside = outsideFor(entry.manifest, this.#platform);
    if (!outside) throw new Error(`${entry.manifest.name} has no program for ${this.#platform}.`);
    const program = this.#programs.get(id);
    if (program?.state === "running") return;
    if (program) this.#programs.delete(id);
    this.#run(entry, outside);
    const now = this.#programs.get(id);
    await now?.started;
    if (now?.state === "failed") throw new Error(now.why);
  }

  /// Stops a program, as the person asked: it stays stopped until asked again. Resolves once it
  /// has ended.
  async stop(id) {
    const program = this.#programs.get(id);
    if (!program || (program.state !== "running" && program.state !== "restarting")) return;
    this.#stop(program, "");
    let waited;
    await Promise.race([program.ended, new Promise((resolve) => { waited = setTimeout(resolve, kStopMs + 1000); })]);
    clearTimeout(waited);
  }

  /// Stops every program, as the launcher stops: at once, as it may be exiting.
  close() {
    this.#closed = true;
    for (const program of this.#programs.values()) this.#stop(program, "", { now: true });
  }

  #log(id) {
    return join(this.#home, "logs", `${id}.log`);
  }

  /// A line about program `id` from the launcher, such as why its connection closed: in its log,
  /// and its why, which the Programs view shows.
  note(id, text) {
    const program = this.#programs.get(id);
    if (!program) return;
    program.why = text;
    program.note?.(`\n${new Date().toISOString()} GeometryView: ${text}\n`);
    this.#changed();
  }

  // Tells the owner, once for a burst of changes.
  #changed() {
    if (this.#telling || this.#closed) return;
    this.#telling = setTimeout(() => {
      this.#telling = null;
      if (!this.#closed) this.onchange?.();
    }, 20);
    this.#telling.unref?.();
  }

  #run(entry, outside, crashes = []) {
    const token = randomBytes(16).toString("hex");
    const program = { id: entry.id, name: entry.manifest.name, version: entry.version, folder: entry.folder,
                      start: outside.start, hooks: entry.manifest.contributes.hooks, token, child: null,
                      state: "running", why: "", crashes, stopping: false };
    program.ended = new Promise((resolve) => { program.end = resolve; });
    this.#programs.set(entry.id, program);
    this.#changed();
    let command = outside.command;
    try {
      if (command === "node") {
        command = process.execPath; // the launcher's own, whatever the PATH
      } else if (command.includes("/")) {
        const root = realpathSync(entry.folder);
        command = resolve(root, command);
        if (!existsSync(command) || !realpathSync(command).startsWith(root + sep)) {
          throw new Error(`Its command, ${outside.command}, is not a file in the package.`);
        }
        try {
          accessSync(command, constants.X_OK);
        } catch {
          throw new Error(`Its command, ${outside.command}, can't be run: its package doesn't mark it as a ` +
                          "program (chmod +x it before packing).");
        }
      } else if (entry.catalogue) {
        throw new Error(`Its command, ${command}, is a name on the PATH, which a package from a catalogue may not run.`);
      } else if (entry.paths?.[command]) {
        // Where it was found on the person's PATH as it was added.
        const found = entry.paths[command];
        try {
          accessSync(found, constants.X_OK);
        } catch {
          throw new Error(`Its command, ${found}, is gone: add it again to look for ${command} on your PATH.`);
        }
        command = found;
      } else {
        // Kept before 0.12, which recorded no place for it: looked for on the PATH now, as one is
        // as it is added, never in a folder relative to where it starts, and kept where found.
        const found = this.#packages.locate(entry.id, command);
        if (!found) {
          throw new Error(`Its command, ${command}, isn't on your PATH: install it, or put its folder on your PATH, ` +
                          "and add it again.");
        }
        command = found;
      }
    } catch (error) {
      program.state = "failed";
      program.why = error.message;
      program.end();
      return;
    }
    mkdirSync(join(this.#home, "logs"), { recursive: true, mode: 0o700 });
    let log = -1;
    try {
      log = openSync(this.#log(entry.id), "w", 0o600);
      writeSync(log, `${new Date().toISOString()} ${entry.manifest.name} ${entry.version}: ` +
                     `${[outside.command, ...outside.args].join(" ")}\n`);
    } catch {
      log = -1;
    }
    let written = 0;
    const write = (chunk) => {
      if (log < 0 || written > kLogBytes) return;
      written += chunk.length;
      try {
        writeSync(log, written > kLogBytes ? "\n(cut: a log keeps 4 MB)\n" : chunk);
      } catch {
        // the disk, full: the program runs on
      }
    };
    let child;
    try {
      child = this.#spawn(command, outside.args, {
        cwd: entry.folder,
        env: { ...(entry.linked ? this.#env : Object.fromEntries(Object.entries(this.#env).filter(([key]) => kEnvironment.test(key)))),
               GEOMETRYVIEW_PROGRAM: entry.id, GEOMETRYVIEW_TOKEN: token,
               GEOMETRYVIEW_PORT: String(this.#port), GEOMETRYVIEW_HOME: this.#home },
        stdio: ["ignore", "pipe", "pipe"],
        windowsHide: true,
      });
    } catch (error) {
      program.state = "failed";
      program.why = `It could not start: ${error.message}`;
      if (log >= 0) closeSync(log);
      program.end();
      return;
    }
    program.child = child;
    program.started = new Promise((resolve) => {
      child.once("spawn", resolve);
      child.once("error", resolve);
    });
    this.#tokens.set(token, entry.id);
    child.stdout?.on("data", write);
    child.stderr?.on("data", write);
    program.note = write;
    let ended = false;
    const end = (code, signal, failure) => {
      if (ended) return;
      ended = true;
      this.#tokens.delete(token);
      clearTimeout(program.killer);
      program.end();
      this.#changed();
      if (log >= 0) {
        write(`\n${new Date().toISOString()} ended: ${failure ?? (signal ? `signal ${signal}` : `code ${code}`)}\n`);
        closeSync(log);
        log = -1;
      }
      if (this.#programs.get(program.id) !== program) return;
      if (program.stopping) {
        program.state = "stopped";
        return;
      }
      if (code === 0 && !failure) {
        program.state = "exited";
        return;
      }
      // One that could not start won't the next time either.
      if (failure) {
        program.state = "failed";
        program.why = `${failure} See ${this.#log(program.id)}.`;
        return;
      }
      const now = Date.now();
      program.crashes = [...program.crashes.filter((t) => now - t < kCrashWindowMs), now];
      const shown = failure ?? (signal ? `It was stopped by ${signal}.` : `It ended with code ${code}.`);
      if (program.crashes.length >= kCrashes || this.#closed) {
        program.state = "failed";
        program.why = `${shown} It stopped ${program.crashes.length} times in 5 minutes, so it is left stopped: ` +
                      `see ${this.#log(program.id)}.`;
        return;
      }
      program.state = "restarting";
      program.why = shown;
      program.restart = setTimeout(() => {
        if (this.#programs.get(program.id) !== program || program.state !== "restarting" || this.#closed) return;
        const fresh = this.#packages.get(program.id);
        const outsideNow = fresh?.enabled ? outsideFor(fresh.manifest, this.#platform) : null;
        if (outsideNow) this.#run(fresh, outsideNow, program.crashes);
        else this.#programs.delete(program.id);
      }, this.#restartMs);
      program.restart.unref?.();
    };
    child.on("error", (error) => end(null, null, `It could not start: ${error.message}`));
    child.on("exit", (code, signal) => end(code, signal));
  }

  #stop(program, why, { now = false } = {}) {
    program.stopping = true;
    program.why = why;
    clearTimeout(program.restart);
    if (program.state === "restarting") {
      program.state = "stopped";
      this.#changed();
      return;
    }
    const child = program.child;
    if (!child || child.exitCode !== null || child.signalCode !== null) {
      program.state = "stopped";
      this.#changed();
      return;
    }
    try {
      child.kill("SIGTERM");
    } catch {
      // gone already
    }
    if (!now) {
      program.killer = setTimeout(() => {
        try {
          if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
        } catch {
          // gone
        }
      }, kStopMs);
      program.killer.unref?.();
    }
  }
}
