// The GeometryView protocol (Docs/api/protocol-1.md) as programs meet it: who may connect, the
// handshake, requests passed to the page, each session's own layers, events, and limits. The page
// here is a fake one that answers as the viewer's does; page.test.mjs drives the real one.

import { execFileSync } from "node:child_process";
import { createHmac, randomBytes } from "node:crypto";
import { mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, statSync, writeFileSync } from "node:fs";
import { connect as connectSocket } from "node:net";
import { request as httpRequest } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { connect, ViewerError } from "../client/index.mjs";
import { readStorage, writeStorage } from "../src/clients.mjs";
import { findPart, tools } from "../src/tools.mjs";
import { startViewer } from "../src/web.mjs";
import { validate } from "./json-schema.mjs";

const home = mkdtempSync(join(tmpdir(), "geometryview-clients-"));
const model = join(home, "rotor.stl");
writeFileSync(model, "solid s\nendsolid s\n");
const welcomeSchema = JSON.parse(readFileSync(new URL("../../Docs/api/welcome-1.schema.json", import.meta.url)));
let viewer;

// A page as the bridge sees one: it answers each request with its handler's result, or an error,
// keeps what it was asked, and sends events when told.
function fakePage(handlers = {}) {
  const asked = [];
  const connection = {
    send(text) {
      const { id, method, params } = JSON.parse(text);
      asked.push({ method, params });
      setImmediate(async () => {
        try {
          const handler = handlers[method] ?? (() => ({}));
          connection.onmessage(JSON.stringify({ id, result: await handler(params) }));
        } catch (error) {
          connection.onmessage(JSON.stringify({ id, error: error.message, code: error.code }));
        }
      });
    },
    close() {},
  };
  return {
    connection,
    asked,
    emit: (event, params) => connection.onmessage(JSON.stringify({ event, params })),
    detach: () => connection.onclose(),
  };
}

const until = async (check, ms = 2000) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (check()) return true;
    await new Promise((done) => setTimeout(done, 5));
  }
  return check();
};

before(async () => {
  viewer = await startViewer({ home, runFile: true });
});

after(async () => {
  await viewer.close();
});

test("run.json tells the person's programs where the launcher is, readable by them alone", () => {
  const run = JSON.parse(readFileSync(join(home, "run.json"), "utf8"));
  assert.deepEqual(Object.keys(run).sort(), ["pid", "port", "token", "version"]);
  assert.equal(run.port, viewer.port);
  assert.equal(run.pid, process.pid);
  assert.match(run.token, /^[0-9a-f]{32}$/);
  assert.notEqual(run.token, viewer.token, "not the page's token");
  assert.equal(statSync(join(home, "run.json")).mode & 0o777, 0o600);
  assert.equal(statSync(home).mode & 0o777, 0o700);
});

test("the page's token is kept from one run to the next, so an open page joins again", async () => {
  const again = await startViewer({ home });
  try {
    assert.equal(again.token, viewer.token);
  } finally {
    await again.close();
  }
  // A launcher without a home makes one of its own, as before.
  const other = await startViewer();
  try {
    assert.notEqual(other.token, viewer.token);
  } finally {
    await other.close();
  }
});

test("a launcher that stops takes run.json back, and leaves another launcher's", async () => {
  const folder = mkdtempSync(join(tmpdir(), "geometryview-run-"));
  const first = await startViewer({ home: folder, runFile: true });
  await first.close();
  assert.throws(() => statSync(join(folder, "run.json")));
  const second = await startViewer({ home: folder, runFile: true });
  writeFileSync(join(folder, "run.json"), JSON.stringify({ pid: process.pid + 1 }));
  await second.close();
  assert.equal(JSON.parse(readFileSync(join(folder, "run.json"), "utf8")).pid, process.pid + 1);
});

// An upgrade to /client, or another path, answered with its status line.
function upgrade(headers, path = "/client") {
  return new Promise((resolve) => {
    const request = httpRequest({ host: "127.0.0.1", port: viewer.port, path, headers: {
      Host: `127.0.0.1:${viewer.port}`, Connection: "Upgrade", Upgrade: "websocket",
      "Sec-WebSocket-Key": "dGhlIHNhbXBsZSBub25jZQ==", "Sec-WebSocket-Version": "13", ...headers,
    } });
    request.on("upgrade", (response, socket) => {
      socket.destroy();
      resolve(response.statusCode);
    });
    request.on("response", (response) => resolve(response.statusCode));
    request.on("error", () => resolve("closed"));
    request.end();
  });
}

test("no web page can connect: an Origin is refused, as is a Host that isn't loopback", async () => {
  assert.equal(await upgrade({}), 101);
  assert.notEqual(await upgrade({ Origin: `http://127.0.0.1:${viewer.port}` }), 101);
  assert.notEqual(await upgrade({ Origin: "https://example.com" }), 101);
  assert.notEqual(await upgrade({ Origin: "null" }), 101);
  assert.notEqual(await upgrade({ Host: `attacker.example:${viewer.port}` }), 101);
});

test("hello first, with the token: else refused and closed", async () => {
  const run = JSON.parse(readFileSync(join(home, "run.json"), "utf8"));
  // The token is the gate.
  await assert.rejects(connect({ port: viewer.port, token: "0".repeat(32) }),
                       (error) => error instanceof ViewerError && error.code === -32001);
  await assert.rejects(connect({ port: viewer.port, token: viewer.token }),
                       (error) => error.code === -32001, "the page's token is not a client's");
  // Anything before hello.
  const client = await connect({ home });
  assert.equal(client.welcome.protocol, "1.2");
  // A protocol the viewer doesn't speak names the ones it does.
  await assert.rejects(connect({ home, protocols: [3] }),
                       (error) => error.code === -32005 && error.data.protocols.join() === "2,1");
  client.close();
  assert.equal(run.port, viewer.port);
});

test("the welcome is the capability report its schema describes", async () => {
  const client = await connect({ home, client: { name: "test", version: "1.0.0" } });
  try {
    assert.deepEqual(validate(welcomeSchema, client.welcome), []);
    assert.equal(client.welcome.host.surface, "browser");
    assert.ok(client.welcome.methods.includes("layers.set"));
    assert.deepEqual(viewer.clients.sessions.map((s) => s.name), ["test"]);
  } finally {
    client.close();
  }
});

test("requests go to the page; with none, nothing is open", async () => {
  const client = await connect({ home });
  try {
    await assert.rejects(client.request("describe"), (error) => error.code === -32004);
    await assert.rejects(client.request("no.such.method"), (error) => error.code === -32601);
    const page = fakePage({ "api.describe": () => ({ names: ["rotor.stl"] }),
                            "camera.get": () => ({ projection: "orthographic" }) });
    viewer.bridge.attach(page.connection);
    assert.deepEqual(await client.request("describe"), { names: ["rotor.stl"] });
    assert.deepEqual(await client.request("camera.get"), { projection: "orthographic" });
    // The page's errors keep their codes.
    const failing = fakePage({ "api.describe": () => {
      throw Object.assign(new Error("No model is open."), { code: -32004 });
    } });
    viewer.bridge.attach(failing.connection);
    await assert.rejects(client.request("describe"), (error) => error.code === -32004);
    failing.detach();
    page.detach();
    // A section is the session's own (2.3): the viewer shows it while it lives, and is told when
    // it goes. Version 1's is the person's.
    const cutting = fakePage();
    viewer.bridge.attach(cutting.connection);
    const sections = () => cutting.asked.filter((a) => a.method === "section");
    const two = await connect({ home, protocols: [2, 1] });
    try {
      await two.request("section", { planes: [{ point: [0, 0, 0], normal: [0, 0, 1] }] });
      const { owner } = sections().at(-1).params;
      assert.match(owner, /^c\d+$/);
      assert.deepEqual(sections().at(-1).params, { planes: [{ point: [0, 0, 0], normal: [0, 0, 1] }], owner });
      await client.request("section", { planes: [] });
      assert.deepEqual(sections().at(-1).params, { planes: [] });
      two.close();
      assert.ok(await until(() => cutting.asked.some((a) => a.method === "present" &&
                                                              a.params.owner === owner && a.params.method === "clear")));
    } finally {
      two.close();
      cutting.detach();
    }
  } finally {
    client.close();
  }
});

test("open grants the page the file; only models open", async () => {
  const files = [{ name: "rotor.stl", bytes: 20, hash: "00".repeat(16) }];
  const page = fakePage({ open: () => ({ names: ["rotor.stl"] }), "api.describe": () => ({ names: ["rotor.stl"], files }) });
  viewer.bridge.attach(page.connection);
  const client = await connect({ home });
  try {
    // It answers as describe does, with the file's hash.
    assert.deepEqual(await client.request("open", { path: model }), { names: ["rotor.stl"], files });
    const asked = page.asked.at(-2);
    assert.deepEqual(page.asked.slice(-2).map((a) => a.method), ["open", "api.describe"]);
    assert.equal(asked.method, "open");
    assert.equal(asked.params.name, "rotor.stl");
    assert.match(asked.params.url, /^\/file\/[0-9a-f]+\/rotor\.stl\?token=/);
    assert.equal(asked.params.path, model); // the page keeps it, for describe and the model event
    await assert.rejects(client.request("open", { path: join(home, "run.json") }), (error) => error.code === -32602);
    await assert.rejects(client.request("open", { path: join(home, "nothing.step") }), (error) => error.code === -32602);
  } finally {
    client.close();
    page.detach();
  }
});

test("each session's layers are its own: two review layers are two, and none changes another's", async () => {
  const page = fakePage({
    annotations: ({ text }) => ({ layer: JSON.parse(text).id, items: JSON.parse(text).items.length }),
    "annotations.list": () => ({ layers: page.asked.filter((a) => a.method === "annotations")
      .map((a) => ({ id: JSON.parse(a.params.text).id, title: "Review", shown: true })) }),
    focus: ({ layer, item }) => ({ layer, item }),
  });
  viewer.bridge.attach(page.connection);
  const one = await connect({ home });
  const two = await connect({ home });
  try {
    const layer = { schema: "geometryview.annotations/1", id: "review", title: "Review",
                    items: [{ id: "a", title: "A" }, { id: "b", title: "B" }] };
    const reportOne = await one.request("layers.set", layer);
    const reportTwo = await two.request("layers.set", layer);
    assert.deepEqual(reportOne, { layer: "review", items: 2 }, "reported by the client's own id");
    const ids = page.asked.filter((a) => a.method === "annotations").map((a) => JSON.parse(a.params.text).id);
    assert.equal(new Set(ids).size, 2, `two layers for the viewer: ${ids}`);
    assert.deepEqual(reportTwo, { layer: "review", items: 2 });

    // A patch changes the items named, and keeps the rest.
    const patched = await one.request("layers.patch", { id: "review",
      items: { set: [{ id: "b", title: "B again" }, { id: "c", title: "C" }], remove: ["a"] } });
    assert.equal(patched.items, 2);
    const sent = JSON.parse(page.asked.filter((a) => a.method === "annotations").at(-1).params.text);
    assert.deepEqual(sent.items.map((item) => item.title), ["B again", "C"]);

    // Not another session's, nor one never set.
    await assert.rejects(one.request("layers.patch", { id: "other", items: {} }), (error) => error.code === -32003);
    await assert.rejects(one.request("focus", { layer: "nobody's", item: "a" }), (error) => error.code === -32003);
    assert.deepEqual(await one.request("focus", { layer: "review", item: "b" }), { layer: "review", item: "b" });

    // Each lists its own.
    assert.deepEqual((await one.request("layers.list")).layers.map((l) => l.id), ["review"]);
    await two.request("layers.clear", { id: "review" });
    assert.deepEqual((await two.request("layers.list")).layers, []);
    await assert.rejects(two.request("layers.clear", { id: "review" }), (error) => error.code === -32003);

    // An id too long once it is the session's own is refused, saying how long one may be.
    await assert.rejects(one.request("layers.set", { ...layer, id: "x".repeat(64) }),
                         (error) => error.code === -32602 && /at most/.test(error.message));
  } finally {
    one.close();
    two.close();
    page.detach();
  }
});

