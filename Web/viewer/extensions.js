// Extensions inside the viewer (ADR 0023, decision 4): each runs in a frame of its own with an
// opaque origin (extension-frame.html), in a Worker there, with the library api/inside.js gives
// it, and speaks geometryview.api/2 to the viewer's hub as a program outside does: through the
// launcher's hub on a page the launcher opened (its /inside WebSocket), or through the page's own
// (api/sessions.js) where there is no launcher, on the hosted site and the iPhone. Either way one
// hub keeps every program's and extension's sessions, so the person's order, hooks and keys are
// one.
//
// The page says hello for the extension, with its manifest's id and what the person granted it,
// and passes the rest along. Its network is the page's `fetch`, for the origins its manifest lists:
// none on this computer or its network, but for a package the person added from a folder of their
// own, or one started by hand. Nothing is made while no extension runs.

import { localOrigin } from "./api/manifest.js";
import { frameReady, frameSource } from "./frames.js";

const kMostModuleBytes = 8 << 20;
const kMostMessage = 16 << 20; // as the launcher's sockets take: characters, a byte or more each
const kMostFetchBytes = 64 << 20; // an answer, read as it comes, and a request's body
// What an extension's fetch may ask: these methods, and no header a browser keeps for itself.
const kFetchMethods = new Set(["GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"]);
const kForbiddenHeaders = new Set(["accept-charset", "accept-encoding", "access-control-request-headers",
  "access-control-request-method", "connection", "content-length", "cookie", "cookie2", "date", "dnt", "expect",
  "host", "keep-alive", "origin", "referer", "set-cookie", "te", "trailer", "transfer-encoding", "upgrade", "via"]);
const allowedHeader = (name) => !kForbiddenHeaders.has(name) && !name.startsWith("proxy-") && !name.startsWith("sec-");
const kMostOrigins = 64;
const kStartMs = 10_000;
// The pages an extension runs in, and its HTML panels show in (frames.js says how they load).
const kFrame = new URL("./extension-frame.html", import.meta.url).href;
const kPanel = new URL("./extension-panel.html", import.meta.url).href;

// An origin a manifest may list: https, or http on this computer.
function originOf(text) {
  try {
    const url = new URL(text);
    const local = ["localhost", "127.0.0.1", "[::1]"].includes(url.hostname);
    if (url.protocol !== "https:" && !(url.protocol === "http:" && local)) return null;
    return url.origin;
  } catch {
    return null;
  }
}

