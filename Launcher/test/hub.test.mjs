// The hub (Web/viewer/api/sessions.js) with the launcher's bridge, viewers that keep what the
// engine would, and programs that say hello as the clients do: what each viewer ends up showing as
// sessions come and go, viewers change, and hooks are asked. clients.test.mjs drives it over the
// launcher's sockets; page.test.mjs and app.test.mjs drive the real viewers.

import { test } from "node:test";
import assert from "node:assert/strict";
import { Bridge } from "../src/bridge.mjs";
import { shared } from "../src/shared.mjs";

const { Codes, Sessions } = await import(shared("api/sessions.js"));
const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
const until = async (check, ms = 2000) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (check()) return true;
    await sleep(5);
  }
  return check();
};

// A viewer that keeps what the engine would: layers by id, appearances in the order set (the last
// wins), one focus and one hover, views in the order set (the last shows). `delay` holds a
// method's answer, and what it does, for so many milliseconds; `handlers` answer others.
function fakeViewer({ delay = {}, handlers = {} } = {}) {
  const state = { layers: new Map(), appearances: [], focus: null, hover: null, section: null, views: [],
                  drawings: new Map(), html: new Map(), asked: [], answeredAt: new Map() };
  const present = (owner, method, params) => {
    if (method === "views.set") {
      state.views = state.views.filter((v) => !(v.owner === owner && v.id === params.id));
      state.views.push({ owner, id: params.id });
    } else if (method === "views.clear") {
      state.views = state.views.filter((v) => v.owner !== owner || (params.id !== undefined && v.id !== params.id));
    } else if (method === "draw.focus" || method === "draw.hover") {
      const slot = method === "draw.focus" ? "focus" : "hover";
      if (params.drawing !== undefined) state[slot] = { owner, drawing: params.drawing, item: params.item };
      else if (state[slot]?.owner === owner) state[slot] = null;
    } else if (method === "clear") {
      state.views = state.views.filter((v) => v.owner !== owner);
      for (const slot of ["focus", "hover", "section"]) if (state[slot]?.owner === owner) state[slot] = null;
    }
  };
  const apply = (method, params) => {
    if (method === "annotations") {
      const layer = JSON.parse(params.text);
      state.layers.set(layer.id, layer);
    } else if (method === "annotations.clear") {
      if (params.id) state.layers.delete(params.id);
      else state.layers.clear();
    } else if (method === "appearance.set") {
      state.appearances = state.appearances.filter((a) => !(a.owner === params.owner && a.id === params.params.id));
      state.appearances.push({ owner: params.owner, id: params.params.id, colour: params.params.items[0]?.colour });
    } else if (method === "appearance.clear") {
      state.appearances = state.appearances.filter((a) => a.owner !== params.owner || (params.id && a.id !== params.id));
    } else if (method === "drawing.set") {
      state.drawings.set(`${params.owner}/${params.params.id}`, params.params.items.length);
    } else if (method === "drawing.clear") {
      for (const key of [...state.drawings.keys()]) {
        if (key.startsWith(`${params.owner}/`) && (!params.id || key === `${params.owner}/${params.id}`)) state.drawings.delete(key);
      }
    } else if (method === "present") {
      present(params.owner, params.method, params.params ?? {});
    } else if (method === "section" && params.owner !== undefined) {
      // As the engine keeps a session's: one, the last set, until its owner clears it.
      if (params.planes?.length > 0) state.section = { owner: params.owner, planes: params.planes.length };
      else if (state.section?.owner === params.owner) state.section = null;
    } else if (method === "html.show") {
      state.html.set(`${params.owner}/${params.id}`, params.title);
    } else if (method === "html.hide") {
      for (const key of [...state.html.keys()]) {
        if (key.startsWith(`${params.owner}/`) && (!params.id || key === `${params.owner}/${params.id}`)) state.html.delete(key);
      }
    }
  };
  const answerOf = async (method, params) => {
    if (handlers[method]) return handlers[method](params);
    if (method === "drawing.set") return { owner: params.owner, drawing: params.params.id };
    if (method === "programs") {
      return { programs: params.programs.map((p) => ({ client: p.client, commands: p.commands.map(({ id, key }) => ({ id, ...(key ? { key } : {}) })) })) };
    }
    if (method === "annotations.list") return { layers: [...state.layers.values()].map((l) => ({ id: l.id, shown: true })) };
    return {};
  };
  const connection = {
    send(text) {
      const { id, method, params } = JSON.parse(text);
      state.asked.push({ method, params });
      if (method === "hook.answer") state.answeredAt.set(params.ask, performance.now());
      const answer = async () => {
        let reply;
        try {
          reply = { id, result: await answerOf(method, params) };
          apply(method, params);
        } catch (error) {
          reply = { id, error: error.message, code: error.code };
        }
        connection.onmessage?.(JSON.stringify(reply));
      };
      const ms = typeof delay[method] === "function" ? delay[method](params) : delay[method];
      if (ms) setTimeout(answer, ms);
      else setImmediate(answer);
    },
    close() {
      connection.onclose?.();
    },
  };
  return { connection, state, emit: (event, params) => connection.onmessage(JSON.stringify({ event, params })) };
}