test("focus at a place, steps through a program's own items or places, and its context", async () => {
  const page = fakePage({
    annotations: ({ text }) => ({ layer: JSON.parse(text).id, items: JSON.parse(text).items.length }),
    focus: ({ layer, item, place }) => ({ layer, item, ...(place ? { place, places: 2 } : {}) }),
    "focus.step": ({ by, direction, within }) => ({ layer: within?.[0] ?? "c0:x", item: `${by} ${direction}` }),
  });
  viewer.bridge.attach(page.connection);
  const client = await connect({ home });
  const other = await connect({ home });
  try {
    // Nothing of its own to step through: nothing asked of the page.
    assert.deepEqual(await client.request("focus.step", {}), {});
    await client.request("layers.set", { schema: "geometryview.annotations/1", id: "pairs", title: "Pairs",
                                         items: [{ id: "p", title: "P" }] });
    await other.request("layers.set", { schema: "geometryview.annotations/1", id: "theirs", title: "Theirs",
                                        items: [{ id: "q", title: "Q" }] });

    assert.deepEqual(await client.request("focus", { layer: "pairs", item: "p", place: 2 }),
                     { layer: "pairs", item: "p", place: 2, places: 2 });
    for (const place of [-1, 1.5, "2", true]) {
      await assert.rejects(client.request("focus", { layer: "pairs", item: "p", place }),
                           (error) => error.code === -32602, String(place));
    }

    // Items through this session's layers alone, by the viewer's ids, and answered by its own.
    assert.deepEqual(await client.request("focus.step", { direction: -1 }), { layer: "pairs", item: "item -1" });
    const stepped = page.asked.filter((a) => a.method === "focus.step").at(-1).params;
    assert.equal(stepped.within.length, 1);
    assert.match(stepped.within[0], /^c\d+:pairs$/);
    assert.deepEqual(await client.request("focus.step", { by: "place" }), { layer: "pairs", item: "place 1" });
    await assert.rejects(client.request("focus.step", { by: "part" }), (error) => error.code === -32602);
    await assert.rejects(client.request("focus.step", { direction: 2 }), (error) => error.code === -32602);

    assert.deepEqual(await client.request("focus.context", { context: "glass" }), {});
    assert.deepEqual(page.asked.at(-1), { method: "focus.context", params: { context: "glass" } });
    await assert.rejects(client.request("focus.context", { context: "ghost" }), (error) => error.code === -32602);

    // A picture's place is the focused item's.
    await assert.rejects(client.request("picture", { layer: "pairs", place: 1 }), (error) => error.code === -32602);
  } finally {
    client.close();
    other.close();
    page.detach();
  }
});

test("events go only to those subscribed, and the page sends only what someone asked for", async () => {
  const page = fakePage({ annotations: ({ text }) => ({ layer: JSON.parse(text).id }) });
  viewer.bridge.attach(page.connection);
  const listening = await connect({ home });
  const quiet = await connect({ home });
  try {
    const subscribes = () => page.asked.filter((a) => a.method === "subscribe").map((a) => a.params.events);
    const heard = { listening: [], quiet: [] };
    listening.on("selection", (params) => heard.listening.push(params));
    listening.on("focus", (params) => heard.listening.push(params));
    quiet.on("selection", (params) => heard.quiet.push(params));
    assert.deepEqual(subscribes(), [], "nothing asked of a page while no one subscribes");
    await assert.rejects(listening.subscribe(["selection", "weather"]), (error) => error.code === -32005);
    await listening.subscribe(["selection", "focus"]);
    assert.deepEqual(subscribes().at(-1), ["focus", "selection"]);

    page.emit("selection", { count: 1 });
    await listening.request("layers.set", { schema: "geometryview.annotations/1", id: "mine", title: "Mine", items: [] });
    // Its own: the page is shown others' layers too, any still connected as it attached.
    const viewerId = page.asked.filter((a) => a.method === "annotations").map((a) => JSON.parse(a.params.text).id)
      .find((id) => id.endsWith(":mine"));
    page.emit("focus", { layer: viewerId, item: "x" });
    page.emit("focus", { layer: "someone-elses", item: "y" });
    assert.ok(await until(() => heard.listening.length === 3));
    assert.deepEqual(heard.listening, [{ count: 1 }, { layer: "mine", item: "x" }, { layer: "someone-elses", item: "y" }]);
    assert.deepEqual(heard.quiet, []);

    // A page that connects later is told too; once everyone leaves, it sends nothing.
    const later = fakePage();
    viewer.bridge.attach(later.connection);
    assert.ok(await until(() => later.asked.some((a) => a.method === "subscribe")));
    listening.close();
    assert.ok(await until(() => later.asked.filter((a) => a.method === "subscribe").at(-1).params.events.length === 0));
    later.detach();
  } finally {
    listening.close();
    quiet.close();
    page.detach();
  }
});

test("protocol 2: drawings are their session's own, heard of by it alone, and go with it", async () => {
  const page = fakePage({
    "drawing.set": ({ owner, params }) => (params.items.some((item) => item.kind === "bad")
      ? { owner, error: "The drawing has no items." }
      : { owner, drawing: params.id, items: params.items.length, drawn: params.items.length }),
  });
  viewer.bridge.attach(page.connection);
  const old = await connect({ home });
  const one = await connect({ home, protocols: [2, 1] });
  const two = await connect({ home, protocols: [2] });
  try {
    // Version 1 when only it is offered; version 2, its groups and what drawings may be, when it is.
    assert.equal(old.welcome.protocol, "1.2");
    assert.equal(old.welcome.groups, undefined);
    assert.ok(!old.welcome.methods.includes("draw.set"));
    assert.equal(one.welcome.protocol, "2.3");
    assert.deepEqual(validate(welcomeSchema, one.welcome), []);
    assert.ok(one.welcome.groups.includes("drawing"));
    assert.ok(one.welcome.methods.includes("draw.set") && one.welcome.methods.includes("layers.set"));
    assert.equal(one.welcome.drawing.most, 64);
    assert.deepEqual(one.welcome.drawing.items, ["line", "point", "text", "mesh", "legend", "dimension"]);
    assert.deepEqual(one.welcome.drawing.maps, ["viridis", "inferno", "coolwarm", "grey"]);
    await assert.rejects(old.request("draw.set", { id: "d", items: [] }), (error) => error.code === -32601);

    // Each session's drawing is its own: the same id, two owners; the report as the page gave it.
    const line = { kind: "line", points: [[0, 0, 0], [1, 0, 0]], colour: "#ff0000" };
    assert.deepEqual(await one.request("draw.set", { id: "d", items: [line] }), { drawing: "d", items: 1, drawn: 1 });
    await two.request("draw.set", { id: "d", items: [line, line] });
    const sets = page.asked.filter((a) => a.method === "drawing.set");
    assert.equal(sets.length, 2);
    const [ownerOne, ownerTwo] = sets.map((a) => a.params.owner);
    assert.notEqual(ownerOne, ownerTwo);
    assert.deepEqual(sets[0].params.params, { id: "d", items: [line] });

    // Refused: by the launcher, or whole by the viewer, with why.
    await assert.rejects(one.request("draw.set", { id: "a b", items: [] }), (error) => error.code === -32602);
    await assert.rejects(one.request("draw.set", { id: "e" }), (error) => error.code === -32602);
    await assert.rejects(one.request("draw.set", { id: "e", items: [{ kind: "bad" }] }),
                         (error) => error.code === -32602 && /no items/.test(error.message));
    await assert.rejects(one.request("draw.clear", { id: "e" }), (error) => error.code === -32003);

    // Its items are its own to hear of: the others hear nothing of them.
    const heard = { one: [], two: [] };
    one.on("hover", (params) => heard.one.push(params));
    two.on("hover", (params) => heard.two.push(params));
    await one.subscribe(["hover"]);
    await two.subscribe(["hover"]);
    page.emit("hover", { owner: ownerOne, drawing: "d", item: 0 });
    assert.ok(await until(() => heard.one.length === 1 && heard.two.length === 1));
    assert.deepEqual(heard.one, [{ drawing: "d", item: 0 }]);
    assert.deepEqual(heard.two, [{}]);

    // At most 64 a session; one replaced is no more.
    for (let k = 1; k < 64; ++k) await one.request("draw.set", { id: `d${k}`, items: [] });
    await assert.rejects(one.request("draw.set", { id: "d64", items: [] }), (error) => error.code === -32002);
    await one.request("draw.set", { id: "d1", items: [line] });
    await one.request("draw.clear", { id: "d1" });
    await one.request("draw.set", { id: "d64", items: [] });

    // As everything closes, every drawing goes: none is left to clear.
    page.emit("drawings.cleared", {});
    await until(() => false, 50);
    await assert.rejects(two.request("draw.clear", { id: "d" }), (error) => error.code === -32003);

    // A session that closes takes its drawings with it.
    await one.request("draw.set", { id: "kept", items: [line] });
    one.close();
    assert.ok(await until(() => page.asked.some((a) => a.method === "drawing.clear" && a.params.owner === ownerOne &&
                                                        a.params.id === undefined)));
  } finally {
    old.close();
    one.close();
    two.close();
    page.detach();
  }
});

test("protocol 2: geometry queries reach the viewer's engine as they were asked, and its errors come back", async () => {
  const page = fakePage({
    "scene.query": ({ method, params }) => {
      if (method === "scene.faces" && params.node === 0) {
        throw Object.assign(new Error("scene.faces measures one body."), { code: -32602 });
      }
      if (method === "scene.mesh") throw Object.assign(new Error("Past 4,000,000."), { code: -32002 });
      if (method === "scene.at") return { owner: "nobody", drawing: "theirs", item: 0 };
      return { method, params };
    },
  });
  viewer.bridge.attach(page.connection);
  const old = await connect({ home });
  const two = await connect({ home, protocols: [2, 1] });
  try {
    assert.ok(!old.welcome.methods.includes("scene.box"));
    assert.deepEqual(two.welcome.scene, { queries: ["scene.box", "scene.faces", "scene.mesh", "scene.distance", "scene.at"],
                                          triangles: 4000000 });
    assert.deepEqual(validate(welcomeSchema, two.welcome), []);
    for (const method of two.welcome.scene.queries) assert.ok(two.welcome.methods.includes(method), method);
    await assert.rejects(old.request("scene.box", { nodes: [0] }), (error) => error.code === -32601);

    const a = { names: ["gear"] }, b = { document: 1, occurrence: ["#4"], faces: ["#9"] };
    assert.deepEqual(await two.request("scene.distance", { a, b }), { method: "scene.distance", params: { a, b } });
    assert.deepEqual(await two.request("scene.box", { nodes: [1, 2] }), { method: "scene.box", params: { nodes: [1, 2] } });
    await assert.rejects(two.request("scene.faces", { node: 0 }), (error) => error.code === -32602 && /one body/.test(error.message));
    await assert.rejects(two.request("scene.mesh", { node: 0 }), (error) => error.code === -32002);
    // A pick of another session's drawing is nothing to this one.
    assert.deepEqual(await two.request("scene.at", { x: 1, y: 2 }), {});
  } finally {
    old.close();
    two.close();
    page.detach();
  }
});