function base64(text) {
  const bytes = new TextEncoder().encode(text);
  let binary = "";
  for (let i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(binary);
}

export class ExtensionHost {
  #connect;
  #onStopped;
  #safe;
  #fetcher;
  #running = new Map(); // id to { extension, frame, port, connection, state, why, packaged }
  #worker = null; // the library's source, as a data: URL, read once
  #runs = Promise.resolve(); // the launcher's last word on its packages, carried out in turn

  /// `connect()` opens a connection to the hub: `send(text)`, `close()`, and `onmessage` and
  /// `onclose`, which the host sets. `onStopped(name, why)` tells the person an extension was
  /// stopped. `safe`: safe mode, where none runs. `fetcher(url, init)` reaches the network for
  /// an extension, once its origin is checked: the page's own `fetch`, or the Mac app's network
  /// service.
  constructor({ connect, onStopped = () => {}, safe = false, fetcher = (url, init) => fetch(url, init) }) {
    this.#connect = connect;
    this.#onStopped = onStopped;
    this.#safe = safe;
    this.#fetcher = fetcher;
  }

  /// The extensions run, and those stopped, with why.
  list() {
    return [...this.#running.values()].map(({ extension, state, why, packaged }) => ({
      id: extension.id, name: extension.name, version: extension.version, state, ...(why ? { why } : {}),
      ...(packaged ? { packaged } : {}),
    }));
  }

  /// Runs the packages the launcher says, `[{ id, name, version, module, permissions }]`, and stops
  /// those it said before and doesn't now. One already running as given runs on; one that changed
  /// starts again. Those started by hand are left as they are.
  run(packages) {
    this.#runs = this.#runs.then(() => this.#runPackages(Array.isArray(packages) ? packages : [])).catch(() => {});
    return this.#runs;
  }

  async #runPackages(packages) {
    const given = new Map(packages.filter((p) => typeof p?.id === "string").map((p) => [p.id, p]));
    const same = (entry, extension) => entry.extension.version === (extension.version ?? "") &&
      entry.extension.module === extension.module && entry.extension.own === (extension.own === true);
    for (const [id, entry] of this.#running) {
      const now = given.get(id);
      if (entry.packaged && (!now || !same(entry, now))) this.stop(id);
      if (entry.packaged && !now) this.#running.delete(id);
    }
    if (this.#safe) return;
    for (const extension of given.values()) {
      const entry = this.#running.get(extension.id);
      if (entry && (entry.state === "running" || entry.state === "starting") && same(entry, extension)) {
        entry.packaged = true;
        continue;
      }
      try {
        await this.start(extension, { packaged: true });
      } catch (error) {
        this.#onStopped(extension.name ?? extension.id, `It could not start: ${error?.message ?? error}`);
      }
    }
  }

  /// Runs an extension: `{ id, name, version, module, permissions: { network: [origins] }, own }`,
  /// its module the text of one ES module that exports `activate(viewer)`. Resolves once it has
  /// activated; throws, and leaves nothing running, if it can't. `packaged`: one of the person's
  /// packages, run as the launcher says (run()), which reaches an address on this computer or its
  /// network only if `own`, added from a folder of their own; one started by hand may.
  async start(given, { packaged = false } = {}) {
    if (this.#safe) throw new Error("Safe mode: no extension runs.");
    const extension = this.#checked(given, { packaged });
    if (this.#running.get(extension.id)?.state === "running") this.stop(extension.id);
    this.#worker ??= `data:text/javascript;base64,${base64(await (await fetch(new URL("./api/inside.js", import.meta.url))).text())}`;
    await Promise.all([frameReady(kFrame), frameReady(kPanel)]);
    const entry = { extension, frame: null, port: null, connection: null, state: "starting", why: "", packaged };
    this.#running.set(extension.id, entry);
    try {
      const welcome = await this.#hello(entry);
      await this.#run(entry, welcome);
      entry.state = "running";
    } catch (error) {
      this.#end(entry, "failed", String(error?.message ?? error));
      throw error;
    }
  }

  /// Moves every extension to another hub, as the Mac app's do when it joins a launcher or leaves
  /// it: each is started again there, since its session, and what it showed, were the old hub's.
  /// One whose session the old hub closed, as it went, moves too. `packages`: whether that hub
  /// keeps the person's packages, their files and storage. Where it doesn't, as the Mac app's own
  /// doesn't yet, the packaged ones stop, saying why, and start again where a launcher runs them.
  async moveTo(connect, { packages = true } = {}) {
    this.#connect = connect;
    const moving = [...this.#running.values()]
      .filter((entry) => entry.state === "running" || entry.state === "starting" ||
                         (entry.state === "stopped" && entry.closed));
    for (const { extension } of moving) this.stop(extension.id);
    for (const entry of moving) {
      if (entry.packaged && !packages) {
        entry.closed = false;
        entry.why = "It runs while GeometryView is joined to the launcher that keeps its package.";
        continue;
      }
      await this.start(entry.extension, { packaged: entry.packaged }).catch(() => {});
    }
  }

  /// Stops an extension: its session ends, and with it what it showed.
  stop(id) {
    const entry = this.#running.get(id);
    if (entry && (entry.state === "running" || entry.state === "starting")) this.#end(entry, "stopped", "");
  }

  #checked(given, { packaged }) {
    const text = (value, most) => (typeof value === "string" ? value.slice(0, most) : "");
    const id = text(given?.id, 128);
    if (!/^[A-Za-z0-9][A-Za-z0-9._-]*$/.test(id)) throw new Error("An extension needs an id: letters, digits and . _ -");
    if (typeof given.module !== "string" || given.module.length === 0) throw new Error("An extension needs its module's text.");
    if (given.module.length > kMostModuleBytes) throw new Error(`An extension's module is ${kMostModuleBytes >> 20} MB at most.`);
    const asked = Array.isArray(given.permissions?.network) ? given.permissions.network : [];
    const network = [];
    for (const origin of asked.slice(0, kMostOrigins)) {
      const checked = originOf(origin);
      if (!checked) throw new Error(`${origin} is not an origin an extension may reach: https, or http on this computer.`);
      network.push(checked);
    }
    return { id, name: text(given.name, 64) || id, version: text(given.version, 32), module: given.module,
             permissions: { network }, own: !packaged || given.own === true };
  }

  // Connects the extension's session and says hello for it: what it is, and what it may reach.
  #hello(entry) {
    const { extension } = entry;
    const connection = this.#connect();
    entry.connection = connection;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("The viewer did not answer its hello in time.")), kStartMs);
      connection.onmessage = (text) => {
        let message = null;
        try {
          message = JSON.parse(text);
        } catch {
          // not an answer
        }
        if (message?.id !== "hello") return;
        clearTimeout(timer);
        if (message.error) reject(new Error(message.error.message));
        else resolve(message.result);
      };
      connection.onclose = () => {
        clearTimeout(timer);
        reject(new Error("The viewer closed its session."));
      };
      connection.send(JSON.stringify({ jsonrpc: "2.0", id: "hello", method: "hello", params: {
        protocols: [2, 1], client: { name: extension.name, version: extension.version },
        inside: { id: extension.id, permissions: extension.permissions },
      } }));
    });
  }

  // Makes its frame and Worker, and passes messages between it and its session.
  #run(entry, welcome) {
    const { extension, connection } = entry;
    const frame = document.createElement("iframe");
    frame.sandbox = "allow-scripts";
    frame.hidden = true;
    frame.setAttribute("aria-hidden", "true");
    frame.title = extension.name;
    frameSource(frame, kFrame);
    entry.frame = frame;
    const channel = new MessageChannel();
    entry.port = channel.port1;

    // The session's messages to it, and its to the session; and its fetches, for its origins.
    connection.onmessage = (text) => channel.port1.postMessage({ rpc: text });
    connection.onclose = () => {
      entry.closed = true; // by its hub, as one going does
      this.#end(entry, "stopped", "");
    };
    channel.port1.onmessage = ({ data }) => {
      if (typeof data?.rpc === "string") {
        if (data.rpc.length > kMostMessage) {
          const why = `It sent a message over ${kMostMessage >> 20} MB.`;
          this.#end(entry, "stopped", why);
          this.#onStopped(extension.name, why);
          return;
        }
        connection.send(data.rpc); // a second hello is refused by the hub
      } else if (data?.fetch) {
        this.#fetch(entry, data.fetch);
      } else if (data?.close) {
        this.#end(entry, "stopped", "");
      }
    };

    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("It did not activate in time.")), kStartMs);
      const heard = (event) => {
        if (event.source !== frame.contentWindow) return;
        const { ready, failed, stopped } = event.data ?? {};
        if (ready) {
          clearTimeout(timer);
          resolve();
        } else if (failed !== undefined || stopped !== undefined) {
          clearTimeout(timer);
          const why = String(failed ?? stopped);
          if (entry.state === "running") {
            this.#end(entry, "stopped", why);
            this.#onStopped(extension.name, why);
          }
          reject(new Error(why));
        }
      };
      entry.heard = heard;
      addEventListener("message", heard);
      frame.addEventListener("load", () => {
        frame.contentWindow.postMessage({ start: { worker: this.#worker, port: channel.port2, module: extension.module,
                                                   welcome } }, "*", [channel.port2]);
      }, { once: true });
      document.body.append(frame);
    });
  }

  // A fetch the extension asked for: to an origin its manifest lists, or refused.
  async #fetch(entry, { id, url, method, headers, body }) {
    const answer = (reply) => entry.port?.postMessage({ fetched: { id, ...reply } },
                                                      reply.body ? [reply.body] : []);
    let origin = null;
    try {
      origin = new URL(url).origin;
    } catch {
      // refused below
    }
    // Never the page's own origin, whatever its manifest says: that is the viewer's, and on the
    // iPhone its files'.
    if (!origin || origin === location.origin || !entry.extension.permissions.network.includes(origin)) {
      answer({ error: `fetch: ${origin ?? url} is not an origin this extension may reach.` });
      return;
    }
    if (!entry.extension.own && localOrigin(origin)) {
      answer({ error: `fetch: ${origin} is on this computer or its network: only a package you add from a folder ` +
                      "of your own may reach it." });
      return;
    }
    const asked = String(method ?? "GET").toUpperCase();
    if (!kFetchMethods.has(asked)) {
      answer({ error: `fetch: ${asked} is not offered.` });
      return;
    }
    if (body && body.byteLength > kMostFetchBytes) {
      answer({ error: `fetch: a request's body is ${kMostFetchBytes >> 20} MB at most.` });
      return;
    }
    const sent = (Array.isArray(headers) ? headers : [])
      .filter((pair) => Array.isArray(pair) && pair.length === 2 && allowedHeader(String(pair[0]).toLowerCase()))
      .map(([name, value]) => [String(name), String(value)]);
    try {
      const response = await this.#fetcher(url, { method: asked, headers: sent, body, credentials: "omit",
                                                  redirect: "error", mode: "cors", cache: "no-store",
                                                  origins: entry.extension.permissions.network,
                                                  own: entry.extension.own });
      if (Number(response.headers.get("content-length")) > kMostFetchBytes) {
        await response.body?.cancel();
        answer({ error: `fetch: an answer is ${kMostFetchBytes >> 20} MB at most.` });
        return;
      }
      // Read as it comes, and stopped past the most.
      const parts = [];
      let length = 0;
      const reader = response.body?.getReader();
      for (;;) {
        const { done, value } = reader ? await reader.read() : { done: true };
        if (done) break;
        length += value.byteLength;
        if (length > kMostFetchBytes) {
          await reader.cancel();
          answer({ error: `fetch: an answer is ${kMostFetchBytes >> 20} MB at most.` });
          return;
        }
        parts.push(value);
      }
      const bytes = new Uint8Array(length);
      let at = 0;
      for (const part of parts) {
        bytes.set(part, at);
        at += part.byteLength;
      }
      answer({ status: response.status, statusText: response.statusText, headers: [...response.headers],
               body: bytes.buffer });
    } catch (error) {
      answer({ error: `fetch: ${error?.message ?? error}` });
    }
  }

  #end(entry, state, why) {
    if (entry.state === "stopped" || entry.state === "failed") return;
    entry.state = state;
    entry.why = why;
    if (entry.heard) removeEventListener("message", entry.heard);
    entry.frame?.contentWindow?.postMessage({ end: true }, "*");
    entry.frame?.remove();
    entry.port?.postMessage({ closed: true });
    entry.port?.close();
    if (entry.connection) {
      entry.connection.onclose = null;
      entry.connection.close();
    }
  }
}