// A program's socket to the hub: it says hello with `token`, asks, and answers hook questions
// with `answerHook(message)`. `inside`, an extension's id: one inside the viewer, with no token.
function program(hub, token, name, { answerHook, protocols = [2, 1], inside = null } = {}) {
  const heard = [];
  const waiting = new Map();
  let next = 1;
  const connection = {
    buffered: 0,
    send(text) {
      const message = JSON.parse(text);
      heard.push({ at: performance.now(), ...message });
      if (typeof message.method === "string" && message.method.startsWith("hook.") && answerHook) {
        Promise.resolve(answerHook(message)).then((result) => {
          if (result !== undefined) connection.onmessage(JSON.stringify({ jsonrpc: "2.0", id: message.id, result }));
        });
        return;
      }
      if (message.id !== undefined && waiting.has(message.id)) {
        waiting.get(message.id)(message);
        waiting.delete(message.id);
      }
    },
    close() {
      connection.onclose();
    },
  };
  hub.attach(connection, { inside: Boolean(inside) });
  const request = (method, params = {}) => new Promise((resolve) => {
    const id = next++;
    waiting.set(id, resolve);
    connection.onmessage(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
  });
  return { connection, heard, request,
           hello: () => request("hello", { token, protocols, client: { name }, ...(inside ? { inside: { id: inside } } : {}) }) };
}

const order = { ranks: (names) => new Map(names.map((n, i) => [n, i])), move() {} };
// "tok" is the person's own programs'; "pkg" and "pkg2" two runs' of a package's program.
const checker = { id: "com.example.check", name: "check", version: "1.0.0" };
const authorise = (token) => (token === "tok" ? true : token.startsWith("pkg") ? { program: checker } : false);
const layer = (id, items = []) => ({ schema: "geometryview.annotations/1", id, title: id, items });

function hubWith(viewer, options = {}) {
  const bridge = new Bridge();
  if (viewer) bridge.attach(viewer.connection);
  return { bridge, hub: new Sessions({ bridge, version: "0.13.1", order, authorise, ...options }) };
}

test("a program that runs again replaces the layers its last run left, on every viewer, and a viewer change brings none back", async () => {
  const older = fakeViewer();
  const { bridge, hub } = hubWith(older);
  const first = program(hub, "pkg", "check");
  await first.hello();
  await first.request("layers.set", layer("findings"));
  // It ends: its layer stays, as a closed session's does, on the viewer it was shown on. A newer
  // viewer isn't shown it.
  first.connection.close();
  const newer = fakeViewer();
  bridge.attach(newer.connection);
  await sleep(20);
  assert.deepEqual([...older.state.layers.keys()], ["c1:findings"]);
  assert.deepEqual([...newer.state.layers.keys()], []);

  // It runs again, with a token of its own: what its last run left goes, from every viewer.
  const second = program(hub, "pkg2", "check");
  await second.hello();
  await second.request("layers.set", layer("findings"));
  assert.ok(await until(() => !older.state.layers.has("c1:findings")), [...older.state.layers.keys()].join());
  assert.deepEqual([...newer.state.layers.keys()], ["c2:findings"]);
  const listed = await second.request("layers.list");
  assert.deepEqual(listed.result.layers.map((l) => l.id), ["findings"]);

  // The newer closes: the older, the newest again, shows its layer once.
  newer.connection.close();
  assert.ok(await until(() => older.state.layers.has("c2:findings")));
  await sleep(20);
  assert.deepEqual([...older.state.layers.keys()], ["c2:findings"]);
  second.connection.close();
  hub.close();
});

test("a session with no identity leaves its layers, as before, for another to keep", async () => {
  const viewer = fakeViewer();
  const { hub } = hubWith(viewer);
  const first = program(hub, "tok", "mine");
  await first.hello();
  await first.request("layers.set", layer("review"));
  first.connection.close();
  const second = program(hub, "tok", "mine");
  await second.hello();
  await second.request("layers.set", layer("review"));
  await sleep(20);
  assert.deepEqual([...viewer.state.layers.keys()].sort(), ["c1:review", "c2:review"]);
  second.connection.close();
});

test("a newer viewer is shown what programs show in the order they showed it, and only the focus and hover held now", async () => {
  const older = fakeViewer();
  const { bridge, hub } = hubWith(older);
  const one = program(hub, "tok", "one");
  const two = program(hub, "tok", "two");
  await one.hello();
  await two.hello();
  const items = [{ kind: "point", at: [0, 0, 0] }];
  await one.request("draw.set", { id: "d", items });
  await two.request("draw.set", { id: "d", items });
  // The later session sets first; the earlier one's, set after, win.
  await two.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, colour: "#ff0000" }] });
  await one.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, colour: "#00ff00" }] });
  await two.request("views.set", { id: "v", at: [0, 0, 0], size: 1 });
  await one.request("views.set", { id: "v", at: [0, 0, 0], size: 1 });
  await two.request("draw.focus", { drawing: "d", item: 0 });
  await one.request("draw.focus", { drawing: "d", item: 0 });
  await two.request("draw.hover", { drawing: "d", item: 0 });
  await one.request("layers.set", layer("later"));
  await two.request("layers.set", layer("earlier"));
  const shown = ({ state }) => ({ appearance: state.appearances.at(-1), view: state.views.at(-1)?.owner,
                                  focus: state.focus?.owner ?? null, hover: state.hover?.owner ?? null,
                                  layers: [...state.layers.keys()] });
  const before = shown(older);
  assert.deepEqual(before, { appearance: { owner: "c1", id: "a", colour: "#00ff00" }, view: "c1", focus: "c1",
                             hover: "c2", layers: ["c1:later", "c2:earlier"] });
  const newer = fakeViewer();
  bridge.attach(newer.connection);
  assert.ok(await until(() => newer.state.layers.size === 2 && newer.state.hover !== null));
  await sleep(20);
  assert.deepEqual(shown(newer), before);

  // Another takes the focus, and leaves it: no one's shows, here or on a viewer newer still.
  await two.request("draw.focus", { drawing: "d", item: 0 });
  await two.request("draw.focus", {});
  assert.equal(newer.state.focus, null);
  const newest = fakeViewer();
  bridge.attach(newest.connection);
  assert.ok(await until(() => newest.state.layers.size === 2 && newest.state.hover !== null));
  await sleep(20);
  assert.deepEqual(shown(newest), { ...before, focus: null });
  one.connection.close();
  two.connection.close();
});