test("protocol 2: appearances are their session's own, the last set wins, and they go with it", async () => {
  const page = fakePage({
    "appearance.set": ({ owner, params }) => (params.items.some((item) => item.bad)
      ? { owner, error: "The appearance has no items." }
      : { owner, appearance: params.id, items: params.items.length, applied: params.items.length }),
  });
  viewer.bridge.attach(page.connection);
  const old = await connect({ home });
  const one = await connect({ home, protocols: [2, 1] });
  const two = await connect({ home, protocols: [2] });
  try {
    assert.ok(!old.welcome.methods.includes("appearance.set"));
    assert.ok(one.welcome.groups.includes("appearance"));
    assert.deepEqual(one.welcome.appearance, {
      most: 64, parts: ["colour", "tone", "opacity", "quiet", "hidden", "lit"], faces: ["tone", "hidden", "lit"],
    });
    await assert.rejects(old.request("appearance.set", { id: "a", items: [] }), (error) => error.code === -32601);

    // Each session's is its own; the report as the viewer gave it, less whose it is.
    const red = { target: { part: "#5" }, colour: "#ff0000", lit: true };
    assert.deepEqual(await one.request("appearance.set", { id: "a", items: [red] }),
                     { appearance: "a", items: 1, applied: 1 });
    await two.request("appearance.set", { id: "a", items: [red, red] });
    const sets = page.asked.filter((a) => a.method === "appearance.set");
    assert.equal(sets.length, 2);
    const [ownerOne, ownerTwo] = sets.map((a) => a.params.owner);
    assert.notEqual(ownerOne, ownerTwo);
    assert.deepEqual(sets[0].params.params, { id: "a", items: [red] });

    // Refused: by the launcher, or whole by the viewer, with why.
    await assert.rejects(one.request("appearance.set", { id: "a b", items: [] }), (error) => error.code === -32602);
    await assert.rejects(one.request("appearance.set", { id: "e" }), (error) => error.code === -32602);
    await assert.rejects(one.request("appearance.set", { id: "e", items: [{ bad: true }] }),
                         (error) => error.code === -32602 && /no items/.test(error.message));
    await assert.rejects(one.request("appearance.clear", { id: "e" }), (error) => error.code === -32003);

    // At most 64 a session.
    for (let k = 1; k < 64; ++k) await one.request("appearance.set", { id: `a${k}`, items: [] });
    await assert.rejects(one.request("appearance.set", { id: "a64", items: [] }), (error) => error.code === -32002);
    await one.request("appearance.clear", { id: "a1" });
    await one.request("appearance.set", { id: "a64", items: [] });
    await one.request("appearance.clear", {});
    assert.ok(page.asked.some((a) => a.method === "appearance.clear" && a.params.owner === ownerOne &&
                                     a.params.id === undefined));

    // As everything closes, every appearance goes: none is left to clear.
    page.emit("drawings.cleared", {});
    await until(() => false, 50);
    await assert.rejects(two.request("appearance.clear", { id: "a" }), (error) => error.code === -32003);

    // A session that closes takes its appearances with it.
    await one.request("appearance.set", { id: "kept", items: [red] });
    const before = page.asked.length;
    one.close();
    assert.ok(await until(() => page.asked.slice(before).some((a) => a.method === "appearance.clear" &&
                                                                     a.params.owner === ownerOne)));
  } finally {
    old.close();
    one.close();
    two.close();
    page.detach();
  }
});

test("protocol 2.2: a hook scoped to its own is asked only where the viewer says its scope takes in", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const own = await connect({ home, protocols: [2], client: { name: "scoped-own" } });
  const all = await connect({ home, protocols: [2], client: { name: "scoped-all" } });
  const answers = () => page.asked.filter((a) => a.method === "hook.answer").map((a) => a.params);
  try {
    const refused = (params) => assert.rejects(own.request("hooks.set", params), (error) => error.code === -32602);
    await refused({ points: ["hover"], scope: "mine" });
    await refused({ points: ["hover"], scope: "own", faces: "no" });
    await refused({ points: ["hover"], targets: [{ part: "#5" }] });
    await refused({ points: ["hover"], scope: "own", targets: { part: "#5" } });
    await refused({ points: ["hover"], scope: "own", targets: ["#5"] });

    // Each session's scope goes to the viewer, its own asked by body unless it says.
    assert.deepEqual(await own.request("hooks.set", { points: ["hover", "click"], scope: "own", targets: [{ part: "#5" }] }),
                     { points: { hover: "owner", click: "owner" } });
    await all.request("hooks.set", { points: ["hover"] });
    const { points, scopes } = page.asked.findLast((a) => a.method === "hooks.set").params;
    assert.deepEqual(points, ["hover", "click"]);
    assert.equal(scopes.length, 2);
    const ownScope = scopes.find((s) => s.scope === "own");
    const allScope = scopes.find((s) => s.scope === "all");
    assert.deepEqual(ownScope, { owner: ownScope.owner, points: ["hover", "click"], scope: "own", faces: false,
                                 targets: [{ part: "#5" }] });
    assert.deepEqual(allScope, { owner: allScope.owner, points: ["hover"], scope: "all", faces: true });

    // Asked only of those the viewer names: here the one scoped to everything.
    const heard = { own: 0, all: 0 };
    own.handle("hook.hover", () => { heard.own += 1; return { show: [{ target: { part: "#5" }, lit: "#2060d0" }] }; });
    all.handle("hook.hover", () => { heard.all += 1; return { default: true }; });
    page.emit("hook.ask", { ask: 1, point: "hover", under: { document: 0, node: 3 }, for: [allScope.owner] });
    assert.ok(await until(() => answers().length === 1));
    assert.deepEqual(heard, { own: 0, all: 1 });
    assert.deepEqual(answers()[0], { ask: 1, owner: "", answer: { default: true } });
    // Both named: both asked at once, and the one first in the order answers, its lit colour passed
    // as given.
    page.emit("hook.ask", { ask: 2, point: "hover", under: { document: 0, node: 1 },
                            for: [ownScope.owner, allScope.owner] });
    assert.ok(await until(() => answers().length === 2));
    assert.deepEqual(heard, { own: 1, all: 2 });
    assert.deepEqual(answers()[1].answer, { show: [{ target: { part: "#5" }, lit: "#2060d0" }] });
    // Named by nobody: nobody is asked.
    page.emit("hook.ask", { ask: 3, point: "hover", under: {}, for: [] });
    assert.ok(await until(() => answers().length === 3));
    assert.deepEqual(answers()[2], { ask: 3, owner: "", answer: { default: true } });
    assert.deepEqual(heard, { own: 1, all: 2 });

    // Scoped to everything again, by face, it is sent so.
    await own.request("hooks.set", { points: ["hover"], faces: true });
    const again = page.asked.findLast((a) => a.method === "hooks.set").params.scopes;
    assert.deepEqual(again.find((s) => s.owner === ownScope.owner),
                     { owner: ownScope.owner, points: ["hover"], scope: "all", faces: true });
  } finally {
    own.close();
    all.close();
    page.detach();
  }
});

test("protocol 2.2: a session's views, focus and hover go to the viewer checked, and go with it", async () => {
  const page = fakePage({ "drawing.set": (params) => ({ owner: params.owner, drawing: params.params.id, items: 2, drawn: 2 }) });
  viewer.bridge.attach(page.connection);
  const one = await connect({ home, protocols: [2], client: { name: "presenting" } });
  const old = await connect({ home, protocols: [1], client: { name: "presenting-1" } });
  const presented = () => page.asked.filter((a) => a.method === "present").map((a) => a.params);
  try {
    const welcome = one.welcome;
    for (const method of ["views.set", "views.clear", "draw.focus", "draw.hover", "camera.back"]) {
      assert.ok(welcome.methods.includes(method), method);
    }
    assert.deepEqual(welcome.views, { most: 8 });
    assert.deepEqual(welcome.drawing.focusMeshes, ["quiet", "glass", "hidden"]);
    await assert.rejects(old.request("views.set", { id: "a", at: [0, 0, 0], size: 4 }), (error) => error.code === -32601);
    await assert.rejects(old.request("camera.frame", { box: { min: [0, 0, 0], max: [1, 1, 1] }, turn: true }),
                         (error) => error.code === -32601);

    // A view: checked, then sent as the viewer takes it.
    const refused = (method, params, code = -32602) =>
      assert.rejects(one.request(method, params), (error) => error.code === code);
    await refused("views.set", { id: "", at: [0, 0, 0], size: 4 });
    await refused("views.set", { id: "a", at: [0, 0], size: 4 });
    await refused("views.set", { id: "a", at: [0, 0, 0], size: 0 });
    await refused("views.set", { id: "a", at: [0, 0, 0], size: 4, letter: "ABCD" });
    await refused("views.clear", { id: "a" }, -32003);
    assert.deepEqual(await one.request("views.set", { id: "a", at: [1, 2, 3], size: 4, letter: "A" }), {});
    const owner = presented().at(-1).owner;
    assert.deepEqual(presented().at(-1), { owner, method: "views.set", params: { id: "a", at: [1, 2, 3], size: 4, letter: "A" } });
    for (let n = 1; n < 8; n += 1) await one.request("views.set", { id: `v${n}`, at: [0, 0, 0], size: 1 });
    await refused("views.set", { id: "v8", at: [0, 0, 0], size: 1 }, -32002);
    await one.request("views.clear", { id: "v7" });
    assert.deepEqual(presented().at(-1), { owner, method: "views.clear", params: { id: "v7" } });

    // Focus and hover: on an item of its own drawing, said to the viewer; {} leaves.
    await refused("draw.focus", { drawing: "d", item: 0 }, -32003);
    await one.request("draw.set", { id: "d", items: [{ kind: "line", points: [[0, 0, 0], [1, 0, 0]] },
                                                     { kind: "point", at: [0, 0, 0] }] });
    await refused("draw.focus", { drawing: "d", item: 2 });
    await refused("draw.focus", { drawing: "d", item: 1, meshes: "faded" });
    await one.request("draw.focus", { drawing: "d", item: 1, meshes: "glass" });
    assert.deepEqual(presented().at(-1), { owner, method: "draw.focus", params: { drawing: "d", item: 1, meshes: "glass" } });
    await one.request("draw.hover", { drawing: "d", item: 0, meshes: "glass" });
    assert.deepEqual(presented().at(-1), { owner, method: "draw.hover", params: { drawing: "d", item: 0 } });
    await one.request("draw.hover", {});
    assert.deepEqual(presented().at(-1), { owner, method: "draw.hover", params: {} });
    const sent = presented().length;
    await one.request("draw.hover", {}); // none to leave: nothing sent
    assert.equal(presented().length, sent);

    // Framing that turns, and going back.
    await one.request("camera.frame", { box: { min: [0, 0, 0], max: [1, 1, 1] }, turn: true });
    assert.equal(page.asked.findLast((a) => a.method === "camera.frame").params.turn, true);
    await refused("camera.frame", { box: { min: [0, 0, 0], max: [1, 1, 1] }, turn: "yes" });
    await one.request("camera.back", {});
    assert.deepEqual(page.asked.findLast((a) => a.method === "camera.back").params, { fly: true });

    // A viewer that is the newest now is shown them again; the one before, told to clear them.
    const next = fakePage({ "drawing.set": (params) => ({ owner: params.owner, drawing: params.params.id, items: 2, drawn: 2 }) });
    viewer.bridge.attach(next.connection);
    assert.ok(await until(() => next.asked.filter((a) => a.method === "present").length === 8));
    const replayed = next.asked.filter((a) => a.method === "present").map((a) => a.params);
    assert.equal(replayed.filter((p) => p.method === "views.set").length, 7);
    assert.deepEqual(replayed.at(-1), { owner, method: "draw.focus", params: { drawing: "d", item: 1, meshes: "glass" } });
    assert.ok(await until(() => presented().some((p) => p.method === "clear")));

    // Its drawing cleared, its focus goes with it; closed, what it showed goes.
    await one.request("draw.clear", { id: "d" });
    await one.request("draw.focus", {}); // nothing left to leave
    assert.equal(next.asked.filter((a) => a.method === "present").length, 8);
    one.close();
    assert.ok(await until(() => next.asked.some((a) => a.method === "present" && a.params.method === "clear")));
    next.detach();
  } finally {
    one.close();
    old.close();
    page.detach();
  }
});

