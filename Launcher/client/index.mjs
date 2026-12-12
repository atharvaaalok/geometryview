// A client of the GeometryView protocol (Docs/api/protocol-1.md), for Node 20 and later, with no
// dependencies: a program on this computer that drives the viewer the launcher serves.
//
//   import { connect } from "geometryview/client/index.mjs";
//   const viewer = await connect({ client: { name: "my-tool", version: "1.0.0" } });
//   await viewer.request("open", { path: "/models/gearbox.step" });
//   viewer.on("pick", (pick) => console.log(pick));
//   await viewer.subscribe(["pick"]);
//
// It finds the launcher through ~/.geometryview/run.json (or GEOMETRYVIEW_HOME), which only the
// person's own programs can read, and presents the token it holds.

import { createHash, randomBytes } from "node:crypto";
import { readFileSync } from "node:fs";
import { connect as connectSocket } from "node:net";
import { homedir } from "node:os";
import { join } from "node:path";

const kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

/// An error the viewer answered with: its JSON-RPC code, and data where it gives some.
export class ViewerError extends Error {
  constructor({ code, message, data }) {
    super(message);
    this.code = code;
    this.data = data;
  }
}

/// Where the launcher is, and its token: those the launcher gave a program it started
/// (GEOMETRYVIEW_PORT and GEOMETRYVIEW_TOKEN), or else run.json's in `home`.
export function findLauncher(home = process.env.GEOMETRYVIEW_HOME ?? join(homedir(), ".geometryview")) {
  const { GEOMETRYVIEW_PORT: port, GEOMETRYVIEW_TOKEN: token } = process.env;
  if (port && token && /^[0-9]+$/.test(port)) return { port: Number(port), token, version: null };
  let run;
  try {
    run = JSON.parse(readFileSync(join(home, "run.json"), "utf8"));
  } catch {
    throw new Error("GeometryView is not running: start it with `npx geometryview`.");
  }
  return { port: run.port, token: run.token, version: run.version };
}

// A WebSocket to the launcher: frames out masked, as a client's must be.
function openSocket(port, path) {
  return new Promise((resolve, reject) => {
    const socket = connectSocket({ host: "127.0.0.1", port });
    const key = randomBytes(16).toString("base64");
    let head = Buffer.alloc(0);
    socket.once("error", reject);
    socket.once("connect", () => {
      socket.setNoDelay(true);
      socket.write(`GET ${path} HTTP/1.1\r\nHost: 127.0.0.1:${port}\r\nUpgrade: websocket\r\n` +
                   `Connection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`);
    });
    const onData = (chunk) => {
      head = Buffer.concat([head, chunk]);
      const end = head.indexOf("\r\n\r\n");
      if (end < 0) return;
      socket.off("data", onData);
      const lines = head.subarray(0, end).toString("latin1").split("\r\n");
      const accept = createHash("sha1").update(key + kGuid).digest("base64");
      if (!/^HTTP\/1\.1 101/.test(lines[0]) ||
          !lines.some((line) => line.toLowerCase() === `sec-websocket-accept: ${accept.toLowerCase()}`)) {
        socket.destroy();
        reject(new Error(`The launcher refused the connection: ${lines[0]}`));
        return;
      }
      socket.off("error", reject);
      resolve({ socket, rest: head.subarray(end + 4) });
    };
    socket.on("data", onData);
  });
}

function frame(opcode, payload) {
  const mask = randomBytes(4);
  const length = payload.length;
  const header = length < 126 ? Buffer.from([0x80 | opcode, 0x80 | length])
               : length < 65536 ? Buffer.from([0x80 | opcode, 0x80 | 126, length >> 8, length & 255])
               : (() => {
                   const h = Buffer.alloc(10);
                   h[0] = 0x80 | opcode;
                   h[1] = 0x80 | 127;
                   h.writeBigUInt64BE(BigInt(length), 2);
                   return h;
                 })();
  const masked = Buffer.from(payload);
  for (let i = 0; i < masked.length; ++i) masked[i] ^= mask[i & 3];
  return Buffer.concat([header, mask, masked]);
}

/// A connection to the viewer, once it has said welcome.
export class Viewer {
  /// The capability report: what the viewer speaks, reads and allows; kept as `host` events say.
  welcome = null;
  /// Called once the connection closes, with nothing.
  onclose = null;
  /// The close frame's code and reason, once the viewer has closed the connection: 1009 and why,
  /// for a message larger than it takes.
  closeCode = null;
  closeReason = "";
  #socket;
  #pending = new Map();
  #listeners = new Map();
  #handlers = new Map(); // the viewer's questions this program answers, by method
  #next = 1;
  #open = true;