test("a program's section shows on a newer viewer too, the last set's alone, and goes with its session", async () => {
  const older = fakeViewer();
  const { bridge, hub } = hubWith(older);
  const one = program(hub, "tok", "one");
  const two = program(hub, "tok", "two");
  await one.hello();
  await two.hello();
  const plane = { point: [0, 0, 0], normal: [0, 0, 1] };
  await one.request("section", { planes: [plane] });
  await two.request("section", { planes: [plane, plane] });
  // The first clearing its own leaves the second's, which it had replaced.
  await one.request("section", { planes: [] });
  assert.deepEqual(older.state.section, { owner: "c2", planes: 2 });
  const newer = fakeViewer();
  bridge.attach(newer.connection);
  assert.ok(await until(() => newer.state.section !== null));
  assert.deepEqual(newer.state.section, { owner: "c2", planes: 2 });
  // Its session gone, the section goes, and a viewer after shows none.
  two.connection.close();
  assert.ok(await until(() => newer.state.section === null));
  const newest = fakeViewer();
  bridge.attach(newest.connection);
  await sleep(50);
  assert.equal(newest.state.section, null);
  one.connection.close();
});

test("an appearance the viewer refuses to replace leaves the last where it was, under the later ones", async () => {
  const viewer = fakeViewer({ handlers: {
    "api.describe": () => ({ files: [{ path: "/models/part.step" }] }),
    "appearance.set": ({ params }) => {
      if (params.items[0]?.colour === "#000000") throw Object.assign(new Error("Refused."), { code: Codes.InvalidParams });
      return {};
    },
  } });
  let drawn = null;
  const { hub } = hubWith(viewer, { renderNative: async (path, view) => {
    drawn = view;
    return { png: Buffer.from("png") };
  } });
  const one = program(hub, "tok", "one");
  await one.hello();
  const set = (id, colour) => one.request("appearance.set", { id, items: [{ target: { part: "#1" }, colour }] });
  await set("a", "#ff0000");
  await set("b", "#00ff00");
  assert.ok((await set("a", "#000000")).error);
  await one.request("picture", { view: "front" });
  // gcli draws them in this order, the later over the earlier, as the viewer shows them.
  assert.deepEqual(JSON.parse(drawn.appearances).map((a) => [a.id, a.items[0].colour]),
                   [["a", "#ff0000"], ["b", "#00ff00"]]);
  one.connection.close();
});

