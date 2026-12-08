// Fuzzes the protocol's framing and dispatch: random bytes, broken frames, and random JSON-RPC
// before and after hello, protocol 1's and 2's, with hook answers to questions asked or not,
// against a page that answers at random and sends random events, the hooks' questions among them. The
// launcher must never throw, must answer every request it read or close the connection, and must
// still serve a well-behaved client afterwards.
//
// A few seconds by default; GEOMETRYVIEW_FUZZ_SECONDS=600 for a long run. GEOMETRYVIEW_FUZZ_SEED
// repeats one.

import { mkdtempSync, readFileSync } from "node:fs";
import { connect as connectSocket } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { connect } from "../client/index.mjs";
import { startViewer } from "../src/web.mjs";

const seconds = Number(process.env.GEOMETRYVIEW_FUZZ_SECONDS ?? 3);
const seed = Number(process.env.GEOMETRYVIEW_FUZZ_SEED ?? Date.now() % 1e9);
const home = mkdtempSync(join(tmpdir(), "geometryview-fuzz-"));
let viewer;

// xorshift32: the same seed, the same run.
let state = seed || 1;
const random = () => {
  state ^= state << 13;
  state ^= state >>> 17;
  state ^= state << 5;
  return (state >>> 0) / 2 ** 32;
};
const below = (n) => Math.floor(random() * n);
const pick = (list) => list[below(list.length)];

const kMethods = ["hello", "open", "describe", "structure", "layers.set", "layers.patch", "layers.clear",
                  "layers.list", "focus", "camera.get", "camera.set", "camera.frame", "section", "picture",
                  "pick", "subscribe", "nope", "", "__proto__", "constructor", "toString",
                  // protocol 2's, hooks among them
                  "hooks.set", "hooks.list", "drawings.set", "drawings.clear", "appearance.set", "commands.set",
                  "panels.set", "html.show", "html.post", "storage.get", "storage.set", "programs.propose",
                  "extensions.propose"];
const kEvents = ["model", "selection", "hover", "pick", "camera", "style", "focus", "weather"];

function value(depth = 0) {
  switch (below(depth > 3 ? 6 : 9)) {
    case 0: return null;
    case 1: return random() < 0.5;
    case 2: return pick([0, -1, 1e308, -0, 3.5, 2 ** 53, NaN]);
    case 3: return pick(["", "review", "c1:review", "x".repeat(below(200)), "\u0000", "🙂", "#12"]);
    case 4: return pick([home, join(home, "run.json"), "/dev/null", "../../etc/passwd"]);
    case 5: return [0, 0, 0].map(() => random() * 100);
    case 6: return Array.from({ length: below(5) }, () => value(depth + 1));
    case 7:
    case 8: {
      const object = {};
      for (let i = below(5); i > 0; --i) {
        object[pick(["id", "items", "layer", "item", "events", "planes", "path", "x", "y", "box", "set",
                     "remove", "token", "protocols", "schema", "__proto__", "eye", "points", "show", "card",
                     "ask", "under", "tookMs"])] = value(depth + 1);
      }
      return object;
    }
  }
}

function message(token) {
  // An answer to a question the viewer may or may not have asked, a hook's: any id, any result.
  if (random() < 0.15) {
    const answer = { jsonrpc: "2.0", id: random() < 0.8 ? below(1000) : value() };
    if (random() < 0.7) answer.result = random() < 0.5 ? { show: value(), card: value() } : value();
    else answer.error = value();
    if (random() < 0.5) answer.tookMs = value();
    return JSON.stringify(answer);
  }
  const m = { jsonrpc: random() < 0.95 ? "2.0" : value(), method: pick(kMethods), params: value() };
  if (random() < 0.9) m.id = random() < 0.8 ? below(1000) : value();
  if (m.method === "hello" && random() < 0.7) {
    m.params = { token: random() < 0.8 ? token : value(), protocols: random() < 0.8 ? pick([[1], [2], [2, 1]]) : value() };
  }
  if (m.method === "subscribe" && random() < 0.7) m.params = { events: [pick(kEvents), pick(kEvents)] };
  if (m.method === "hooks.set" && random() < 0.7) {
    m.params = { points: [pick(["hover", "click", "card", "nope"]), pick(["hover", "click"])] };
  }
  return JSON.stringify(m);
}