/// A connection to the launcher's hub, for an extension inside a page it opened.
export function launcherConnection(token) {
  return () => {
    const socket = new WebSocket(`${location.protocol === "https:" ? "wss" : "ws"}://${location.host}` +
                                 `/inside?token=${encodeURIComponent(token)}`);
    const waiting = [];
    const connection = {
      onmessage: null,
      onclose: null,
      send(text) {
        if (socket.readyState === WebSocket.OPEN) socket.send(text);
        else if (socket.readyState === WebSocket.CONNECTING) waiting.push(text);
      },
      close() {
        socket.close(1000);
      },
    };
    socket.onopen = () => {
      for (const text of waiting.splice(0)) socket.send(text);
    };
    socket.onmessage = (event) => connection.onmessage?.(String(event.data));
    socket.onclose = () => connection.onclose?.();
    return connection;
  };
}

/// The viewer's requests answered by its handlers, by method, as the launcher's bridge reaches them.
export function handlersRequest(handlers) {
  return async (method, params = {}) => {
    const handler = Object.hasOwn(handlers, method) ? handlers[method] : null;
    if (!handler) throw Object.assign(new Error(`The viewer does not know ${method}.`), { code: -32601 });
    return handler(params);
  };
}

/// The viewer's own hub, where no launcher's is: the shared sessions (api/sessions.js), whose
/// requests go straight to the viewer, `request(method, params)`: the page's handlers, or the Mac
/// app's. `events` takes the function the viewer sends its events through. `kind` is the
/// viewer's, as the welcome says it; `order` keeps the person's order, by default in the page's
/// storage. `packages` and `storage`, where the page keeps packages itself (extensions-store.js).
export async function pageHub({ request, version, events, kind = "browser", order = storedOrder(), packages = null,
                                storage = null }) {
  const { Sessions } = await import("./api/sessions.js");
  const bridge = { kind, connected: true, onevent: null, onattach: null, request };
  events((event, params) => bridge.onevent?.(event, params));
  const hub = new Sessions({ bridge, version, order, packages, storage,
                             warn: (text) => console.warn(`GeometryView: ${text}`) });
  return () => {
    const outside = { onmessage: null, onclose: null };
    const inside = {
      onmessage: null, ondrain: null, onclose: null, buffered: 0,
      send(text) {
        queueMicrotask(() => outside.onmessage?.(text));
      },
      close() {
        queueMicrotask(() => outside.onclose?.());
      },
    };
    outside.send = (text) => queueMicrotask(() => inside.onmessage?.(text));
    outside.close = () => queueMicrotask(() => inside.onclose?.());
    hub.attach(inside, { inside: true });
    return outside;
  };
}

// The person's order of extensions where no launcher keeps it, as the page's own store and the Mac
// app's do: kept in the page's storage.
function storedOrder() {
  const kKey = "geometryview.extensions.order";
  const read = () => {
    try {
      const order = JSON.parse(localStorage.getItem(kKey) ?? "[]");
      return Array.isArray(order) ? order.filter((name) => typeof name === "string") : [];
    } catch {
      return [];
    }
  };
  const write = (order) => {
    try {
      localStorage.setItem(kKey, JSON.stringify(order));
    } catch {
      // kept for this page alone
    }
  };
  return {
    ranks(names) {
      const order = read();
      for (const name of names) if (!order.includes(name)) order.push(name);
      write(order);
      return new Map(order.map((name, rank) => [name, rank]));
    },
    move(name, index) {
      const order = read().filter((n) => n !== name);
      order.splice(Math.max(0, Math.min(index, order.length)), 0, name);
      write(order);
    },
  };
}