test("what a program sets as the viewer changes reaches the new one, and every one after", async () => {
  const slow = fakeViewer({ delay: { "drawing.set": 60, annotations: 60, "appearance.set": 60 } });
  const { bridge, hub } = hubWith(slow);
  const one = program(hub, "tok", "one");
  await one.hello();
  const point = { kind: "point", at: [0, 0, 0] };
  await one.request("draw.set", { id: "d", items: [point] });
  const drawn = one.request("draw.set", { id: "d", items: [point, point, point] });
  const shown = one.request("layers.set", layer("findings", [{ id: "x", title: "X" }]));
  const coloured = one.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, colour: "#00ff00" }] });
  await sleep(10);
  const newer = fakeViewer();
  bridge.attach(newer.connection);
  const answers = await Promise.all([drawn, shown, coloured]);
  assert.deepEqual(answers.map((a) => a.error), [undefined, undefined, undefined]);
  await sleep(20);
  assert.equal(newer.state.drawings.get("c1/d"), 3);
  assert.equal(newer.state.layers.get("c1:findings")?.items.length, 1);
  assert.equal(newer.state.appearances.at(-1)?.colour, "#00ff00");
  const newest = fakeViewer();
  bridge.attach(newest.connection);
  assert.ok(await until(() => newest.state.drawings.get("c1/d") === 3 && newest.state.layers.has("c1:findings") &&
                              newest.state.appearances.length === 1));

  // One the viewer refuses is not kept: the next viewer isn't shown it.
  const refusing = fakeViewer({ handlers: { "drawing.set": () => ({ error: "Not a drawing." }) } });
  bridge.attach(refusing.connection);
  await sleep(20);
  const refused = await one.request("draw.set", { id: "bad", items: [point] });
  assert.equal(refused.error.code, Codes.InvalidParams);
  const last = fakeViewer();
  bridge.attach(last.connection);
  await sleep(30);
  assert.deepEqual([...last.state.drawings.keys()], ["c1/d"]);
  one.connection.close();
});

test("the welcome is the viewer's: an older Mac app is offered what it does, and a session is told as the viewer changes", async () => {
  const page = fakeViewer();
  const { bridge, hub } = hubWith(page);
  const one = program(hub, "tok", "one");
  const first = (await one.hello()).result;
  assert.deepEqual(first.host, { version: "0.13.1", surface: "browser", connected: true });
  assert.ok(first.methods.includes("views.set") && first.events.includes("pointer") && first.hooks.scopes);
  assert.ok(first.events.includes("host"));

  // A Mac app of 0.12 joins: the session hears what it is offered now.
  const app = fakeViewer({ handlers: { "scene.query": () => { throw Object.assign(new Error("The viewer does not know scene.query."), { code: Codes.NoMethod }); } } });
  bridge.attach(app.connection, { kind: "mac", version: "0.12.0" });
  assert.ok(await until(() => one.heard.some((m) => m.method === "host")));
  const told = one.heard.find((m) => m.method === "host").params;
  assert.deepEqual(told.host, { version: "0.12.0", surface: "mac", connected: true });
  assert.equal(told.protocol, "2.1");
  for (const method of ["draw.focus", "draw.hover", "views.set", "views.clear", "camera.back"]) {
    assert.ok(!told.methods.includes(method), method);
  }
  assert.ok(told.methods.includes("draw.set") && told.methods.includes("files.read"));
  assert.ok(!told.events.includes("pointer") && !told.events.includes("key"));
  assert.equal(told.hooks.scopes, undefined);
  assert.equal(told.views, undefined);
  assert.ok(!told.drawing.items.includes("dimension") && told.drawing.mesh === undefined);
  // A session that says hello now is welcomed so.
  const two = program(hub, "tok", "two");
  const second = (await two.hello()).result;
  assert.deepEqual(second, told);

  // What it doesn't do is not offered, saying what does it; one it doesn't know is not either.
  const notOffered = (answer) => answer.error?.code === Codes.NotOffered && /GeometryView/.test(answer.error.message);
  assert.ok(notOffered(await two.request("views.set", { id: "v", at: [0, 0, 0], size: 1 })));
  assert.ok(notOffered(await two.request("camera.back", {})));
  assert.ok(notOffered(await two.request("subscribe", { events: ["pointer"] })));
  assert.ok(notOffered(await two.request("hooks.set", { points: ["hover"], scope: "own" })));
  assert.ok(notOffered(await two.request("camera.frame", { box: { min: [0, 0, 0], max: [1, 1, 1] }, turn: true })));
  assert.equal((await two.request("hooks.set", { points: ["hover"] })).error, undefined);
  assert.ok(notOffered(await two.request("scene.box", { nodes: [0] })), "the viewer's -32601");
  assert.ok(!app.state.asked.some((a) => a.method === "present"));

  // It goes: the page is the viewer again, and the sessions hear so.
  const heard = one.heard.filter((m) => m.method === "host").length;
  app.connection.close();
  assert.ok(await until(() => one.heard.filter((m) => m.method === "host").length > heard));
  assert.deepEqual(one.heard.findLast((m) => m.method === "host").params, first);
  // A viewer that changes and offers the same is heard of too (2.4): requests go elsewhere.
  const again = one.heard.length;
  const other = fakeViewer();
  bridge.attach(other.connection);
  assert.ok(await until(() => one.heard.slice(again).some((m) => m.method === "host")));
  assert.deepEqual(one.heard.findLast((m) => m.method === "host").params, first);
  one.connection.close();
  two.connection.close();
});