test("protocol 2.2: pointer and key events, to those subscribed, each hearing of its own drawn items alone", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const mine = await connect({ home, protocols: [2], client: { name: "pointer-mine" } });
  const theirs = await connect({ home, protocols: [2], client: { name: "pointer-theirs" } });
  const old = await connect({ home, protocols: [1], client: { name: "pointer-old" } });
  const heard = { mine: [], theirs: [], keys: [] };
  mine.on("pointer", (params) => heard.mine.push(params));
  theirs.on("pointer", (params) => heard.theirs.push(params));
  mine.on("key", (params) => heard.keys.push(params));
  try {
    assert.ok(mine.welcome.events.includes("pointer") && mine.welcome.events.includes("key"));
    assert.ok(!old.welcome.events.includes("pointer"));
    await assert.rejects(old.subscribe(["pointer"]), (error) => error.code === -32005);
    assert.deepEqual(await mine.subscribe(["pointer", "key"]), { events: ["pointer", "key"] });
    await theirs.subscribe(["pointer"]);
    assert.deepEqual(page.asked.findLast((a) => a.method === "subscribe").params.events, ["key", "pointer"]);
    await mine.request("draw.set", { id: "d", items: [{ kind: "point", at: [0, 0, 0] }] });
    const owner = page.asked.findLast((a) => a.method === "drawing.set").params.owner;

    // Over its drawn item: the item, to it; nothing, to the other.
    page.emit("pointer", { kind: "down", x: 10, y: 20, button: "left", buttons: ["left"], modifiers: ["shift"],
                           under: { owner, drawing: "d", item: 0 } });
    assert.ok(await until(() => heard.mine.length === 1 && heard.theirs.length === 1));
    assert.deepEqual(heard.mine[0], { kind: "down", x: 10, y: 20, button: "left", buttons: ["left"], modifiers: ["shift"],
                                      under: { drawing: "d", item: 0 } });
    assert.deepEqual(heard.theirs[0].under, {});
    // Over a part: the part, to both.
    page.emit("pointer", { kind: "move", x: 11, y: 21, buttons: [], modifiers: [], under: { document: 0, node: 3, part: 3, face: 1 } });
    assert.ok(await until(() => heard.theirs.length === 2));
    assert.deepEqual(heard.theirs[1].under, { document: 0, node: 3, part: 3, face: 1 });
    page.emit("key", { key: "k", modifiers: ["shift"] });
    assert.ok(await until(() => heard.keys.length === 1));
    assert.deepEqual(heard.keys[0], { key: "k", modifiers: ["shift"] });
    assert.equal(heard.theirs.length, 2);
  } finally {
    mine.close();
    theirs.close();
    old.close();
    page.detach();
  }
});

test("protocol 2: hooks are asked of their programs in the person's order; late three times, a hook is off", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const first = await connect({ home, protocols: [2], client: { name: "hooks-first" } });
  const second = await connect({ home, protocols: [2], client: { name: "hooks-second" } });
  const answers = () => page.asked.filter((a) => a.method === "hook.answer").map((a) => a.params);
  try {
    assert.deepEqual(first.welcome.hooks, { points: ["hover", "click", "card"], scopes: ["all", "own"],
                                            budgetMs: { hover: 50, click: 200, card: 200 } });
    assert.ok(first.welcome.events.includes("hooks.off"));
    await assert.rejects(first.request("hooks.set", { points: ["contextMenu"] }), (error) => error.code === -32005);
    await assert.rejects(first.request("hooks.set", { points: "hover" }), (error) => error.code === -32602);

    // The person's order is kept in their folder: whoever registers first goes first in it, and
    // after that the order decides, not who registers first. Here the second program is put first.
    assert.deepEqual(await second.request("hooks.set", { points: ["hover"] }), { points: { hover: "owner" } });
    assert.deepEqual(page.asked.findLast((a) => a.method === "hooks.set").params.points, ["hover"]);
    const order = join(home, "extensions.json");
    assert.deepEqual(JSON.parse(readFileSync(order, "utf8")).order.slice(-1), ["hooks-second"]);
    writeFileSync(order, JSON.stringify({ order: ["hooks-first", "hooks-second"], kept: true }));
    assert.deepEqual(await first.request("hooks.set", { points: ["hover", "click"] }),
                     { points: { hover: "owner", click: "owner" } });
    assert.deepEqual(page.asked.findLast((a) => a.method === "hooks.set").params.points, ["hover", "click"]);
    assert.equal(JSON.parse(readFileSync(order, "utf8")).kept, true, "what else the file keeps is kept");

    // The Programs view says who answers what, after whom; the person's Ask first puts a program
    // first in their order.
    const declared = async (after) => {
      assert.ok(await until(() => {
        const programs = page.asked.findLast((a) => a.method === "programs")?.params.programs ?? [];
        return JSON.stringify(programs.map((p) => [p.name, p.hooks, p.after])) === JSON.stringify(after);
      }), JSON.stringify(page.asked.findLast((a) => a.method === "programs")?.params));
      return page.asked.findLast((a) => a.method === "programs").params.programs;
    };
    const programs = await declared([["hooks-second", ["hover"], { hover: "hooks-first" }],
                                     ["hooks-first", ["hover", "click"], {}]]);
    page.emit("command", { client: programs[0].client, command: "#first" });
    await declared([["hooks-second", ["hover"], {}], ["hooks-first", ["hover", "click"], { hover: "hooks-second" }]]);
    assert.deepEqual(JSON.parse(readFileSync(order, "utf8")).order.slice(0, 2), ["hooks-second", "hooks-first"]);
    page.emit("command", { client: programs[1].client, command: "#first" });
    await declared([["hooks-second", ["hover"], { hover: "hooks-first" }], ["hooks-first", ["hover", "click"], {}]]);

    // Asked first, the first program passes; the second answers. Each hears what is under the
    // pointer; a drawing's item is said only to its owner.
    const heard = { first: [], second: [] };
    first.handle("hook.hover", (params) => { heard.first.push(params); return { default: true }; });
    second.handle("hook.hover", (params) => {
      heard.second.push(params);
      return { show: [{ target: { part: "#5" }, lit: true }] };
    });
    page.emit("hook.ask", { ask: 7, point: "hover", under: { owner: "c999", drawing: "d", item: 0 } });
    assert.ok(await until(() => answers().length === 1));
    assert.deepEqual(heard.first, [{ under: {} }]);
    const { owner, ...answered } = answers()[0];
    assert.match(owner, /^c\d+$/);
    assert.deepEqual(answered, { ask: 7, answer: { show: [{ target: { part: "#5" }, lit: true }] } });

    // A click: with shift, as the viewer said; nobody answers but `default`, so the default.
    first.handle("hook.click", ({ shift }) => (shift ? { default: true } : { select: [{ part: "#5" }] }));
    page.emit("hook.ask", { ask: 8, point: "click", under: { document: 0, node: 3 }, shift: true });
    assert.ok(await until(() => answers().length === 2));
    assert.deepEqual(answers()[1], { ask: 8, owner: "", answer: { default: true } });
    page.emit("hook.ask", { ask: 9, point: "click", under: { document: 0, node: 3 } });
    assert.ok(await until(() => answers().length === 3));
    assert.deepEqual(answers()[2].answer, { select: [{ part: "#5" }] });

    // A program that doesn't answer clicks at all passes them on.
    const offs = [];
    first.on("hooks.off", (params) => offs.push(params));
    first.handle("hook.click", null);
    page.emit("hook.ask", { ask: 10, point: "click", under: {} });
    assert.ok(await until(() => answers().length === 4));
    assert.deepEqual(answers()[3].answer, { default: true });

    // Three hover answers in a row after 50 ms: the next in order's, in time, is shown each time;
    // and then the hook is off, it is told why, and the next in order answers alone.
    first.handle("hook.hover", async () => {
      await new Promise((done) => setTimeout(done, 80));
      return { show: [] };
    });
    for (let ask = 11; ask <= 13; ++ask) {
      page.emit("hook.ask", { ask, point: "hover", under: {} });
      assert.ok(await until(() => answers().length === ask - 6));
      assert.equal(answers().at(-1).answer.show.length, 1, "the second's, in time, in place of the first's late one");
    }
    assert.ok(await until(() => offs.length === 1));
    assert.deepEqual(offs[0], { point: "hover", why: "Three answers in a row came later than 50 ms." });
    page.emit("hook.ask", { ask: 14, point: "hover", under: {} });
    assert.ok(await until(() => answers().length === 8));
    assert.equal(answers().at(-1).answer.show.length, 1, "the second program's");
    assert.deepEqual(page.asked.findLast((a) => a.method === "hooks.set").params.points, ["hover", "click"]);

    // The card: asked about the selection and the focus; its rows go to the viewer with the
    // program's name, to say whose they are.
    await second.request("hooks.set", { points: ["hover", "card"] });
    assert.deepEqual(page.asked.findLast((a) => a.method === "hooks.set").params.points, ["hover", "click", "card"]);
    const cards = [];
    second.handle("hook.card", (params) => {
      cards.push(params);
      return { title: "Bolt", rows: [{ kind: "value", key: "Mass", value: "12 g" }] };
    });
    const selection = { count: 1, selected: [{ document: 0, node: 3, name: "bolt", path: ["#5"] }] };
    page.emit("hook.ask", { ask: 15, point: "card", selection, focus: { layer: "review", item: "a" } });
    assert.ok(await until(() => answers().length === 9));
    assert.deepEqual(cards, [{ selection, focus: { layer: "review", item: "a" } }]);
    assert.deepEqual(answers()[8], { ask: 15, owner: answers()[8].owner, answer: {
      rows: [{ kind: "value", key: "Mass", value: "12 g" }], title: "Bolt", program: "hooks-second" } });

    // The default and a show: the viewer keeps its own hover, and shows that as well.
    second.handle("hook.hover", () => ({ default: true, show: [{ target: { part: "#7" }, tone: "note" }] }));
    page.emit("hook.ask", { ask: 16, point: "hover", under: {} });
    assert.ok(await until(() => answers().length === 10));
    assert.deepEqual(answers()[9].answer, { show: [{ target: { part: "#7" }, tone: "note" }], default: true });

    // When its programs go, the viewer is told no hook is answered, and asks none.
    second.close();
    first.close();
    assert.ok(await until(() => page.asked.findLast((a) => a.method === "hooks.set").params.points.length === 0));
  } finally {
    first.close();
    second.close();
    page.detach();
  }
});