function frame(payload, { masked = true, opcode = 0x1, fin = true } = {}) {
  const length = payload.length;
  const head = length < 126 ? Buffer.from([(fin ? 0x80 : 0) | opcode, (masked ? 0x80 : 0) | length])
             : Buffer.from([(fin ? 0x80 : 0) | opcode, (masked ? 0x80 : 0) | 126, length >> 8, length & 255]);
  const mask = Buffer.from([below(256), below(256), below(256), below(256)]);
  const body = Buffer.from(payload);
  if (masked) for (let i = 0; i < body.length; ++i) body[i] ^= mask[i & 3];
  return Buffer.concat(masked ? [head, mask, body] : [head, body]);
}

// One connection's worth of abuse. Resolves once the server has answered or closed.
async function session(token) {
  const socket = connectSocket({ host: "127.0.0.1", port: viewer.port });
  socket.on("error", () => {});
  await new Promise((done) => socket.once("connect", done));
  socket.write(`GET /client HTTP/1.1\r\nHost: 127.0.0.1:${viewer.port}\r\nUpgrade: websocket\r\n` +
               "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
  const closed = new Promise((done) => socket.once("close", done));
  for (let i = below(20); i >= 0; --i) {
    const choice = random();
    if (choice < 0.05) {
      socket.write(Buffer.from(Array.from({ length: below(64) }, () => below(256))));
    } else if (choice < 0.1) {
      socket.write(frame(Buffer.from(message(token)), { masked: false }));
    } else if (choice < 0.15) {
      const text = Buffer.from(message(token));
      const cut = below(text.length);
      socket.write(frame(text.subarray(0, cut), { fin: false }));
      socket.write(frame(text.subarray(cut), { opcode: 0x0 }));
    } else if (choice < 0.18) {
      socket.write(frame(Buffer.from([below(256), below(256)]), { opcode: pick([0x2, 0x9, 0xA, 0x3, 0xF]) }));
    } else if (choice < 0.2) {
      socket.write(frame(Buffer.from("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":")));
    } else {
      socket.write(frame(Buffer.from(message(token))));
    }
  }
  await Promise.race([closed, new Promise((done) => setTimeout(done, 20))]);
  socket.destroy();
}

before(async () => {
  viewer = await startViewer({ home, runFile: true });
  // A page that answers at random, sometimes late, sometimes not at all, and sends events.
  const connection = {
    send(text) {
      const { id } = JSON.parse(text);
      const reply = random();
      if (reply < 0.1) return; // never answered: the bridge times out
      setTimeout(() => {
        connection.onmessage(reply < 0.4 ? JSON.stringify({ id, error: "no", code: pick([-32004, 7, "x"]) })
                             : JSON.stringify({ id, result: value() }));
        if (random() < 0.3) {
          connection.onmessage(JSON.stringify({ event: pick(kEvents), params: value() }));
        }
        // The engine asks the hooks, about anything.
        if (random() < 0.3) {
          connection.onmessage(JSON.stringify({ event: "hook.ask", params: random() < 0.8
            ? { ask: below(1000), point: pick(["hover", "click", "card", "nope"]), under: value() } : value() }));
        }
      }, below(3));
    },
    close() {},
  };
  viewer.bridge.attach(connection);
});

after(async () => {
  await viewer.close();
});

test(`framing and dispatch survive anything (seed ${seed}, ${seconds} s)`, async () => {
  const token = JSON.parse(readFileSync(join(home, "run.json"), "utf8")).token;
  let sessions = 0;
  for (const end = Date.now() + seconds * 1000; Date.now() < end; ++sessions) {
    await Promise.all(Array.from({ length: 8 }, () => session(token)));
  }
  // Still serving: a client says hello and is answered.
  const client = await connect({ home });
  assert.equal(client.welcome.protocol, "1.2");
  client.close();
  process.stdout.write(`# fuzz: ${sessions * 8} connections, seed ${seed}\n`);
});