test("with no viewer, what programs show is kept, said not shown yet, and shown in order when one joins", async () => {
  const { bridge, hub } = hubWith(null);
  const one = program(hub, "tok", "one");
  const two = program(hub, "tok", "two");
  await one.hello();
  await two.hello();
  const items = [{ kind: "point", at: [0, 0, 0] }];
  const plane = { point: [0, 0, 0], normal: [0, 0, 1] };
  const answers = [
    await one.request("layers.set", layer("findings", [{ id: "a", title: "A" }])),
    await one.request("layers.patch", { id: "findings", items: { set: [{ id: "b", title: "B" }] } }),
    await one.request("layers.set", layer("gone")),
    await one.request("layers.clear", { id: "gone" }),
    await one.request("draw.set", { id: "d", items }),
    await one.request("draw.set", { id: "x", items }),
    await one.request("draw.clear", { id: "x" }),
    await two.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, colour: "#ff0000" }] }),
    await one.request("appearance.set", { id: "a", items: [{ target: { part: "#1" }, colour: "#00ff00" }] }),
    await one.request("appearance.set", { id: "c", items: [{ target: { part: "#2" }, colour: "#0000ff" }] }),
    await one.request("appearance.clear", { id: "c" }),
    await one.request("views.set", { id: "v", at: [0, 0, 0], size: 1 }),
    await two.request("views.set", { id: "w", at: [0, 0, 0], size: 1 }),
    await two.request("views.clear", { id: "w" }),
    await one.request("section", { planes: [plane] }),
    await one.request("draw.focus", { drawing: "d", item: 0 }),
    await one.request("draw.hover", { drawing: "d", item: 0 }),
  ];
  assert.deepEqual(answers.map((a) => a.error?.message ?? a.result), [
    { layer: "findings", title: "findings", shown: false }, { layer: "findings", title: "findings", shown: false },
    { layer: "gone", title: "gone", shown: false }, {},
    { drawing: "d", shown: false }, { drawing: "x", shown: false }, {},
    { appearance: "a", shown: false }, { appearance: "a", shown: false }, { appearance: "c", shown: false }, {},
    { shown: false }, { shown: false }, {},
    { shown: false }, { shown: false }, { shown: false },
  ]);
  // A section the viewer would refuse is refused as it is asked, all the same.
  assert.equal((await one.request("section", { planes: [{ point: [0, 0], normal: [0, 0, 1] }] })).error?.code,
               Codes.InvalidParams);
  // What needs the viewer's answer still does.
  for (const [method, params] of [["describe", {}], ["camera.get", {}], ["pick", { x: 1, y: 1 }], ["structure", {}]]) {
    assert.equal((await one.request(method, params)).error?.code, Codes.NoModel, method);
  }
  assert.deepEqual((await one.request("layers.list")).result.layers.map((l) => [l.id, l.shown]), [["findings", false]]);

  // A viewer joins: shown it all, in the order it was set, every session's together.
  const viewer = fakeViewer();
  bridge.attach(viewer.connection);
  assert.ok(await until(() => viewer.state.hover !== null));
  await sleep(20);
  assert.deepEqual([...viewer.state.layers.keys()], ["c1:findings"]);
  assert.deepEqual(viewer.state.layers.get("c1:findings").items.map((item) => item.id), ["a", "b"]);
  assert.deepEqual([...viewer.state.drawings.keys()], ["c1/d"]);
  assert.deepEqual(viewer.state.appearances.map((a) => [a.owner, a.colour]), [["c2", "#ff0000"], ["c1", "#00ff00"]]);
  assert.deepEqual(viewer.state.views, [{ owner: "c1", id: "v" }]);
  assert.deepEqual([viewer.state.section?.owner, viewer.state.focus?.owner, viewer.state.hover?.owner], ["c1", "c1", "c1"]);
  const shown = viewer.state.asked.map((a) => (a.method === "present" ? `present ${a.params.method}` : a.method))
    .filter((m) => /^(annotations|drawing\.set|appearance\.set|present|section)/.test(m));
  assert.deepEqual(shown, ["annotations", "drawing.set", "appearance.set", "appearance.set", "present views.set", "section",
                           "present draw.focus", "present draw.hover"]);
  assert.ok(!viewer.state.asked.some((a) => /clear$/.test(a.method)), "nothing to clear: what went was never shown");
  one.connection.close();
  two.connection.close();
});