test("limits: too many requests at once are refused, not queued", async () => {
  let release;
  const held = new Promise((done) => { release = done; });
  const page = fakePage({ "camera.get": () => held });
  viewer.bridge.attach(page.connection);
  const client = await connect({ home });
  try {
    const answers = await Promise.allSettled([
      ...Array.from({ length: 80 }, () => client.request("camera.get")),
      new Promise((done) => setTimeout(done, 200)).then(() => release({})),
    ]);
    const refused = answers.filter((a) => a.status === "rejected");
    assert.equal(refused.length, 80 - 64);
    assert.ok(refused.every((a) => a.reason.code === -32002));
  } finally {
    client.close();
    page.detach();
  }
});

// A raw connection to /client, for frames no client library would send.
async function rawClient() {
  const socket = connectSocket({ host: "127.0.0.1", port: viewer.port });
  await new Promise((done) => socket.once("connect", done));
  socket.write(`GET /client HTTP/1.1\r\nHost: 127.0.0.1:${viewer.port}\r\nUpgrade: websocket\r\n` +
               "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
  await new Promise((done) => socket.once("data", done));
  const closed = new Promise((done) => socket.once("close", () => done(true)));
  return { socket, closed };
}

test("a frame too large, or unmasked, closes the connection", async () => {
  const big = await rawClient();
  const header = Buffer.alloc(14);
  header[0] = 0x81;
  header[1] = 0x80 | 127;
  header.writeBigUInt64BE(BigInt((16 << 20) + 1), 2);
  big.socket.write(header);
  assert.equal(await big.closed, true);

  const unmasked = await rawClient();
  unmasked.socket.write(Buffer.from([0x81, 2, 0x7b, 0x7d]));
  assert.equal(await unmasked.closed, true);
});

test("a client that stops reading gets the newest camera, not every one, and others are unaffected", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const slow = await rawClient();
  const token = JSON.parse(readFileSync(join(home, "run.json"), "utf8")).token;
  const send = (message) => {
    const payload = Buffer.from(JSON.stringify(message));
    const head = payload.length < 126 ? Buffer.from([0x81, 0x80 | payload.length])
                                      : Buffer.from([0x81, 0x80 | 126, payload.length >> 8, payload.length & 255]);
    slow.socket.write(Buffer.concat([head, Buffer.alloc(4), payload])); // a zero mask
  };
  let text = "";
  slow.socket.on("data", (chunk) => { text += chunk.toString("latin1"); });
  send({ jsonrpc: "2.0", id: 1, method: "hello", params: { token, protocols: [1] } });
  send({ jsonrpc: "2.0", id: 2, method: "subscribe", params: { events: ["camera"] } });
  assert.ok(await until(() => text.includes('"id":2')));
  slow.socket.pause();
  const padding = "x".repeat(100_000);
  for (let i = 0; i < 200; ++i) page.emit("camera", { frame: i, padding });
  slow.socket.resume();
  assert.ok(await until(() => text.includes('"frame":199')), "the newest arrives");
  const frames = [...text.matchAll(/"frame":(\d+)/g)].map((m) => Number(m[1]));
  assert.ok(frames.length < 200, `${frames.length} cameras of 200 sent`);
  assert.deepEqual(frames, [...frames].sort((a, b) => a - b), "in order");
  slow.socket.destroy();
  page.detach();
});

test("the page lists who is connected, and the person can disconnect one", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const lists = () => page.asked.filter((a) => a.method === "clients").map((a) => a.params.sessions.map((s) => s.name));
  const glint = await connect({ home, client: { name: "glint", version: "0.4.0" } });
  assert.ok(await until(() => JSON.stringify(lists().at(-1)) === JSON.stringify(["glint"])), JSON.stringify(lists()));
  const closed = new Promise((done) => { glint.onclose = done; });
  const id = page.asked.filter((a) => a.method === "clients").at(-1).params.sessions[0].id;
  page.emit("client.disconnect", { id });
  await closed;
  assert.ok(await until(() => lists().at(-1).length === 0));
  page.detach();
});

test("the Python client says hello, asks, and hears events", { skip: !pythonAvailable() }, async () => {
  const page = fakePage({ "api.describe": () => ({ names: ["rotor.stl"] }) });
  viewer.bridge.attach(page.connection);
  const script = `
import sys
sys.path.insert(0, ${JSON.stringify(new URL("../client/python", import.meta.url).pathname)})
from geometryview_client import connect, ViewerError
viewer = connect(home=${JSON.stringify(home)}, client={"name": "py"})
assert viewer.welcome["protocol"] == "1.2"
print(viewer.request("describe")["names"][0])
try:
    viewer.request("layers.patch", {"id": "none"})
except ViewerError as error:
    print(error.code)
viewer.subscribe(["selection"])
print("subscribed", flush=True)
for event, params in viewer.events():
    print(event, params["count"])
    break
viewer.close()
`;
  const { spawn } = await import("node:child_process");
  const python = spawn("python3", ["-I", "-c", script], { stdio: ["ignore", "pipe", "inherit"] });
  let output = "";
  python.stdout.on("data", (chunk) => { output += chunk; });
  assert.ok(await until(() => output.includes("subscribed"), 10_000), output);
  page.emit("selection", { count: 3 });
  const code = await new Promise((done) => python.once("exit", done));
  assert.equal(code, 0);
  assert.deepEqual(output.trim().split("\n"), ["rotor.stl", "-32003", "subscribed", "selection 3"]);
  page.detach();
});

test("the Python client answers the viewer's hook questions as they come", { skip: !pythonAvailable() }, async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const script = `
import sys
sys.path.insert(0, ${JSON.stringify(new URL("../client/python", import.meta.url).pathname)})
from geometryview_client import connect
viewer = connect(home=${JSON.stringify(home)}, client={"name": "py-hooks"}, protocols=(2,))
def click(params):
    if params["under"].get("node") == 3:
        return {"select": [{"part": "#5"}]}
    raise ValueError("not a part")
viewer.handle("hook.click", click)
print(viewer.request("hooks.set", {"points": ["click"]})["points"]["click"])
viewer.subscribe(["selection"])
print("hooked", flush=True)
for event, params in viewer.events():
    print(event, params["count"])
    break
viewer.close()
`;
  const { spawn } = await import("node:child_process");
  const python = spawn("python3", ["-I", "-c", script], { stdio: ["ignore", "pipe", "inherit"] });
  let output = "";
  python.stdout.on("data", (chunk) => { output += chunk; });
  try {
    assert.ok(await until(() => output.includes("hooked"), 10_000), output);
    const answers = () => page.asked.filter((a) => a.method === "hook.answer").map((a) => a.params.answer);
    page.emit("hook.ask", { ask: 1, point: "click", under: { document: 0, node: 3 } });
    page.emit("hook.ask", { ask: 2, point: "click", under: {} });
    assert.ok(await until(() => answers().length === 2, 5000));
    // Its answer, and where it failed, the default: the viewer goes on.
    assert.deepEqual(answers(), [{ select: [{ part: "#5" }] }, { default: true }]);
    page.emit("selection", { count: 1 });
    assert.equal(await new Promise((done) => python.once("exit", done)), 0);
    assert.deepEqual(output.trim().split("\n"), ["owner", "hooked", "selection 1"]);
  } finally {
    python.kill();
    page.detach();
  }
});

function pythonAvailable() {
  try {
    return execFileSync("python3", ["-c", "import sys; print(sys.version_info >= (3, 9))"]).toString().trim() === "True";
  } catch {
    return false;
  }
}

// The Mac app as the launcher meets it, through its network service: it joins at /viewer with the
// token, saying its version (the launcher's, unless given), answers each request with its handler's
// result, or an error, and keeps what it was asked.
const launcherVersion = JSON.parse(readFileSync(new URL("../package.json", import.meta.url))).version;
async function fakeApp(port, token, handlers = {}, { version = launcherVersion } = {}) {
  const asked = [];
  const socket = new WebSocket(`ws://127.0.0.1:${port}/viewer`);
  await new Promise((done, fail) => {
    socket.onopen = done;
    socket.onerror = fail;
  });
  const hello = new Promise((done) => {
    socket.onmessage = (event) => {
      const message = JSON.parse(event.data);
      if (message.id === 0) {
        done(message);
        return;
      }
      asked.push({ method: message.method, params: message.params });
      Promise.resolve().then(() => (handlers[message.method] ?? (() => ({})))(message.params)).then(
        (result) => socket.send(JSON.stringify({ id: message.id, result })),
        (error) => socket.send(JSON.stringify({ id: message.id, error: error.message, code: error.code })));
    };
  });
  socket.send(JSON.stringify({ jsonrpc: "2.0", id: 0, method: "hello",
                               params: { token, viewer: { surface: "mac", version } } }));
  const answer = await hello;
  const closed = new Promise((done) => socket.addEventListener("close", done));
  return { asked, answer, close: async () => { socket.close(); await closed; } };
}

test("the Mac app joins at /viewer with the token; nothing else may", async () => {
  // A browser's request, or one naming another host, is refused before a word is said.
  assert.equal(await upgrade({ Origin: `http://127.0.0.1:${viewer.port}` }, "/viewer"), 403);
  assert.equal(await upgrade({ Host: `evil.example:${viewer.port}` }, "/viewer"), 403);
  // A wrong token is refused and closed.
  const refused = await fakeApp(viewer.port, "0".repeat(32));
  assert.equal(refused.answer.error.code, -32001);
  await refused.close();
  assert.equal(viewer.bridge.kind, null);

  const app = await fakeApp(viewer.port, viewer.clientToken, { "api.describe": () => ({ names: ["rotor.stl"] }) });
  try {
    assert.equal(app.answer.result.protocol, "1.2");
    assert.equal(viewer.bridge.kind, "mac");
    const client = await connect({ home });
    try {
      assert.deepEqual(client.welcome.host, { version: launcherVersion, surface: "mac" });
      assert.deepEqual(await client.request("describe"), { names: ["rotor.stl"] });
      assert.equal(app.asked.at(-1).method, "api.describe");
    } finally {
      client.close();
    }
  } finally {
    await app.close();
  }
  assert.ok(await until(() => viewer.bridge.kind === null));
  // An app older than the launcher: programs are offered what it does, as its welcome says.
  const older = await fakeApp(viewer.port, viewer.clientToken, {}, { version: "0.12.0" });
  try {
    const client = await connect({ home, protocols: [2, 1] });
    try {
      assert.deepEqual(client.welcome.host, { version: "0.12.0", surface: "mac", connected: true });
      assert.equal(client.welcome.protocol, "2.1");
      assert.ok(!client.welcome.methods.includes("views.set"));
      await assert.rejects(client.request("draw.focus", {}), (error) => error.code === -32005);
      assert.deepEqual(validate(welcomeSchema, client.welcome), []);
    } finally {
      client.close();
    }
  } finally {
    await older.close();
  }
  assert.ok(await until(() => viewer.bridge.kind === null));
});