  constructor(socket, rest) {
    this.#socket = socket;
    let buffered = rest;
    let fragments = [];
    // Chunks gather until the next frame is whole, so a long answer is joined once.
    let arrived = [];
    let arrivedBytes = 0;
    let needed = 2;
    const read = () => {
      for (;;) {
        needed = 2;
        if (buffered.length < 2) return;
        const fin = (buffered[0] & 0x80) !== 0;
        const opcode = buffered[0] & 0x0f;
        let length = buffered[1] & 0x7f;
        let at = 2;
        if (length === 126) {
          needed = 4;
          if (buffered.length < 4) return;
          length = buffered.readUInt16BE(2);
          at = 4;
        } else if (length === 127) {
          needed = 10;
          if (buffered.length < 10) return;
          length = Number(buffered.readBigUInt64BE(2));
          at = 10;
        }
        needed = at + length;
        if (buffered.length < needed) return;
        const payload = buffered.subarray(at, at + length);
        buffered = buffered.subarray(at + length);
        if (opcode === 0x8) {
          if (payload.length >= 2) {
            this.closeCode = payload.readUInt16BE(0);
            this.closeReason = payload.subarray(2).toString("utf8");
          }
          this.close();
          return;
        }
        if (opcode === 0x9) {
          socket.write(frame(0xA, payload));
        } else if (opcode === 0x1 || opcode === 0x0) {
          fragments.push(Buffer.from(payload));
          if (fin) {
            this.#message(Buffer.concat(fragments).toString("utf8"));
            fragments = [];
          }
        }
      }
    };
    socket.on("data", (chunk) => {
      arrived.push(chunk);
      arrivedBytes += chunk.length;
      if (buffered.length + arrivedBytes < needed) return;
      buffered = Buffer.concat([buffered, ...arrived]);
      arrived = [];
      arrivedBytes = 0;
      read();
    });
    socket.on("close", () => this.#closed());
    socket.on("error", () => this.#closed());
    if (buffered.length > 0) queueMicrotask(read);
  }

  #message(text) {
    let message;
    try {
      message = JSON.parse(text);
    } catch {
      return;
    }
    if (typeof message.method === "string" && message.id !== undefined && message.id !== null) {
      this.#answer(message);
    } else if (message.id !== undefined && message.id !== null && this.#pending.has(message.id)) {
      const { resolve, reject } = this.#pending.get(message.id);
      this.#pending.delete(message.id);
      if (message.error) reject(new ViewerError(message.error));
      else resolve(message.result);
    } else if (typeof message.method === "string") {
      // What this program is offered changed, as the viewer did (api/2.3).
      if (message.method === "host" && message.params && typeof message.params === "object") this.welcome = message.params;
      for (const listener of this.#listeners.get(message.method) ?? []) listener(message.params);
    }
  }

  // The viewer asks: a hook's question (api/2). Its handler's answer goes back, or an error.
  async #answer({ id, method, params }) {
    const handler = this.#handlers.get(method);
    let reply;
    try {
      if (!handler) throw Object.assign(new Error(`This program doesn't answer ${method}.`), { code: -32601 });
      reply = { jsonrpc: "2.0", id, result: (await handler(params)) ?? {} };
    } catch (error) {
      reply = { jsonrpc: "2.0", id, error: { code: Number.isInteger(error?.code) ? error.code : -32603,
                                             message: String(error?.message ?? error) } };
    }
    if (this.#open) this.#socket.write(frame(0x1, Buffer.from(JSON.stringify(reply), "utf8")));
  }

  /// Answers the viewer's `method` (a hook's question, as `hook.hover`) with `handler(params)`,
  /// or its promise; none to stop answering.
  handle(method, handler) {
    if (handler) this.#handlers.set(method, handler);
    else this.#handlers.delete(method);
    return this;
  }

  #closed() {
    if (!this.#open) return;
    this.#open = false;
    const why = this.closeReason ? `: ${this.closeReason}` : ".";
    for (const { reject } of this.#pending.values()) reject(new Error(`The connection to the viewer closed${why}`));
    this.#pending.clear();
    this.onclose?.();
  }

  /// Asks the viewer to do `method`, and returns its result; throws a ViewerError for its errors.
  request(method, params = {}) {
    if (!this.#open) return Promise.reject(new Error("The connection to the viewer is closed."));
    const id = this.#next++;
    return new Promise((resolve, reject) => {
      this.#pending.set(id, { resolve, reject });
      this.#socket.write(frame(0x1, Buffer.from(JSON.stringify({ jsonrpc: "2.0", id, method, params }), "utf8")));
    });
  }

  /// Calls `listener(params)` for each `event` the viewer sends. Events come only once subscribed.
  on(event, listener) {
    if (!this.#listeners.has(event)) this.#listeners.set(event, new Set());
    this.#listeners.get(event).add(listener);
    return this;
  }

  off(event, listener) {
    this.#listeners.get(event)?.delete(listener);
    return this;
  }

  /// Asks for these events, in place of any asked for before.
  subscribe(events) {
    return this.request("subscribe", { events });
  }

  close() {
    if (this.#open) this.#socket.end(frame(0x8, Buffer.alloc(0)));
    this.#closed();
  }
}

/// Connects to the launcher and says hello. `port` and `token` default to findLauncher's: a
/// program the launcher started is known by its package.
export async function connect({ home, port, token, client = { name: "client" }, protocols = [1] } = {}) {
  if (port === undefined || token === undefined) ({ port, token } = findLauncher(home));
  const { socket, rest } = await openSocket(port, "/client");
  const viewer = new Viewer(socket, rest);
  try {
    viewer.welcome = await viewer.request("hello", { token, protocols, client });
  } catch (error) {
    viewer.close();
    throw error;
  }
  return viewer;
}