test("a drawing the viewer refuses as it is shown, later, is let go", async () => {
  const { bridge, hub } = hubWith(null);
  const one = program(hub, "tok", "one");
  await one.hello();
  assert.deepEqual((await one.request("draw.set", { id: "bad", items: [{ kind: "point", at: [0, 0, 0] }] })).result,
                   { drawing: "bad", shown: false });
  const refusing = fakeViewer({ handlers: { "drawing.set": () => ({ error: "Not a drawing." }) } });
  bridge.attach(refusing.connection);
  assert.ok(await until(() => refusing.state.asked.some((a) => a.method === "drawing.set")));
  await sleep(20);
  const next = fakeViewer();
  bridge.attach(next.connection);
  await sleep(30);
  assert.ok(!next.state.asked.some((a) => a.method === "drawing.set"));
  one.connection.close();
});

test("a session hears host as viewers join, change and the last leaves, with connected", async () => {
  const { bridge, hub } = hubWith(null);
  const one = program(hub, "tok", "one");
  const old = program(hub, "tok", "old", { protocols: [1] });
  const first = (await one.hello()).result;
  await old.hello();
  assert.deepEqual(first.host, { version: "0.13.1", surface: "browser", connected: false });
  const hosts = () => one.heard.filter((m) => m.method === "host").map((m) => m.params);
  const page = fakeViewer();
  bridge.attach(page.connection);
  assert.ok(await until(() => hosts().length === 1));
  assert.deepEqual(hosts()[0].host, { version: "0.13.1", surface: "browser", connected: true });
  // Another joins, offering the same: requests go to it, and that is said.
  const other = fakeViewer();
  bridge.attach(other.connection);
  assert.ok(await until(() => hosts().length === 2));
  // It goes: the first is the newest again.
  other.connection.close();
  assert.ok(await until(() => hosts().length === 3));
  assert.equal(hosts()[2].host.connected, true);
  // The last goes: the report is the hub's own, with none connected.
  page.connection.close();
  assert.ok(await until(() => hosts().length === 4));
  assert.deepEqual(hosts()[3], first);
  // A session of version 1 hears none of it.
  assert.ok(!old.heard.some((m) => m.method === "host"));
  one.connection.close();
  old.connection.close();
});

test("a session that hears model is told what a viewer that joins has open, and nothing as the last leaves", async () => {
  const { bridge, hub } = hubWith(null);
  const one = program(hub, "tok", "one");
  const inside = program(hub, null, "inside", { inside: "com.example.inside" });
  const quiet = program(hub, "tok", "quiet");
  for (const session of [one, inside, quiet]) await session.hello();
  await one.request("subscribe", { events: ["model"] });
  await inside.request("subscribe", { events: ["model"] });
  const file = { document: 0, name: "part.step", kind: "step", bytes: 10, hash: "h", path: "/models/part.step" };
  const open = fakeViewer({ handlers: { "api.describe": () => ({ names: ["part.step"], files: [file] }) } });
  const models = (session) => session.heard.filter((m) => m.method === "model").map((m) => m.params);
  bridge.attach(open.connection);
  assert.ok(await until(() => models(one).length === 1 && models(inside).length === 1));
  assert.deepEqual(models(one)[0], { files: [file] });
  const { path, ...named } = file;
  assert.deepEqual(models(inside)[0], { files: [named] }, "an extension inside hears no paths");
  // A viewer with nothing open joins.
  const empty = fakeViewer({ handlers: { "api.describe": () => { throw Object.assign(new Error("No model is open."), { code: Codes.NoModel }); } } });
  bridge.attach(empty.connection);
  assert.ok(await until(() => models(one).length === 2));
  assert.deepEqual(models(one)[1], { files: [] });
  // It goes, and then the last.
  empty.connection.close();
  assert.ok(await until(() => models(one).length === 3));
  assert.deepEqual(models(one)[2], { files: [file] });
  open.connection.close();
  assert.ok(await until(() => models(one).length === 4));
  assert.deepEqual(models(one)[3], { files: [] });
  assert.equal(models(quiet).length, 0, "only to those that asked for model");
  for (const session of [one, inside, quiet]) session.connection.close();
});