test("the Mac app joins with a challenge each way: the launcher proves it holds the token first, then the app; " +
     "the token itself never crosses", async () => {
  const proof = (who, nonce) => createHmac("sha256", viewer.clientToken).update(`${who}:${nonce}`).digest("hex");
  const hello = (params) => JSON.stringify({ jsonrpc: "2.0", id: 0, method: "hello",
                                             params: { viewer: { surface: "mac", version: "0.13.1" }, ...params } });
  // A connection at /viewer, as the app's network service makes one, and what it hears, in turn.
  const join = async () => {
    const socket = new WebSocket(`ws://127.0.0.1:${viewer.port}/viewer`);
    await new Promise((done, fail) => { socket.onopen = done; socket.onerror = fail; });
    const heard = [];
    const waiting = [];
    socket.onmessage = (event) => {
      const message = JSON.parse(event.data);
      if (waiting.length > 0) waiting.shift()(message);
      else heard.push(message);
    };
    const closed = new Promise((done) => socket.addEventListener("close", (event) => done(event.code)));
    return { send: (text) => socket.send(text), closed, close: () => socket.close(),
             next: () => (heard.length > 0 ? Promise.resolve(heard.shift()) : new Promise((done) => waiting.push(done))) };
  };

  // Its challenge: the launcher answers with its proof, and a challenge of its own; not joined yet.
  const ours = randomBytes(32).toString("hex");
  const wrong = await join();
  wrong.send(hello({ challenge: ours }));
  const asked = (await wrong.next()).result;
  assert.equal(asked.proof, proof("launcher", ours));
  assert.match(asked.challenge, /^[0-9a-f]{64}$/);
  assert.equal(asked.token, undefined);
  assert.equal(viewer.bridge.kind, null, "not joined until the app proves it too");
  // A wrong proof is refused, and closed.
  wrong.send(hello({ proof: proof("viewer", "0".repeat(64)) }));
  assert.equal((await wrong.next()).error.code, -32001);
  assert.equal(await wrong.closed, 1008);
  // Once challenged, the token in place of a proof is refused too; and a challenge that isn't one.
  const token = await join();
  token.send(hello({ challenge: ours }));
  await token.next();
  token.send(hello({ token: viewer.clientToken }));
  assert.equal((await token.next()).error.code, -32001);
  await token.closed;
  const short = await join();
  short.send(hello({ challenge: "abc" }));
  assert.equal((await short.next()).error.code, -32001);
  await short.closed;
  assert.equal(viewer.bridge.kind, null);

  // Proven each way: welcomed, and the app is the viewer.
  const app = await join();
  app.send(hello({ challenge: randomBytes(32).toString("hex") }));
  const theirs = (await app.next()).result.challenge;
  app.send(hello({ proof: proof("viewer", theirs) }));
  assert.equal((await app.next()).result.protocol, "1.2");
  assert.equal(viewer.bridge.kind, "mac");
  app.close();
  await app.closed;
  assert.ok(await until(() => viewer.bridge.kind === null));
});

test("a program's file reaches the Mac app as the person's do: asked to join, told to expect it", async () => {
  const folder = mkdtempSync(join(tmpdir(), "geometryview-app-"));
  const launched = [];
  let app = null;
  let page = null;
  const files = [{ name: "rotor.stl", bytes: 20, hash: "00".repeat(16) }];
  const launcher = await startViewer({
    home: folder, runFile: true,
    // The app joins when asked to, as its network service does.
    launchApp: async (target) => {
      launched.push(target);
      if (target === "geometryview://connect") {
        app = await fakeApp(launcher.port, launcher.clientToken, { "api.describe": () => ({ names: ["rotor.stl"], files }) });
      }
    },
    launch: async () => {
      page = fakePage({ "api.describe": () => ({ names: ["rotor.stl"], files }) });
      launcher.bridge.attach(page.connection);
    },
  });
  const client = await connect({ home: folder });
  try {
    // With no viewer, on a Mac with the app, the app.
    assert.deepEqual(await client.request("open", { path: model }), { names: ["rotor.stl"], files });
    const real = realpathSync(model);
    assert.deepEqual(launched, ["geometryview://connect", real]);
    const asked = app.asked.filter((a) => ["open", "opened", "api.describe"].includes(a.method));
    assert.deepEqual(asked.map((a) => a.method), ["open", "opened", "api.describe"]);
    assert.deepEqual(asked[0].params, { path: real, name: "rotor.stl", add: false });
    assert.deepEqual(asked[1].params, { path: real });

    // Joined, it isn't asked again; the browser, asked for, opens beside it and takes requests.
    await client.request("open", { path: model, add: true });
    assert.deepEqual(launched, ["geometryview://connect", real, real]);
    assert.equal(app.asked.filter((a) => a.method === "open").at(-1).params.add, true);
    await client.request("open", { path: model, where: "browser" });
    assert.equal(launcher.bridge.kind, "browser");
    assert.equal(page.asked.find((a) => a.method === "open").params.name, "rotor.stl");
    await client.request("open", { path: model, where: "app" });
    assert.equal(launcher.bridge.kind, "mac");
    await assert.rejects(client.request("open", { path: model, where: "phone" }), (error) => error.code === -32602);
  } finally {
    client.close();
    await app?.close();
    page?.detach();
    await launcher.close();
  }
  // Without the app, asking for it is refused, with where else it can open.
  const bare = await startViewer({ home: folder, runFile: true });
  const other = await connect({ home: folder });
  try {
    await assert.rejects(other.request("open", { path: model, where: "app" }),
                         (error) => error.code === -32005 && error.data.where[0] === "browser");
  } finally {
    other.close();
    await bare.close();
  }
});

test("pictures: what the person sees, from either viewer; other views as render_view draws them", async () => {
  const folder = mkdtempSync(join(tmpdir(), "geometryview-app-"));
  const drawn = [];
  const launcher = await startViewer({
    home: folder, runFile: true,
    renderNative: async (path, view) => {
      drawn.push({ path, view });
      return { png: Buffer.from("native") };
    },
  });
  const client = await connect({ home: folder });
  const drawer = await connect({ home: folder, protocols: [2, 1] });
  let opened = [{ name: "rotor.stl", path: model }];
  const page = fakePage({ picture: () => ({ png: "cGFnZQ==", width: 2, height: 2 }),
                          "api.describe": () => ({ names: opened.map((f) => f.name), files: opened }) });
  launcher.bridge.attach(page.connection);
  let app = null;
  try {
    // The page pictures what the person sees. Another view, asked for by name as render_view takes
    // it, is drawn apart, by gcli, and never in the view the person is looking at.
    assert.deepEqual(await client.request("picture"), { png: "cGFnZQ==", width: 2, height: 2 });
    const before = drawn.length;
    await client.request("picture", { style: "blueprint", colour: "mono", section: [{ axis: "z", at: 0.5 }],
                                      width: 64, height: 48 });
    assert.ok(!page.asked.some((a) => a.method === "picture" && Object.keys(a.params).length > 0),
              "the person's view is left alone");
    assert.equal(drawn.length, before + 1);
    assert.equal(drawn.at(-1).path, model);
    const asked = drawn.at(-1).view;
    assert.equal(asked.style, 3);
    assert.equal(asked.colour, 2);
    assert.equal(asked.section, "z0.5");
    assert.deepEqual([asked.width, asked.height, asked.azimuth, asked.elevation], [64, 48, 35, 25]);
    await assert.rejects(client.request("picture", { width: 1e6 }), (error) => error.code === -32602);
    await assert.rejects(client.request("picture", { section: "z" }), (error) => error.code === -32602);
    await assert.rejects(client.request("picture", { focus: "a" }), (error) => error.code === -32602);
    // A file dropped on the page has no path for gcli to read: another view of it isn't offered.
    opened = [{ name: "dropped.stl" }];
    await assert.rejects(client.request("picture", { view: "top" }),
                         (error) => error.code === -32005 && /opened by its path/.test(error.message));
    assert.ok(!page.asked.some((a) => a.method === "picture" && Object.keys(a.params).length > 0));
    page.detach();

    // The app pictures what the person sees; another view of its one file comes from gcli.
    app = await fakeApp(launcher.port, launcher.clientToken, {
      picture: () => ({ png: "YXBw", width: 3, height: 3 }),
      "api.files": () => ({ files: [{ name: "rotor.stl", path: model }] }),
      "drawing.set": ({ params }) => ({ drawing: params.id, items: params.items.length, drawn: params.items.length }),
    });
    assert.deepEqual(await client.request("picture"), { png: "YXBw", width: 3, height: 3 });
    assert.deepEqual(app.asked.at(-1), { method: "picture", params: {} });
    const native = await client.request("picture", { view: "top", width: 64, height: 48 });
    assert.deepEqual(native, { png: Buffer.from("native").toString("base64"), width: 64, height: 48 });
    assert.equal(drawn.at(-1).path, model);
    assert.deepEqual([drawn.at(-1).view.azimuth, drawn.at(-1).view.elevation, drawn.at(-1).view.style], [0, 89.9, 0]);

    // A session's drawings go with its pictures: a mesh kept by its id with the points it had.
    const sheet = { kind: "mesh", id: "sheet", positions: [0, 0, 0, 1, 0, 0, 0, 1, 0], triangles: [0, 1, 2] };
    await drawer.request("draw.set", { id: "sim", items: [{ ...sheet, field: { values: [0, 1, 2] } }] });
    await drawer.request("draw.set", { id: "sim", items: [{ kind: "mesh", id: "sheet", field: { values: [2, 1, 0] } }] });
    assert.deepEqual(app.asked.filter((a) => a.method === "drawing.set").at(-1).params.params.items[0],
                     { kind: "mesh", id: "sheet", field: { values: [2, 1, 0] } }, "sent as given");
    await drawer.request("picture", { view: "top", width: 64, height: 48 });
    assert.deepEqual(JSON.parse(drawn.at(-1).view.drawings),
                     [{ id: "sim", items: [{ ...sheet, field: { values: [2, 1, 0] } }] }]);
  } finally {
    client.close();
    drawer.close();
    await app?.close();
    await launcher.close();
  }
});

