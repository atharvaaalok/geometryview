// Programs that drive the viewer, over the launcher's /client WebSocket, and extensions inside a
// page the launcher opened, over /inside: the hub's sessions (Web/viewer/api/sessions.js, shared
// with a page that has no launcher), with what only a launcher does. A program presents the token
// run.json holds in `hello`, and may open a file by its path, in a page in the browser or in the
// Mac app, whose network service joins at /viewer by proving it holds the same token, once the
// launcher has proved it does (ADR 0020, decision 11).
// Pictures of other views from the Mac app are drawn by gcli. The person's order of programs is
// kept in their home (order.mjs), and so are packages (packages.mjs), what the programs the
// launcher starts are (runner.mjs), and each extension's storage.

import { createHmac, randomBytes, timingSafeEqual } from "node:crypto";
import { mkdir, readFile, realpath, rename, stat, writeFile } from "node:fs/promises";
import { basename, join, resolve } from "node:path";
import { ProgramOrder } from "./order.mjs";
import { shared } from "./shared.mjs";

const hub = await import(shared("api/sessions.js"));
export const { Codes, kEvents, kProtocol, kProtocol2, ProtocolError, welcome } = hub;

const sameToken = (given, token) => {
  if (typeof given !== "string" || given.length !== token.length) return false;
  return timingSafeEqual(Buffer.from(given), Buffer.from(token));
};

/// Proof that `who` ("launcher" or "viewer") holds the token, for a challenge: HMAC-SHA256 under
/// the token, of who and the challenge, in hex. The token itself never crosses.
export const proofOf = (token, who, challenge) => createHmac("sha256", token).update(`${who}:${challenge}`).digest("hex");

export class Clients extends hub.Sessions {
  #bridge;
  #token;
  #version;
  #grant;
  #launch;
  #launchApp;

  /// `bridge` reaches the viewers; `token` is what clients and the Mac app must present;
  /// `grant(path)` lets a page fetch a file; `launch()` opens a page when none is connected;
  /// `launchApp(target)`, on a Mac with the app, opens a file or URL in it, which grants its
  /// sandbox the file; `renderNative(path, view)` pictures a file with gcli, where it is built;
  /// `opened(path, add)` hears of each file a client opened; `home` keeps the person's order, and
  /// extensions' storage. `packages` (packages.mjs) and `runner` (runner.mjs), where this launcher
  /// runs the person's packages.
  constructor({ bridge, token, version, grant, launch = async () => {}, launchApp = null, renderNative = null,
                opened = () => {}, home = null, packages = null, runner = null, methods = {} }) {
    let self = null;
    super({
      bridge, version, launch, renderNative, order: new ProgramOrder(home),
      // What failed with nothing waiting on it, for whoever is finding out why.
      warn: (text) => {
        if (process.env.GEOMETRYVIEW_DEBUG) process.stderr.write(`GeometryView: ${text}\n`);
      },
      authorise: (given) => {
        if (sameToken(given, token)) return true;
        const program = runner?.identify(given);
        return program ? { program } : false;
      },
      packages: packages && {
        of: (id) => {
          const entry = packages.get(id);
          return entry?.manifest && entry.enabled ? { id, manifest: entry.manifest } : null;
        },
        read: async (id, path) => packages.read(id, path),
      },
      storage: home && {
        read: (id) => readStorage(home, id),
        write: (id, values) => writeStorage(home, id, values),
      },
      // The person's programs (the CLI, the MCP tools) list and start packages' programs.
      methods: runner ? {
        ...methods,
        "programs.list": () => ({ programs: runner.list() }),
        "programs.start": async (params) => {
          await runner.start(String(params.id ?? ""));
          return { programs: runner.list() };
        },
        "programs.stop": async (params) => {
          await runner.stop(String(params.id ?? ""));
          return { programs: runner.list() };
        },
      } : {},
      // The packages' programs: their commands show before they run, and pressing one starts it.
      programs: runner && {
        list: () => runner.list(),
        start: (id) => runner.start(id),
        stop: (id) => runner.stop(id),
        note: (id, text) => runner.note(id, text),
      },
      // Programs that start once a model is open hear of one.
      watch: runner && {
        events: () => (runner.list().some((p) => p.state === "waiting") ? ["model"] : []),
        heard: (event, params) => {
          if (event === "model" && params?.files?.length > 0) {
            runner.modelOpened();
            self?.watchChanged();
          }
        },
      },
      open: async (params) => {
        await self.#openFile(params);
        opened(resolve(params.path), Boolean(params.add));
        runner?.modelOpened();
      },
    });
    self = this;
    this.#bridge = bridge;
    this.#token = token;
    this.#version = version;
    this.#grant = grant;
    this.#launch = launch;
    this.#launchApp = launchApp;
  }