test("describe and open say the style, projection and focus, the focus as this session's focus event would", async () => {
  let focus = { layer: "c1:findings", item: "a" };
  const style = { style: "clay", colour: "material", dark: false };
  const viewer = fakeViewer({ handlers: { "api.describe": () => ({ names: ["part.step"], files: [], style,
                                                                   projection: "perspective", focus }) } });
  const { hub } = hubWith(viewer, { open: async () => {} });
  const one = program(hub, "tok", "one");
  const two = program(hub, "tok", "two");
  await one.hello();
  await two.hello();
  const said = async (session, method = "describe") => {
    const { result } = await session.request(method, method === "open" ? { path: "/models/part.step" } : {});
    return { style: result.style, projection: result.projection, focus: result.focus };
  };
  assert.deepEqual(await said(one), { style, projection: "perspective", focus: { layer: "findings", item: "a" } });
  assert.deepEqual(await said(one, "open"), { style, projection: "perspective", focus: { layer: "findings", item: "a" } });
  // Another's layer keeps the viewer's id, as the focus event names it.
  assert.deepEqual((await said(two)).focus, { layer: "c1:findings", item: "a" });
  // A drawing's item is its owner's to hear of.
  focus = { owner: "c2", drawing: "d", item: 0 };
  assert.deepEqual((await said(two)).focus, { drawing: "d", item: 0 });
  assert.deepEqual((await said(one)).focus, {});
  focus = {};
  assert.deepEqual((await said(one)).focus, {});
  one.connection.close();
  two.connection.close();
});

// Programs that answer a hook point after `ms`, each with `answer`, in the person's order as made.
async function hooked(hub, programs, point = "click") {
  const sessions = [];
  for (const { name, ms, answer, scope = "all" } of programs) {
    const session = program(hub, "tok", name, { answerHook: async (message) => {
      session.asked.push({ at: performance.now(), params: message.params });
      await sleep(ms);
      return answer;
    } });
    session.asked = [];
    await session.hello();
    await session.request("hooks.set", { points: [point], scope });
    sessions.push(session);
  }
  return sessions;
}

const answered = async (viewer, ask, ms = 2000) => {
  assert.ok(await until(() => viewer.state.asked.some((a) => a.method === "hook.answer" && a.params.ask === ask), ms));
  return viewer.state.asked.find((a) => a.method === "hook.answer" && a.params.ask === ask).params;
};

test("a hook point's programs are asked at once, and the first in order to answer other than default, in time, is shown", async () => {
  const viewer = fakeViewer();
  const { hub } = hubWith(viewer);
  // The first passes, slowly; the second's answer, come before, is shown as the first passes.
  const select = { select: [{ part: "#2" }] };
  let [first, second] = await hooked(hub, [{ name: "first", ms: 150, answer: { default: true } },
                                           { name: "second", ms: 140, answer: select }]);
  let start = performance.now();
  viewer.emit("hook.ask", { ask: 1, point: "click", under: {} });
  let answer = await answered(viewer, 1);
  let took = viewer.state.answeredAt.get(1) - start;
  assert.deepEqual(answer, { ask: 1, owner: "c2", answer: select });
  assert.ok(took < 250, `answered in ${took} ms, not after each in turn (290)`);
  assert.ok(Math.abs(first.asked[0].at - second.asked[0].at) < 20, "asked together");
  first.connection.close();
  second.connection.close();

  // The first in order answers, after the second: its answer is shown, in time.
  [first, second] = await hooked(hub, [{ name: "third", ms: 60, answer: { select: [{ part: "#3" }] } },
                                       { name: "fourth", ms: 5, answer: select }]);
  viewer.emit("hook.ask", { ask: 2, point: "click", under: {} });
  answer = await answered(viewer, 2);
  assert.deepEqual(answer, { ask: 2, owner: "c3", answer: { select: [{ part: "#3" }] } });
  first.connection.close();
  second.connection.close();

  // Past the viewer's time, the first in order still to answer is passed over: the next's is shown
  // while it still counts.
  [first, second] = await hooked(hub, [{ name: "fifth", ms: 500, answer: { select: [{ part: "#5" }] } },
                                       { name: "sixth", ms: 5, answer: select }]);
  start = performance.now();
  viewer.emit("hook.ask", { ask: 3, point: "click", under: {} });
  answer = await answered(viewer, 3);
  took = viewer.state.answeredAt.get(3) - start;
  assert.deepEqual(answer, { ask: 3, owner: "c6", answer: select });
  assert.ok(took < 300, `answered in ${took} ms, as the viewer's 200 run out, not after the first's 500`);
  first.connection.close();
  second.connection.close();

  // With none in time, the first to answer still goes, for the viewer to show if it can.
  [first] = await hooked(hub, [{ name: "seventh", ms: 260, answer: { select: [{ part: "#7" }] } }]);
  viewer.emit("hook.ask", { ask: 4, point: "click", under: {} });
  assert.deepEqual(await answered(viewer, 4), { ask: 4, owner: "c7", answer: { select: [{ part: "#7" }] } });
  first.connection.close();
});