test("programs' commands and panels: shown in the order declared, used by the person, gone with their program", async () => {
  // The page grants each command the key it asks for unless an earlier one has it, as the core does.
  const page = fakePage({
    programs: ({ programs }) => {
      const given = new Set(["f"]);
      return {
        programs: programs.map((p) => ({
          client: p.client, problems: [],
          commands: p.commands.map((c) => (c.key && !given.has(c.key) && given.add(c.key)
            ? { id: c.id, key: c.key } : { id: c.id, refused: "another command has this key" })),
        })),
      };
    },
  });
  viewer.bridge.attach(page.connection);
  const glint = await connect({ home, client: { name: "glint", version: "0.4.0" } });
  const measure = await connect({ home, client: { name: "measure" } });
  const agent = await connect({ home, client: { name: "agent" } });
  try {
    const declared = () => page.asked.filter((a) => a.method === "programs").map((a) => a.params.programs);
    const heard = { glint: [], measure: [] };
    glint.on("command", (params) => heard.glint.push(params));
    measure.on("command", (params) => heard.measure.push(params));

    // Each program's answer is its own: its keys, or why one was refused.
    assert.deepEqual(await glint.request("commands.set", { commands: [{ id: "next", title: "Next finding", key: "n" }] }),
                     { shown: true, commands: [{ id: "next", key: "n" }], problems: [] });
    assert.deepEqual(await measure.request("commands.set", { commands: [{ id: "measure", title: "Measure", key: "n" }] }),
                     { shown: true, commands: [{ id: "measure", refused: "another command has this key" }], problems: [] });
    assert.deepEqual((await measure.request("panels.set", { id: "result", title: "Result",
                                                            rows: [{ kind: "value", key: "Distance", value: "12 mm" }] })).shown, true);
    assert.deepEqual(declared().at(-1).map((p) => [p.name, p.commands.length, p.panels.length]),
                     [["glint", 1, 0], ["measure", 1, 1]]);
    await assert.rejects(measure.request("panels.clear", { id: "nope" }), (error) => error.code === -32003);
    await assert.rejects(glint.request("commands.set", { commands: [{ id: "x", title: "x".repeat(40_000) }] }),
                         (error) => error.code === -32002);
    assert.equal(declared().at(-1)[0].commands[0].id, "next", "a refused change keeps what was there");

    // The person used glint's command, and measure's: each hears only its own, unasked.
    const [glintId, measureId] = declared().at(-1).map((p) => p.client);
    page.emit("command", { client: glintId, command: "next" });
    page.emit("command", { client: measureId, command: "result", panel: "result", value: true });
    assert.ok(await until(() => heard.glint.length === 1 && heard.measure.length === 1));
    assert.deepEqual(heard.glint, [{ command: "next" }]);
    assert.deepEqual(heard.measure, [{ command: "result", panel: "result", value: true }]);

    // Another program sees every command, and uses one as the person would.
    const listed = (await agent.request("commands.list")).commands;
    assert.deepEqual(listed.map((c) => [c.client.name, c.id, c.key]), [["glint", "next", "n"], ["measure", "measure", null]]);
    await agent.request("commands.run", { client: glintId, command: "next" });
    assert.ok(await until(() => heard.glint.length === 2));
    await assert.rejects(agent.request("commands.run", { client: glintId, command: "nope" }), (error) => error.code === -32602);

    // As MCP's run_command lists and runs them, for an AI app.
    const runCommand = tools.find((tool) => tool.name === "run_command");
    const homeBefore = process.env.GEOMETRYVIEW_HOME;
    process.env.GEOMETRYVIEW_HOME = home;
    try {
      assert.equal((await runCommand.call({}))[0].text, "Commands the programs connected to the viewer offer:\n" +
                   "- glint 0.4.0: next (Next finding, key N)\n- measure: measure (Measure)");
      assert.equal((await runCommand.call({ command: "Next finding" }))[0].text, "Ran glint's next (Next finding).");
      assert.ok(await until(() => heard.glint.length === 3));
      await assert.rejects(runCommand.call({ command: "next", program: "measure" }), /No program offers the command next/);
    } finally {
      if (homeBefore === undefined) delete process.env.GEOMETRYVIEW_HOME;
      else process.env.GEOMETRYVIEW_HOME = homeBefore;
    }

    // A page that connects is told them all; a program that leaves takes its own.
    const later = fakePage({ programs: () => ({ programs: [] }) });
    viewer.bridge.attach(later.connection);
    assert.ok(await until(() => later.asked.some((a) => a.method === "programs")));
    assert.equal(later.asked.find((a) => a.method === "programs").params.programs.length, 2);
    later.detach();
    glint.close();
    assert.ok(await until(() => JSON.stringify(declared().at(-1).map((p) => p.name)) === '["measure"]'), JSON.stringify(declared().at(-1)));
    await measure.request("panels.clear", {});
    await measure.request("commands.set", { commands: [] });
    assert.deepEqual(declared().at(-1), []);
  } finally {
    glint.close();
    measure.close();
    agent.close();
    page.detach();
  }
});

test("an extension inside a page the launcher opened: its session at /inside, with the page's token and origin", async () => {
  const own = `http://127.0.0.1:${viewer.port}`;
  // Only the page's own origin with its token: not a program's request, not another site's, not
  // another token.
  assert.equal(await upgrade({}, `/inside?token=${viewer.token}`), 403);
  assert.equal(await upgrade({ Origin: "https://example.com" }, `/inside?token=${viewer.token}`), 403);
  assert.equal(await upgrade({ Origin: own }, `/inside?token=${viewer.clientToken}`), 403);
  assert.equal(await upgrade({ Origin: own }, "/inside"), 403);

  const files = [{ name: "rotor.stl", bytes: 10, hash: "0".repeat(32), path: "/Users/someone/parts/rotor.stl" }];
  const page = fakePage({ "api.describe": () => ({ names: ["rotor.stl"], files }) });
  viewer.bridge.attach(page.connection);
  const socket = new WebSocket(`ws://127.0.0.1:${viewer.port}/inside?token=${viewer.token}`, { headers: { Origin: own } });
  const answers = new Map();
  const offs = [];
  const models = [];
  let took; // what its library says the answer took it, as api/inside.js does
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    // The viewer asks what hover lights: answered 10 ms on, later than an extension inside may.
    if (message.method === "hook.hover") {
      setTimeout(() => socket.send(JSON.stringify({ jsonrpc: "2.0", id: message.id, result: { show: [] },
                                                    ...(took === undefined ? {} : { tookMs: took }) })), 10);
    } else if (message.method === "hooks.off") {
      offs.push(message.params);
    } else if (message.method === "model") {
      models.push(message.params);
    } else {
      answers.set(message.id, message);
    }
  };
  await new Promise((done, fail) => {
    socket.onopen = done;
    socket.onerror = fail;
  });
  const ask = async (id, method, params = {}) => {
    socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
    assert.ok(await until(() => answers.has(id)), method);
    return answers.get(id);
  };
  try {
    // Hello says what it is: no token, since the page vouched for it.
    const hello = await ask(1, "hello", { protocols: [2, 1], client: { name: "checks", version: "1.0" },
                                          inside: { id: "dev.checks", permissions: { network: ["https://a.example", 7] } } });
    assert.equal(hello.result.protocol, "2.3");
    assert.deepEqual(hello.result.inside, { id: "dev.checks", permissions: { network: ["https://a.example"] } });
    assert.ok(await until(() => viewer.clients.sessions.some((s) => s.name === "checks")), "listed as connected");
    // No file by path, and none of the others' commands, which are the AI app's to list and run:
    // its capability report lists none of them, and its storage, which it has by its id.
    for (const method of ["open", "commands.list", "commands.run"]) {
      assert.ok(!hello.result.methods.includes(method), `${method} isn't offered`);
    }
    assert.ok(hello.result.methods.includes("draw.set") && hello.result.methods.includes("storage.get"));
    assert.ok(hello.result.groups.includes("storage"));
    assert.deepEqual(validate(welcomeSchema, hello.result), []);
    assert.equal((await ask(2, "open", { path: "/etc/hosts" })).error.code, -32005);
    assert.equal((await ask(3, "commands.list")).error.code, -32005);
    assert.equal((await ask(4, "commands.run", { client: 1, command: "x" })).error.code, -32005);
    assert.equal((await ask(5, "hello", { protocols: [2] })).error.code, -32600, "hello was said");
    // Its files by name, not where they are on this computer.
    assert.deepEqual((await ask(20, "describe")).result.files, [{ name: "rotor.stl", bytes: 10, hash: "0".repeat(32) }]);
    await ask(21, "subscribe", { events: ["model"] });
    page.emit("model", { names: ["rotor.stl"], files: [{ name: "rotor.stl", path: files[0].path }] });
    assert.ok(await until(() => models.length === 1));
    assert.deepEqual(models[0].files, [{ name: "rotor.stl" }]);

    // Its hooks' answers have less time than a program's outside: three later than 4 ms take it.
    // What counts is the time it says it took, from hearing the ask to answering, and not the
    // viewer's wait on either side, as an iPhone's while it draws a frame: 10 ms there and back,
    // but half a millisecond its own, are in time.
    assert.deepEqual(hello.result.hooks.budgetMs, { hover: 4, click: 16, card: 16 });
    assert.deepEqual((await ask(6, "hooks.set", { points: ["hover"] })).result, { points: { hover: "owner" } });
    const answered = () => page.asked.filter((a) => a.method === "hook.answer").length;
    took = 0.5;
    for (let n = 1; n <= 4; ++n) {
      page.emit("hook.ask", { ask: 100 + n, point: "hover", under: {} });
      assert.ok(await until(() => answered() === n));
    }
    assert.equal(offs.length, 0, "in time by its own count");
    // Saying it took 9 ms, or saying nothing, is late: the third in a row takes the point.
    for (const [n, said] of [[5, 9], [6, undefined], [7, 9]]) {
      took = said;
      page.emit("hook.ask", { ask: 100 + n, point: "hover", under: {} });
      assert.ok(await until(() => answered() === n));
    }
    assert.ok(await until(() => offs.length === 1));
    assert.deepEqual(offs[0], { point: "hover", why: "Three answers in a row came later than 4 ms." });
  } finally {
    socket.close();
    page.detach();
  }
  assert.ok(await until(() => !viewer.clients.sessions.some((s) => s.name === "checks")));
});

test("an extension inside the Mac app, through its network service: a program's session that says it is an extension's", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const socket = new WebSocket(`ws://127.0.0.1:${viewer.port}/client`);
  const answers = new Map();
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    // Answered 10 ms on: in a program's time, which a relayed extension's answers have.
    if (message.method === "hook.hover") {
      setTimeout(() => socket.send(JSON.stringify({ jsonrpc: "2.0", id: message.id, result: { show: [] } })), 10);
    } else {
      answers.set(message.id, message);
    }
  };
  await new Promise((done, fail) => {
    socket.onopen = done;
    socket.onerror = fail;
  });
  const ask = async (id, method, params = {}) => {
    socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
    assert.ok(await until(() => answers.has(id)), method);
    return answers.get(id);
  };
  try {
    // The network service gives its hello the launcher's token.
    const hello = await ask(1, "hello", { token: viewer.clientToken, protocols: [2, 1],
                                          client: { name: "relayed", version: "1.0" },
                                          inside: { id: "dev.relayed", permissions: { network: [] } } });
    assert.deepEqual(hello.result.inside, { id: "dev.relayed", permissions: { network: [] } });
    // Trusted as an extension: no file by path, none of the others' commands.
    assert.equal((await ask(2, "open", { path: "/etc/hosts" })).error.code, -32005);
    assert.equal((await ask(3, "commands.list")).error.code, -32005);
    // Timed as a program: three answers 10 ms on keep the hook.
    assert.deepEqual(hello.result.hooks.budgetMs, { hover: 50, click: 200, card: 200 });
    assert.deepEqual((await ask(4, "hooks.set", { points: ["hover"] })).result, { points: { hover: "owner" } });
    for (let n = 1; n <= 3; ++n) {
      page.emit("hook.ask", { ask: 200 + n, point: "hover", under: {} });
      assert.ok(await until(() => page.asked.filter((a) => a.method === "hook.answer").length === n));
    }
    assert.ok(page.asked.filter((a) => a.method === "hook.answer").every((a) => a.params.owner !== ""),
              "it answered each");
    assert.equal([...answers.values()].filter((m) => m.method === "hooks.off").length, 0);
  } finally {
    socket.close();
    page.detach();
  }
});