  // A file by its path: where it was asked for; else where the viewer is; else the app, on a Mac
  // that has it.
  async #openFile(params) {
    if (typeof params.path !== "string") throw new ProtocolError(Codes.InvalidParams, "open needs a path.");
    const source = resolve(params.path);
    const info = await stat(source).catch(() => null);
    if (!info?.isFile()) throw new ProtocolError(Codes.InvalidParams, `There is no file at ${source}.`);
    if (!/\.(step|stp|stl|geoblob)$/i.test(source)) {
      throw new ProtocolError(Codes.InvalidParams, "Only STEP (.step, .stp) and STL (.stl) files can be opened.");
    }
    if (params.where !== undefined && params.where !== "app" && params.where !== "browser") {
      throw new ProtocolError(Codes.InvalidParams, "where is app or browser.");
    }
    const add = Boolean(params.add);
    const kind = params.where === "app" ? "mac" : params.where === "browser" ? "browser"
      : this.#bridge.kind ?? (this.#launchApp ? "mac" : "browser");
    if (kind === "mac") await this.#openInApp(source, add);
    else await this.#openInPage(source, info, add);
  }

  // Opens a file in a page in the browser, opening one if none is connected.
  async #openInPage(source, info, add) {
    if (!this.#bridge.has("browser")) await this.#launch();
    await this.#bridge.prefer("browser", 30_000);
    await this.#bridge.request("open", { url: this.#grant(source), name: basename(source), lastModified: info.mtimeMs,
                                         add, path: source }, { waitMs: 0, timeoutMs: 600_000 });
  }

  // Opens a file in the Mac app, asking it to join if it hasn't. The app is told to expect the
  // file, which then reaches it the usual way, granting its sandbox the file; it answers `opened`
  // once the file is in.
  async #openInApp(source, add) {
    if (!this.#launchApp) {
      throw new ProtocolError(Codes.NotOffered,
                              "No GeometryView app here can be driven by programs: that needs 0.8 or later. " +
                              "Open it in the browser.",
                              { where: ["browser"] });
    }
    if (!this.#bridge.has("mac")) await this.#launchApp("geometryview://connect");
    await this.#bridge.prefer("mac", 30_000);
    const path = await realpath(source);
    await this.#bridge.request("open", { path, name: basename(path), add }, { waitMs: 0 });
    await this.#launchApp(path);
    await this.#bridge.request("opened", { path }, { waitMs: 0, timeoutMs: 600_000 });
  }

  /// Takes the Mac app's connection, from its network service at /viewer, which is then a viewer
  /// requests go to, as a page is. Its hello brings a challenge: the launcher answers with its
  /// proof of the token in run.json (proofOf) and a challenge of its own, which the app's next
  /// hello answers with its proof. An app from before challenges says hello with the token itself,
  /// which is still taken.
  attachViewer(connection) {
    let challenge = null; // this launcher's, once the app's has been answered
    connection.onmessage = (text) => {
      let message = null;
      try {
        message = JSON.parse(text);
      } catch {
        // refused below
      }
      const params = message?.params ?? {};
      const id = typeof message?.id === "string" || Number.isFinite(message?.id) ? message.id : null;
      const hello = message?.method === "hello" && params.viewer?.surface === "mac";
      if (hello && challenge === null && typeof params.challenge === "string" &&
          /^[0-9a-f]{32,128}$/.test(params.challenge)) {
        challenge = randomBytes(32).toString("hex");
        connection.send(JSON.stringify({ jsonrpc: "2.0", id, result: {
          proof: proofOf(this.#token, "launcher", params.challenge), challenge } }));
        return;
      }
      const proven = challenge === null ? sameToken(params.token, this.#token)
        : sameToken(params.proof, proofOf(this.#token, "viewer", challenge));
      if (!hello || !proven || params.challenge !== undefined) {
        connection.send(JSON.stringify({ jsonrpc: "2.0", id, error: { code: Codes.NotAuthorised,
                                                                      message: "Say hello first, with the token." } }));
        connection.close(1008);
        return;
      }
      connection.send(JSON.stringify({ jsonrpc: "2.0", id, result: { protocol: kProtocol, version: this.#version } }));
      // The app may be older or newer than the launcher: what programs are offered is what it does.
      const version = typeof params.viewer.version === "string" && /^\d+\.\d+\.\d+$/.test(params.viewer.version)
        ? params.viewer.version.slice(0, 32) : null;
      this.#bridge.attach(connection, { kind: "mac", version });
    };
    connection.onclose = () => {};
  }

}

// An extension's storage: ~/.geometryview/storage/<id>.json, its owner's alone.
const storagePath = (home, id) => {
  if (!/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(id)) throw new ProtocolError(Codes.InvalidParams, "That id keeps nothing.");
  return join(home, "storage", `${id}.json`);
};

/// What `id` keeps: `{}` before it has kept anything. A file that can't be read or isn't an object
/// is an error, and is left as it is, never taken for none and written over.
export async function readStorage(home, id) {
  const path = storagePath(home, id);
  let text;
  try {
    text = await readFile(path, "utf8");
  } catch (error) {
    if (error.code === "ENOENT") return {};
    throw new ProtocolError(Codes.Internal, `Its storage can't be read (${error.code ?? error.message}); it is left as it is.`);
  }
  let kept;
  try {
    kept = JSON.parse(text);
  } catch {
    kept = null;
  }
  if (!kept || typeof kept !== "object" || Array.isArray(kept)) {
    throw new ProtocolError(Codes.Internal, `Its storage, ${path}, isn't a JSON object; it is left as it is.`);
  }
  return kept;
}

export async function writeStorage(home, id, values) {
  const path = storagePath(home, id);
  await mkdir(join(home, "storage"), { recursive: true, mode: 0o700 });
  const temporary = `${path}.${randomBytes(4).toString("hex")}.tmp`;
  await writeFile(temporary, JSON.stringify(values), { mode: 0o600 });
  await rename(temporary, path);
}