test("the card is asked of a session scoped to its own only about its own focused item", async () => {
  const viewer = fakeViewer();
  const { hub } = hubWith(viewer);
  const card = { title: "Mine", rows: [] };
  const [all, own] = await hooked(hub, [{ name: "all", ms: 1, answer: { default: true } },
                                        { name: "own", ms: 1, answer: card, scope: "own" }], "card");
  const selection = { count: 0, selected: [] };
  viewer.emit("hook.ask", { ask: 1, point: "card", selection, focus: { layer: "c9:other", item: "x" } });
  assert.deepEqual(await answered(viewer, 1), { ask: 1, owner: "", answer: { default: true } });
  assert.equal(all.asked.length, 1);
  assert.equal(own.asked.length, 0);
  viewer.emit("hook.ask", { ask: 2, point: "card", selection });
  await answered(viewer, 2);
  assert.equal(own.asked.length, 0);
  viewer.emit("hook.ask", { ask: 3, point: "card", selection, focus: { layer: "c2:findings", item: "x" } });
  assert.deepEqual(await answered(viewer, 3), { ask: 3, owner: "c2", answer: { ...card, program: "own" } });
  assert.deepEqual(own.asked[0].params.focus, { layer: "findings", item: "x" });
  all.connection.close();
  own.connection.close();
});

test("a viewer says the protocol it speaks: 2.4 and 1.3 from 0.15, 2.3 and 1.2 before", async () => {
  const { welcome } = await import(shared("api/sessions.js"));
  assert.deepEqual([welcome("0.15.0", "browser", 2).protocol, welcome("0.15.0", "browser", 1).protocol], ["2.4", "1.3"]);
  assert.deepEqual([welcome("0.15.0", "mac", 2, "0.14.0").protocol, welcome("0.15.0", "mac", 1, "0.14.0").protocol],
                   ["2.3", "1.2"]);
  assert.deepEqual([welcome("0.15.0", "mac", 2, "0.13.1").protocol, welcome("0.15.0", "mac", 1, "0.11.2").protocol],
                   ["2.2", "1.1"]);
});

test("the time a hook's answer has is the engine's, as the welcome says it", async () => {
  const { readFileSync } = await import("node:fs");
  const engine = readFileSync(new URL("../../Engine/core/core_hooks.cpp", import.meta.url), "utf8");
  const seconds = (name) => Number(new RegExp(`${name} = ([0-9.]+);`).exec(engine)[1]);
  const { welcome } = await import(shared("api/sessions.js"));
  assert.deepEqual(welcome("0.0.0", "browser", 2).hooks.budgetMs, {
    hover: Math.round(seconds("kHoverSeconds") * 1000), click: Math.round(seconds("kClickSeconds") * 1000),
    card: Math.round(seconds("kCardSeconds") * 1000) });
});

// A package's program as the runner lists it, and its manifest as the packages keep it.
function packaged(commands, state = "stopped") {
  const program = { id: "com.example.check", name: "check", version: "1.0.0", enabled: true, state, start: "asked" };
  const started = [];
  return {
    program, started,
    programs: { list: () => [program], start: async (id) => { started.push(id); }, stop: async () => {} },
    packages: { of: (id) => (id === program.id ? { id, manifest: { version: "1.0.0", contributes: { commands } } } : null) },
  };
}

test("a package's commands show before its program runs, with their keys only once it runs", async () => {
  const viewer = fakeViewer();
  const { program, programs, packages } = packaged([{ id: "run", title: "Run", key: "r", toolbar: "alert" },
                                                    { id: "about", title: "About" }]);
  const { hub } = hubWith(viewer, { programs, packages });
  const told = () => viewer.state.asked.filter((a) => a.method === "programs").at(-1)?.params.programs[0];
  hub.programsChanged();
  assert.ok(await until(() => told()));
  // Its button and its place in the menu, but no key: a key pressed by chance starts nothing.
  assert.deepEqual(told().commands, [{ id: "run", title: "Run", toolbar: "alert" }, { id: "about", title: "About" }]);
  // Running, before it has said its own: its key too.
  program.state = "running";
  hub.programsChanged();
  assert.ok(await until(() => told().commands[0].key === "r"));
  assert.deepEqual(told().commands[0], { id: "run", title: "Run", key: "r", toolbar: "alert" });
  program.state = "failed";
  hub.programsChanged();
  assert.ok(await until(() => told().commands[0].key === undefined));
});