test("protocol 2: a program's HTML panels, beside the view or in a sheet, and their messages", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const client = await connect({ home, protocols: [2], client: { name: "panels" } });
  const old = await connect({ home, client: { name: "old" } });
  const heard = [];
  client.on("html.message", (params) => heard.push(["message", params]));
  client.on("html.closed", (params) => heard.push(["closed", params]));
  const last = (method) => page.asked.findLast((a) => a.method === method)?.params;
  let again = null;
  try {
    assert.deepEqual(client.welcome.html, { most: 4, bytes: 2 << 20, messageBytes: 1 << 20, where: ["side", "sheet"] });
    assert.ok(client.welcome.methods.includes("html.show"));
    assert.ok(client.welcome.events.includes("html.message"));
    await assert.rejects(old.request("html.show", { id: "a", html: "" }), (error) => error.code === -32601);

    // Shown as given, with its program's name, and sized within the viewer's bounds.
    assert.deepEqual(await client.request("html.show", { id: "controls", title: "Controls", html: "<p>hi</p>" }),
                     { shown: true });
    const shown = last("html.show");
    assert.match(shown.owner, /^c\d+$/);
    assert.deepEqual({ ...shown, owner: "" }, { owner: "", id: "controls", title: "Controls", html: "<p>hi</p>",
                                                where: "side", height: 240, program: "panels" });
    await client.request("html.show", { id: "big", html: "", where: "sheet", width: 5000, height: 1 });
    assert.deepEqual([last("html.show").width, last("html.show").height], [1200, 160]);
    for (const params of [{ id: "", html: "" }, { id: "a", html: 3 }, { id: "a", html: "", where: "top" },
                          { id: "a", html: "", height: "tall" }]) {
      await assert.rejects(client.request("html.show", params), (error) => error.code === -32602, JSON.stringify(params));
    }
    await assert.rejects(client.request("html.show", { id: "huge", html: "x".repeat((2 << 20) + 1) }),
                         (error) => error.code === -32002);
    await client.request("html.show", { id: "three", html: "" });
    await client.request("html.show", { id: "four", html: "" });
    await assert.rejects(client.request("html.show", { id: "five", html: "" }), (error) => error.code === -32002);
    await client.request("html.show", { id: "four", html: "<p>again</p>" }); // in place of the one before

    // Messages both ways, each to its own.
    await client.request("html.post", { id: "controls", message: { step: 3 } });
    assert.deepEqual(last("html.post"), { owner: shown.owner, id: "controls", message: { step: 3 } });
    await assert.rejects(client.request("html.post", { id: "nine", message: 1 }), (error) => error.code === -32003);
    page.emit("html.message", { owner: shown.owner, id: "controls", message: { play: true } });
    page.emit("html.message", { owner: "c99999", id: "controls", message: { play: false } });
    assert.ok(await until(() => heard.length >= 1));
    assert.deepEqual(heard, [["message", { id: "controls", message: { play: true } }]]);

    // Closed by the person: told, and its panel is gone.
    page.emit("html.closed", { owner: shown.owner, id: "controls" });
    assert.ok(await until(() => heard.length === 2));
    assert.deepEqual(heard[1], ["closed", { id: "controls" }]);
    await assert.rejects(client.request("html.post", { id: "controls", message: 1 }), (error) => error.code === -32003);
    await client.request("html.hide", { id: "three" });
    assert.deepEqual(last("html.hide"), { owner: shown.owner, id: "three" });

    // A page that comes again shows those left, as they were.
    page.detach();
    again = fakePage();
    viewer.bridge.attach(again.connection);
    assert.ok(await until(() => again.asked.filter((a) => a.method === "html.show").length === 2));
    assert.deepEqual(again.asked.filter((a) => a.method === "html.show").map((a) => [a.params.id, a.params.html]),
                     [["big", ""], ["four", "<p>again</p>"]]);
  } finally {
    client.close();
    old.close();
  }
  // Its panels go with its session.
  assert.ok(await until(() => again.asked.some((a) => a.method === "html.hide")));
  assert.match(again.asked.find((a) => a.method === "html.hide").params.owner, /^c\d+$/);
  again.detach();
});

test("an extension's storage that can't be read is an error, and left as it is, never written over", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-storage-"));
  try {
    assert.deepEqual(await readStorage(home, "com.example.kept"), {}, "nothing kept yet");
    await writeStorage(home, "com.example.kept", { a: 1 });
    assert.deepEqual(await readStorage(home, "com.example.kept"), { a: 1 });
    const path = join(home, "storage", "com.example.kept.json");
    for (const text of ["{ half written", "[1, 2]", "null"]) {
      writeFileSync(path, text);
      await assert.rejects(readStorage(home, "com.example.kept"), (error) => {
        assert.equal(error.code, -32603);
        assert.match(error.message, /left as it is/);
        return true;
      });
      assert.equal(readFileSync(path, "utf8"), text);
    }
    mkdirSync(join(home, "storage", "com.example.folder.json"));
    await assert.rejects(readStorage(home, "com.example.folder"), /can't be read \(EISDIR\)/);
    await assert.rejects(readStorage(home, "../escape"), /keeps nothing/);
  } finally {
    rmSync(home, { recursive: true, force: true });
  }
});

test("measure_model names any part: by name, by path, the nth of a parent's parts of one name, or unnamed", () => {
  const node = (name, kind, parent) => ({ name, kind, parent, bodies: [0, 1] });
  const nodes = [
    node("asm", "assembly", -1),       // 0
    node("pin", "part", 0),            // 1
    node("pin", "part", 0),            // 2
    node("Plate", "part", 0),          // 3
    node("", "part", 0),               // 4: an STL's part has no name
    node("sub", "assembly", 0),        // 5
    node("pin", "part", 5),            // 6
  ];
  assert.equal(findPart(nodes, "plate"), 3);
  assert.equal(findPart(nodes, "(unnamed part)"), 4);
  assert.equal(findPart(nodes, "asm/(unnamed part)"), 4);
  assert.throws(() => findPart(nodes, "pin"), (error) => {
    // Each path it suggests names one part.
    const suggested = [...error.message.matchAll(/"([^"]+\/[^"]+)"/g)].map((m) => m[1]);
    assert.deepEqual(suggested, ["asm/pin[1]", "asm/pin[2]", "asm/sub/pin"]);
    assert.deepEqual(suggested.map((path) => findPart(nodes, path)), [1, 2, 6]);
    return true;
  });
  assert.throws(() => findPart(nodes, "asm/pin"), /2 parts are named "asm\/pin": name one by its path, as "asm\/pin\[1\]", "asm\/pin\[2\]"/);
  assert.equal(findPart(nodes, "ASM/PIN[2]"), 2);
  assert.equal(findPart(nodes, "pin[2]"), 2, "a step alone, as a name");
  assert.throws(() => findPart(nodes, "asm/pin[3]"), /Nothing's path is/);
});

test("a viewer that stops being the newest is cleared of what programs showed there; the newest is shown it all", async () => {
  const handlers = {
    annotations: ({ text }) => ({ layer: JSON.parse(text).id }),
    "drawing.set": ({ owner, params }) => ({ owner, drawing: params.id, items: params.items.length, drawn: params.items.length }),
    "appearance.set": ({ owner, params }) => ({ owner, appearance: params.id, items: params.items.length }),
    html: () => ({}),
  };
  const first = fakePage(handlers);
  viewer.bridge.attach(first.connection);
  const program = await connect({ home, protocols: [2, 1], client: { name: "moves-along" } });
  const line = { kind: "line", points: [[0, 0, 0], [1, 0, 0]] };
  const methods = (page) => page.asked.map((a) => a.method);
  let second, third;
  try {
    await program.subscribe(["selection"]);
    await program.request("hooks.set", { points: ["hover"] });
    await program.request("commands.set", { commands: [{ id: "check", title: "Check" }] });
    await program.request("layers.set", { schema: "geometryview.annotations/1", id: "mine", title: "Mine", items: [] });
    await program.request("draw.set", { id: "d", items: [line] });
    await program.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, opacity: 0.5 }] });
    await program.request("html.show", { id: "p", html: "<p>Hi</p>", title: "Panel" });
    const before = first.asked.length;

    // A second viewer connects: requests go there now. The first is told to drop it all, and to
    // ask nothing more; the second is shown it all.
    second = fakePage(handlers);
    viewer.bridge.attach(second.connection);
    const wanted = ["subscribe", "hooks.set", "programs", "annotations", "drawing.set", "appearance.set", "html.show"];
    assert.ok(await until(() => wanted.every((m) => methods(second).includes(m))), JSON.stringify(methods(second)));
    const cleared = () => first.asked.slice(before);
    const clearing = ["subscribe", "hooks.set", "programs", "clients", "annotations.clear", "drawing.clear",
                      "appearance.clear", "html.hide"];
    assert.ok(await until(() => clearing.every((m) => cleared().some((a) => a.method === m))), JSON.stringify(cleared()));
    const last = (page, method) => page.asked.findLast((a) => a.method === method).params;
    assert.deepEqual(last(first, "subscribe"), { events: [] });
    assert.deepEqual(last(first, "hooks.set"), { points: [] });
    assert.deepEqual(last(first, "programs"), { programs: [] });
    assert.deepEqual(last(second, "subscribe"), { events: ["selection"] });
    assert.deepEqual(last(second, "hooks.set").points, ["hover"]);
    assert.equal(last(second, "programs").programs[0].commands[0].id, "check");
    assert.equal(JSON.parse(last(second, "annotations").text).title, "Mine");
    assert.deepEqual(last(second, "drawing.set").params.items, [line]);
    assert.equal(last(second, "appearance.set").params.id, "a");
    assert.equal(last(second, "html.show").id, "p");
    assert.ok(!cleared().some((a) => ["annotations", "drawing.set", "appearance.set", "html.show"].includes(a.method)));

    // Events from a viewer no longer the newest are not heard; the newest's are.
    const heard = [];
    program.on("selection", (params) => heard.push(params));
    first.emit("selection", { count: 1 });
    second.emit("selection", { count: 2 });
    assert.ok(await until(() => heard.length === 1));
    assert.deepEqual(heard, [{ count: 2 }]);

    // A hook asked by the newest is answered to it, even if another becomes the newest meanwhile.
    program.handle("hook.hover", async () => {
      await new Promise((done) => setTimeout(done, 20));
      return { show: [] };
    });
    second.emit("hook.ask", { ask: 3, point: "hover", under: {} });
    third = fakePage(handlers);
    viewer.bridge.attach(third.connection);
    assert.ok(await until(() => second.asked.some((a) => a.method === "hook.answer")));
    assert.ok(!third.asked.some((a) => a.method === "hook.answer"));

    // The newest closing, the one before it is the newest again, and is shown it all once more.
    const known = second.asked.length;
    third.detach();
    assert.ok(await until(() => wanted.every((m) => second.asked.slice(known).some((a) => a.method === m))),
              JSON.stringify(second.asked.slice(known).map((a) => a.method)));
  } finally {
    program.close();
    third?.detach();
    second?.detach();
    first.detach();
  }
});

test("what fails with nothing waiting on it is said, unless the viewer it went to went", async () => {
  const { Sessions } = await import("../../Web/viewer/api/sessions.js");
  const warned = [];
  const asked = [];
  let failing = Object.assign(new Error("The viewer's page was closed."), { gone: true });
  const bridge = {
    kind: "browser", connected: true, onevent: null, onattach: null,
    request: async (method) => {
      asked.push(method);
      if (method === "clients") throw failing;
      return {};
    },
  };
  const hub = new Sessions({ bridge, version: "0", order: { ranks: () => new Map(), move() {} },
                             authorise: () => true, warn: (text) => warned.push(text) });
  const connection = { send() {}, close() {}, buffered: 0 };
  hub.attach(connection);
  // Told who is connected as it says hello, the viewer goes: that isn't said.
  connection.onmessage(JSON.stringify({ jsonrpc: "2.0", id: 1, method: "hello", params: { token: "t", protocols: [1] } }));
  assert.ok(await until(() => asked.includes("clients")));
  await new Promise((done) => setTimeout(done, 20));
  assert.deepEqual(warned, []);
  // Another connects, and fails to hear it: that is.
  failing = new Error("The page broke.");
  bridge.onattach();
  assert.ok(await until(() => warned.length > 0));
  assert.deepEqual(warned, ["clients: The page broke."]);
  connection.onclose();
});
