// Programs that drive the viewer: the GeometryView protocol, geometryview.api/1
// (Docs/api/protocol-1.md) and api/2 (Docs/api/protocol-2.md, ADR 0023), spoken over the
// launcher's /client WebSocket. A client says which it speaks in `hello`; version 2 is version 1's
// methods and events with drawing, and more as its milestones land.
//
// A client presents the token from run.json in `hello`, and is then trusted as the person is: it
// could read the model's file itself. Its requests go over the bridge to the viewer: a page in the
// browser, or the Mac app, whose network service joins at /viewer with the same token (ADR 0020,
// decision 11). The events it subscribes to come back from the viewer. Each session's layers are
// its own: their ids are prefixed for the viewer, so two clients' `review` layers are two layers,
// and a session changes only those it made.

import { timingSafeEqual } from "node:crypto";
import { realpath, stat } from "node:fs/promises";
import { basename, resolve } from "node:path";
import { ProgramOrder } from "./order.mjs";
import { viewOf } from "./view.mjs";

export const kProtocol = "1.0";
export const kProtocol2 = "2.0";
const kMessageBytes = 16 << 20;
const kRequestsPerSecond = 1000;
const kOutstanding = 64; // requests a session may have waiting at once
const kBufferedBytes = 4 << 20; // past this, events wait for the client to read
const kQueuedEvents = 1000; // past this many waiting, a client that doesn't read is closed
const kLayerIdLength = 64;
// The newest of these wins while a client is behind: each says where something is now.
const kCoalesced = new Set(["camera", "hover"]);

export const kEvents = ["model", "selection", "hover", "pick", "camera", "style", "focus"];
// Sent to the program whose command or control the person used, asked for or not.
const kOwnEvents = ["command"];
const kContexts = ["quiet", "glass", "hidden"]; // what a focus shows the rest as
const kMethods = ["open", "describe", "structure", "layers.set", "layers.patch", "layers.clear",
                  "layers.list", "focus", "focus.step", "focus.context", "camera.get", "camera.set",
                  "camera.frame", "section", "picture", "pick", "subscribe", "commands.set",
                  "commands.list", "commands.run", "panels.set", "panels.clear"];
// Version 2's own (ADR 0023): drawing on the model and the view, and showing its parts, each
// drawing and appearance its session's.
const kMethods2 = ["draw.set", "draw.clear", "appearance.set", "appearance.clear", "hooks.set"];
// Hook points (ADR 0023, decision 3): what a program may answer in place of the viewer's default,
// and how long its answer may take from outside. Late, the default shows; three late in a row, the
// hook is the session's no longer. An answer not come in kHookWaitMs is not waited for.
const kHookPoints = ["hover", "click", "card"];
const kHookBudgetMs = { hover: 50, click: 200, card: 200 };
const kLateInARow = 3;
const kHookWaitMs = 2000;
const kOwnEvents2 = ["hooks.off"];
// The icons a command's toolbar button may show, as the engine takes them (annotate/programs.h's
// kToolbarIcons), and how many buttons the toolbar has room for, every program's.
const kToolbarIcons = ["alert", "assembly", "atlas", "camera", "catalogue", "check", "cube", "eye", "eyeSlash",
                       "file", "fit", "folder", "ghost", "layer", "palette", "parts", "plates", "plus", "poster",
                       "redo", "scissors", "scope", "search", "seeThrough", "sheet", "ladders", "triangles", "undo"];
const kMostToolbar = 8;

// A drawing as the viewer keeps it, for pictures drawn elsewhere: a mesh given by its id alone has
// the positions and triangles it had in the drawing's `last` version, as the engine gives it them.
function withKeptMeshes(params, last) {
  const kept = (item) => item?.kind === "mesh" && typeof item.id === "string" &&
    item.positions === undefined && item.triangles === undefined;
  if (!params.items.some(kept)) return params;
  const meshes = new Map((last?.items ?? [])
    .filter((item) => item?.kind === "mesh" && typeof item.id === "string" && item.positions !== undefined)
    .map((item) => [item.id, item]));
  return {
    ...params,
    items: params.items.map((item) => {
      const was = kept(item) ? meshes.get(item.id) : undefined;
      return was ? { ...item, positions: was.positions, triangles: was.triangles } : item;
    }),
  };
}
// The groups version 2 offers so far (Docs/api/protocol-2.md): version 1's, appearance and drawing.
const kGroups = ["scene", "appearance", "drawing", "views", "events", "hooks", "ui", "pictures"];
const kDrawingIdLength = 64;
const kDrawingsPerSession = 64;
const kAppearancesPerSession = 64;
// A program's commands and panels, all together: sixteen programs' fit the core's limit
// (annotate/programs.h), which it shows the first of.
const kDeclaredBytes = 32 << 10;
const kMostDeclaring = 16;

export const Codes = Object.freeze({
  Parse: -32700, InvalidRequest: -32600, NoMethod: -32601, InvalidParams: -32602, Internal: -32603,
  NotAuthorised: -32001, OverLimit: -32002, NotYours: -32003, NoModel: -32004, NotOffered: -32005,
});

class ProtocolError extends Error {
  constructor(code, message, data) {
    super(message);
    this.code = code;
    this.data = data;
  }
}

/// The capability report `hello` answers with (welcome-1.schema.json; version 2's adds `groups`
/// and `drawing`).
export function welcome(version, surface = "browser", protocol = 1) {
  const two = protocol === 2;
  return {
    protocol: two ? kProtocol2 : kProtocol,
    ...(two ? { groups: kGroups } : {}),
    preview: true,
    host: { version, surface },
    schemas: ["geometryview.annotations/1"],
    annotations: {
      shapes: ["point", "polyline", "circle", "axis", "box", "mesh", "dimension"],
      targets: ["occurrence", "names", "part", "faces"],
      tones: ["critical", "caution", "accent", "note", "partner", "reference"],
      roles: ["feature", "limit", "measure", "result"],
      contexts: kContexts,
      // What this viewer reads past 0.9's schema, or does with a layer, each optional: `hover`
      // events name the item hovered.
      features: ["places", "show", "hover", "facts", "group", "detail"],
    },
    methods: two ? [...kMethods, ...kMethods2] : kMethods,
    events: [...kEvents, ...kOwnEvents, ...(two ? kOwnEvents2 : [])],
    ...(two ? {
      appearance: {
        most: kAppearancesPerSession,
        parts: ["colour", "tone", "opacity", "hidden", "lit"],
        faces: ["tone", "hidden", "lit"],
      },
      drawing: {
        most: kDrawingsPerSession,
        items: ["line", "point", "text", "mesh", "legend"],
        maps: ["viridis", "inferno", "coolwarm", "grey"],
        shapes: ["disc", "square", "diamond", "cross"],
        hidden: ["dashed", "hide", "faint", "over"],
        patterns: ["solid", "dashed", "phantom", "centre"],
        anchors: ["model", "view"],
        layouts: ["fixed", "service"],
      },
      hooks: { points: kHookPoints, budgetMs: kHookBudgetMs },
      toolbar: { most: kMostToolbar, icons: kToolbarIcons },
    } : {}),
    limits: { messageBytes: kMessageBytes, documentBytes: kMessageBytes, items: 100000,
              vertices: 1000000, labels: 10000, sectionPlanes: 6 },
  };
}

// A picture's view must be as render_view takes it.
function checkView(params) {
  const invalid = (message) => new ProtocolError(Codes.InvalidParams, message);
  const number = (value) => value === undefined || Number.isFinite(value);
  const list = (value, check) => value === undefined || (Array.isArray(value) && value.length <= 64 && value.every(check));
  const three = (v) => Array.isArray(v) && v.length === 3 && v.every(Number.isFinite);
  if (!number(params.azimuth) || !number(params.elevation)) throw invalid("azimuth and elevation are degrees.");
  for (const key of ["width", "height"]) {
    const value = params[key];
    if (value !== undefined && !(Number.isInteger(value) && value >= 16 && value <= 8192)) {
      throw invalid(`${key} is a whole number of pixels, 16 to 8192.`);
    }
  }
  if (!list(params.isolate, (name) => typeof name === "string")) throw invalid("isolate is a list of names.");
  if (!list(params.section, (cut) => ["x", "y", "z"].includes(cut?.axis) && Number.isFinite(cut?.at))) {
    throw invalid("section is a list of { axis, at, flip }.");
  }
  if (!list(params.planes, (plane) => three(plane?.point) && three(plane?.normal)) || (params.planes?.length ?? 0) > 6) {
    throw invalid("planes are up to six { point, normal }.");
  }
}

const sameToken = (given, token) => {
  if (typeof given !== "string" || given.length !== token.length) return false;
  return timingSafeEqual(Buffer.from(given), Buffer.from(token));
};

export class Clients {
  #bridge;
  #token;
  #version;
  #grant;
  #launch;
  #launchApp;
  #renderNative;
  #opened;
  #sessions = new Set();
  #declarations = 1; // counts sessions as they first declare commands or panels
  #keys = new Map(); // "<session> <command>" to the key the viewer granted
  #next = 1;
  #subscribed = ""; // the events the page was last asked to send, joined
  #order;
  #ranks = new Map(); // each hooked program's place in the person's order
  #hooked = ""; // the hook points the viewer was last told programs answer, joined
  #nextAsk = 1;

  /// `bridge` reaches the viewers; `token` is what clients and the Mac app must present;
  /// `grant(path)` lets a page fetch a file; `launch()` opens a page when none is connected;
  /// `launchApp(target)`, on a Mac with the app, opens a file or URL in it, which grants its
  /// sandbox the file; `renderNative(path, view)` pictures a file with gcli, where it is built;
  /// `opened(path, add)` hears of each file a client opened.
  constructor({ bridge, token, version, grant, launch = async () => {}, launchApp = null, renderNative = null,
                opened = () => {}, home = null }) {
    this.#bridge = bridge;
    this.#token = token;
    this.#version = version;
    this.#grant = grant;
    this.#launch = launch;
    this.#launchApp = launchApp;
    this.#renderNative = renderNative;
    this.#opened = opened;
    this.#order = new ProgramOrder(home);
    bridge.onevent = (event, params) => this.#event(event, params);
    // A page that connects starts with no programs listed and no events asked for: it is told only
    // of those there are.
    bridge.onattach = () => {
      this.#subscribed = "";
      this.#subscribe();
      this.#hooked = "";
      this.#hooksChanged({ declare: false }).catch(() => {}); // declared above, if anything is
      if (this.sessions.length > 0) this.#listSessions();
      if (this.#declaring().length > 0) this.#declare().catch(() => {});
    };
  }

  /// The sessions connected, as the status card lists them.
  get sessions() {
    return [...this.#sessions].filter((s) => s.client).map((s) => ({ id: s.id, ...s.client }));
  }

  /// Takes a client's connection, from acceptWebSocket.
  attach(connection) {
    const session = { id: this.#next++, connection, client: null, protocol: 1, events: new Set(), layers: new Map(),
                      drawings: new Map(), // id to its params, for pictures gcli draws
                      appearances: new Map(), // the same
                      commands: [], panels: new Map(), declared: 0,
                      hooks: new Set(), late: new Map(), asks: new Map(), // hook points, late answers, asks out
                      hooksOff: new Set(), // taken from it for answering late
                      window: [], outstanding: 0, waiting: [], pending: new Map() };
    this.#sessions.add(session);
    connection.onmessage = (text) => this.#message(session, text);
    connection.ondrain = () => this.#flush(session);
    connection.onclose = () => {
      this.#sessions.delete(session);
      this.#subscribe();
      if (session.client) this.#listSessions();
      // Its commands and panels go with it: nothing would answer them. So do its drawings and
      // appearances, a presentation nobody is left to clear.
      if (session.declared > 0) this.#declare().catch(() => {});
      // Its hook points pass to the next in order, or back to the viewer; what it was asked, too.
      for (const finish of [...session.asks.values()]) finish(null, false);
      if (session.hooks.size > 0) {
        session.hooks.clear();
        this.#hooksChanged().catch(() => {});
      }
      for (const [kept, method] of [[session.drawings, "drawing.clear"], [session.appearances, "appearance.clear"]]) {
        if (kept.size > 0 && this.#bridge.connected) {
          this.#bridge.request(method, { owner: this.#owner(session) }, { waitMs: 0, timeoutMs: 10_000 })
            .catch(() => {});
        }
      }
    };
  }

  /// Takes the Mac app's connection, from its network service at /viewer: it says hello with the
  /// token, as a client does, and is then a viewer requests go to, as a page is.
  attachViewer(connection) {
    connection.onmessage = (text) => {
      let message = null;
      try {
        message = JSON.parse(text);
      } catch {
        // refused below
      }
      const params = message?.params ?? {};
      const id = typeof message?.id === "string" || Number.isFinite(message?.id) ? message.id : null;
      if (message?.method !== "hello" || !sameToken(params.token, this.#token) || params.viewer?.surface !== "mac") {
        connection.send(JSON.stringify({ jsonrpc: "2.0", id, error: { code: Codes.NotAuthorised,
                                                                      message: "Say hello first, with the token." } }));
        connection.close(1008);
        return;
      }
      connection.send(JSON.stringify({ jsonrpc: "2.0", id, result: { protocol: kProtocol, version: this.#version } }));
      this.#bridge.attach(connection, { kind: "mac" });
    };
    connection.onclose = () => {};
  }

  close() {
    for (const session of this.#sessions) session.connection.close(1001);
  }

  #send(session, message) {
    session.connection.send(JSON.stringify({ jsonrpc: "2.0", ...message }));
  }

  #answer(session, id, result) {
    this.#send(session, { id, result: result ?? {} });
  }

  #fail(session, id, error) {
    const code = Number.isInteger(error?.code) ? error.code : Codes.Internal;
    const message = String(error?.message ?? error);
    this.#send(session, { id: id ?? null,
                          error: { code, message, ...(error?.data !== undefined ? { data: error.data } : {}) } });
  }

  async #message(session, text) {
    let message;
    try {
      message = JSON.parse(text);
    } catch {
      this.#fail(session, null, new ProtocolError(Codes.Parse, "The message is not JSON."));
      return;
    }
    const id = message?.id;
    // An answer to what the launcher asked it: a hook's.
    if (session.client && message && typeof message === "object" && message.method === undefined &&
        typeof id === "string" && session.asks.has(id)) {
      session.asks.get(id)(message.error !== undefined ? null : message.result);
      return;
    }
    const wellFormed = message && typeof message === "object" && !Array.isArray(message) &&
                       message.jsonrpc === "2.0" && typeof message.method === "string" &&
                       (id === undefined || typeof id === "string" || Number.isFinite(id)) &&
                       (message.params === undefined || (typeof message.params === "object" && message.params !== null));
    if (!wellFormed) {
      this.#fail(session, typeof id === "string" || Number.isFinite(id) ? id : null,
                 new ProtocolError(Codes.InvalidRequest, "A request is JSON-RPC 2.0: jsonrpc, id, method and params."));
      return;
    }
    if (!session.client) {
      if (message.method !== "hello" || id === undefined) {
        this.#fail(session, id, new ProtocolError(Codes.NotAuthorised, "Say hello first, with the token."));
        session.connection.close(1008);
        return;
      }
      this.#hello(session, id, message.params ?? {});
      return;
    }
    // Over a limit: too many at once, or too many a second.
    const now = Date.now();
    session.window = session.window.filter((t) => now - t < 1000);
    if (session.window.length >= kRequestsPerSecond || session.outstanding >= kOutstanding) {
      if (id !== undefined) {
        this.#fail(session, id, new ProtocolError(Codes.OverLimit, session.outstanding >= kOutstanding
          ? `Over a limit: ${kOutstanding} requests waiting at once.`
          : `Over a limit: ${kRequestsPerSecond} requests a second.`));
      }
      return;
    }
    session.window.push(now);
    session.outstanding += 1;
    try {
      const result = await this.#call(session, message.method, message.params ?? {});
      if (id !== undefined) this.#answer(session, id, result);
    } catch (error) {
      if (id !== undefined) this.#fail(session, id, error);
    } finally {
      session.outstanding -= 1;
    }
  }

  #hello(session, id, { token, protocols, client }) {
    if (!sameToken(token, this.#token)) {
      this.#fail(session, id, new ProtocolError(Codes.NotAuthorised, "The token is not this launcher's."));
      session.connection.close(1008);
      return;
    }
    if (!Array.isArray(protocols) || !(protocols.includes(1) || protocols.includes(2))) {
      this.#fail(session, id, new ProtocolError(Codes.NotOffered, "This viewer speaks protocols 2 and 1.",
                                                { protocols: [2, 1] }));
      return;
    }
    const text = (value, most) => (typeof value === "string" ? value.slice(0, most) : "");
    session.client = { name: text(client?.name, 64) || "client", version: text(client?.version, 32) };
    session.protocol = protocols.includes(2) ? 2 : 1;
    this.#answer(session, id, welcome(this.#version, this.#bridge.kind === "mac" ? "mac" : "browser", session.protocol));
    this.#listSessions();
  }

  // Opens a file in a page in the browser, opening one if none is connected.
  async #openInPage(source, info, add) {
    if (!this.#bridge.has("browser")) await this.#launch();
    await this.#bridge.prefer("browser", 30_000);
    await this.#bridge.request("open", { url: this.#grant(source), name: basename(source), lastModified: info.mtimeMs,
                                         add }, { waitMs: 0, timeoutMs: 600_000 });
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

  // A picture: what the person sees, or a view asked for (viewOf), with a layer and item of this
  // session's own. The Mac app pictures what the person sees; other views of a file open there are
  // drawn by gcli, as the MCP tools draw them on a Mac.
  async #picture(session, params) {
    const view = {};
    // A layer and item of this session's own, as the viewer knows them.
    if (params.layer !== undefined) {
      const document = session.layers.get(params.layer);
      if (!document) throw new ProtocolError(Codes.NotYours, `This session has no layer ${params.layer}.`);
      view.annotations = JSON.stringify({ ...document, id: this.#layerId(session, params.layer) });
      if (params.focus !== undefined) view.focus = String(params.focus);
      if (params.context !== undefined) view.context = String(params.context);
      if (params.place !== undefined) {
        if (!(Number.isInteger(params.place) && params.place >= 0) || params.focus === undefined) {
          throw new ProtocolError(Codes.InvalidParams, "A place is a whole number, from 1, of the item focused.");
        }
        view.place = params.place;
      }
    } else if (params.focus !== undefined) {
      throw new ProtocolError(Codes.InvalidParams, "focus names an item of a layer: name the layer too.");
    }
    const kViewKeys = ["view", "azimuth", "elevation", "perspective", "style", "colour", "isolate", "section",
                       "planes", "triangles", "width", "height"];
    const asked = kViewKeys.some((key) => params[key] !== undefined) || view.annotations !== undefined;
    if (!asked) return this.#page("picture", {});
    checkView(params);
    if (this.#bridge.kind !== "mac") {
      return this.#page("picture", { ...viewOf(params), section: params.section ?? [], ...view });
    }
    const { files = [] } = await this.#page("api.files", {});
    if (files.length !== 1 || !this.#renderNative) {
      throw new ProtocolError(Codes.NotOffered, files.length !== 1
        ? "The Mac app pictures other views of one file open at a time: leave the view out for what the person sees."
        : "Other views from the Mac app need gcli, the native engine: leave the view out for what the person sees.");
    }
    // The session's own drawings and appearances, as the person's view shows them.
    if (session.drawings.size > 0) view.drawings = JSON.stringify([...session.drawings.values()]);
    if (session.appearances.size > 0) view.appearances = JSON.stringify([...session.appearances.values()]);
    const { png, annotations } = await this.#renderNative(files[0].path, { ...viewOf(params), context: "quiet", ...view });
    const size = viewOf(params);
    return { png: png.toString("base64"), width: size.width, height: size.height, ...(annotations ? { annotations } : {}) };
  }

  // The viewer requests go to, if one is connected; else, for `open` only, one opened in the browser.
  async #page(method, params, { launch = false, timeoutMs } = {}) {
    if (!this.#bridge.connected && !launch) throw new ProtocolError(Codes.NoModel, "No model is open: no viewer is.");
    if (!this.#bridge.connected) await this.#launch();
    return this.#bridge.request(method, params, { waitMs: launch ? 30_000 : 0, ...(timeoutMs ? { timeoutMs } : {}) });
  }

  // A layer's id as the viewer knows it: this session's own.
  #layerId(session, id) {
    return `c${session.id}:${id}`;
  }

  // Who a session's drawings are, to the viewer.
  #owner(session) {
    return `c${session.id}`;
  }

  // The client's own id for one the viewer knows, if this session made it.
  #ownId(session, id) {
    const prefix = `c${session.id}:`;
    return typeof id === "string" && id.startsWith(prefix) ? id.slice(prefix.length) : null;
  }

  // A report, a focus or a pick, with this session's layer ids as it gave them. An item of a
  // drawing is its owner's to hear of: {drawing, item} to it, nothing to the rest.
  #ownIds(session, value) {
    if (value && typeof value === "object" && typeof value.owner === "string") {
      const { owner, ...rest } = value;
      return owner === this.#owner(session) ? rest : {};
    }
    if (!value || typeof value !== "object" || typeof value.layer !== "string") return value;
    const own = this.#ownId(session, value.layer);
    return own === null ? value : { ...value, layer: own };
  }

  async #showLayer(session, document) {
    const viewerId = this.#layerId(session, document.id);
    if (viewerId.length > kLayerIdLength) {
      throw new ProtocolError(Codes.InvalidParams,
                              `A client's layer id is ${kLayerIdLength - viewerId.length + document.id.length} characters at most.`);
    }
    const report = await this.#page("annotations", { text: JSON.stringify({ ...document, id: viewerId }) });
    session.layers.set(document.id, document);
    return this.#ownIds(session, report);
  }

  async #call(session, method, params) {
    switch (method) {
      case "hello":
        throw new ProtocolError(Codes.InvalidRequest, "Hello was said already.");

      case "open": {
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
        // Where it was asked for; else where the viewer is; else the app, on a Mac that has it.
        const kind = params.where === "app" ? "mac" : params.where === "browser" ? "browser"
          : this.#bridge.kind ?? (this.#launchApp ? "mac" : "browser");
        if (kind === "mac") await this.#openInApp(source, add);
        else await this.#openInPage(source, info, add);
        this.#opened(source, add);
        return this.#page("api.describe", {}); // with the files' hashes, as describe gives them
      }

      case "describe":
        return this.#page("api.describe", {});

      case "structure":
        return this.#page("api.structure", {
          filter: typeof params.filter === "string" ? params.filter : "",
          max: Number.isInteger(params.max) && params.max > 0 ? params.max : 10000,
          ...(Number.isInteger(params.document) ? { document: params.document } : {}),
        });

      case "layers.set": {
        if (typeof params.id !== "string" || !/^[A-Za-z0-9][A-Za-z0-9._:-]*$/.test(params.id)) {
          throw new ProtocolError(Codes.InvalidParams, "A layer needs an id: letters, digits and . _ : -");
        }
        return this.#showLayer(session, params);
      }

      case "layers.patch": {
        const document = session.layers.get(params.id);
        if (!document) throw new ProtocolError(Codes.NotYours, `This session has no layer ${params.id}.`);
        const set = Array.isArray(params.items?.set) ? params.items.set : [];
        const remove = new Set(Array.isArray(params.items?.remove) ? params.items.remove : []);
        const replacing = new Map(set.filter((item) => typeof item?.id === "string").map((item) => [item.id, item]));
        const items = (Array.isArray(document.items) ? document.items : [])
          .filter((item) => !remove.has(item?.id))
          .map((item) => replacing.get(item?.id) ?? item);
        const kept = new Set(items.map((item) => item?.id));
        for (const item of set) if (!kept.has(item?.id)) items.push(item);
        return this.#showLayer(session, { ...document, items });
      }

      case "layers.clear": {
        const ids = params.id === undefined ? [...session.layers.keys()] : [params.id];
        for (const id of ids) {
          if (!session.layers.has(id)) throw new ProtocolError(Codes.NotYours, `This session has no layer ${id}.`);
        }
        for (const id of ids) {
          await this.#page("annotations.clear", { id: this.#layerId(session, id) });
          session.layers.delete(id);
        }
        return {};
      }

      case "layers.list": {
        const listed = this.#bridge.connected ? await this.#page("annotations.list", {}) : { layers: [] };
        const shown = new Map((listed.layers ?? []).map((layer) => [layer.id, layer]));
        return {
          layers: [...session.layers.keys()].map((id) => {
            const layer = shown.get(this.#layerId(session, id));
            return layer ? { ...layer, id } : { id, shown: false, closed: true };
          }),
        };
      }

      case "focus": {
        if (params.item === undefined || params.item === null || params.item === "") {
          return this.#page("focus", {});
        }
        if (!session.layers.has(params.layer)) {
          throw new ProtocolError(Codes.NotYours, `This session has no layer ${params.layer}.`);
        }
        if (params.place !== undefined && !(Number.isInteger(params.place) && params.place >= 0)) {
          throw new ProtocolError(Codes.InvalidParams, "A place is a whole number: 1 for the first, 0 for the whole item.");
        }
        return this.#ownIds(session, await this.#page("focus", { layer: this.#layerId(session, params.layer),
                                                                 item: String(params.item),
                                                                 ...(params.place === undefined ? {} : { place: params.place }) }));
      }

      // The next item or place, or the one before: items through this session's own layers.
      case "focus.step": {
        const by = params.by ?? "item", direction = params.direction ?? 1;
        if (!["item", "place"].includes(by)) throw new ProtocolError(Codes.InvalidParams, "by is item or place.");
        if (direction !== 1 && direction !== -1) throw new ProtocolError(Codes.InvalidParams, "direction is 1 or -1.");
        const within = [...session.layers.keys()].map((id) => this.#layerId(session, id));
        if (by === "item" && within.length === 0) return {};
        return this.#ownIds(session, await this.#page("focus.step", { by, direction, within }));
      }

      case "focus.context": {
        if (!kContexts.includes(params.context)) {
          throw new ProtocolError(Codes.InvalidParams, `The context is ${kContexts.join(", ")}.`);
        }
        return this.#page("focus.context", { context: params.context });
      }

      case "camera.get":
      case "camera.set":
      case "camera.frame":
      case "section":
        return this.#page(method, params);

      case "picture": {
        const picture = await this.#picture(session, params);
        return picture.annotations ? { ...picture, annotations: this.#ownIds(session, picture.annotations) } : picture;
      }

      case "pick":
        return this.#ownIds(session, await this.#page("pick", { x: params.x, y: params.y }));

      case "commands.set": {
        if (!Array.isArray(params.commands)) throw new ProtocolError(Codes.InvalidParams, "commands is an array.");
        this.#fits(params.commands, session.panels);
        session.commands = params.commands;
        return this.#ownReport(session, await this.#declared(session));
      }

      case "panels.set": {
        if (typeof params.id !== "string" || !Array.isArray(params.rows)) {
          throw new ProtocolError(Codes.InvalidParams, "A panel is { id, title, rows }.");
        }
        const panels = new Map(session.panels).set(params.id, { id: params.id, title: params.title, rows: params.rows });
        this.#fits(session.commands, panels);
        session.panels = panels;
        return this.#ownReport(session, await this.#declared(session));
      }

      case "panels.clear": {
        const ids = params.id === undefined ? [...session.panels.keys()] : [params.id];
        for (const id of ids) {
          if (!session.panels.has(id)) throw new ProtocolError(Codes.NotYours, `This session has no panel ${id}.`);
          session.panels.delete(id);
        }
        await this.#declared(session);
        return {};
      }

      // Every program's commands, as the person sees them, for MCP's run_command.
      case "commands.list":
        return {
          commands: this.#declaring().flatMap((s) => s.commands.map((command) => ({
            client: { id: s.id, ...s.client }, id: command?.id, title: command?.title,
            key: this.#keys.get(`${s.id} ${command?.id}`) ?? null,
          }))),
        };

      // Uses a program's command as the person would.
      case "commands.run": {
        const owner = [...this.#sessions].find((s) => s.id === params.client && s.client);
        if (!owner || !owner.commands.some((command) => command?.id === params.command)) {
          throw new ProtocolError(Codes.InvalidParams, `No program has the command ${params.command}.`);
        }
        this.#deliver(owner, "command", { method: "command", params: { command: params.command } });
        return {};
      }

      case "subscribe": {
        const events = (Array.isArray(params.events) ? params.events : [])
          .filter((e) => !kOwnEvents.includes(e) && !kOwnEvents2.includes(e));
        const unknown = events.filter((event) => !kEvents.includes(event));
        if (unknown.length > 0) {
          throw new ProtocolError(Codes.NotOffered, `Not offered: ${unknown.join(", ")}.`, { events: kEvents });
        }
        session.events = new Set(events);
        await this.#subscribe();
        return { events: [...session.events] };
      }

      case "draw.set": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "draw.set is protocol 2's: say hello with protocols [2, 1].");
        if (typeof params.id !== "string" || params.id.length > kDrawingIdLength ||
            !/^[A-Za-z0-9][A-Za-z0-9._:-]*$/.test(params.id)) {
          throw new ProtocolError(Codes.InvalidParams, "A drawing needs an id: 1 to 64 letters, digits and . _ : -");
        }
        if (!Array.isArray(params.items)) throw new ProtocolError(Codes.InvalidParams, "A drawing's items are a list.");
        if (!session.drawings.has(params.id) && session.drawings.size >= kDrawingsPerSession) {
          throw new ProtocolError(Codes.OverLimit, `A session shows ${kDrawingsPerSession} drawings at most: clear one first.`);
        }
        const report = await this.#page("drawing.set", { owner: this.#owner(session), params });
        if (report?.error) throw new ProtocolError(Codes.InvalidParams, report.error);
        session.drawings.set(params.id, withKeptMeshes(params, session.drawings.get(params.id)));
        const { owner, ...rest } = report ?? {};
        return rest;
      }

      case "draw.clear": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "draw.clear is protocol 2's: say hello with protocols [2, 1].");
        if (params.id !== undefined && !session.drawings.has(params.id)) {
          throw new ProtocolError(Codes.NotYours, `This session has no drawing ${params.id}.`);
        }
        if (session.drawings.size > 0 && this.#bridge.connected) {
          await this.#page("drawing.clear", { owner: this.#owner(session), ...(params.id !== undefined ? { id: params.id } : {}) });
        }
        if (params.id === undefined) session.drawings.clear();
        else session.drawings.delete(params.id);
        return {};
      }

      case "appearance.set": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "appearance.set is protocol 2's: say hello with protocols [2, 1].");
        if (typeof params.id !== "string" || params.id.length > kDrawingIdLength ||
            !/^[A-Za-z0-9][A-Za-z0-9._:-]*$/.test(params.id)) {
          throw new ProtocolError(Codes.InvalidParams, "An appearance needs an id: 1 to 64 letters, digits and . _ : -");
        }
        if (!Array.isArray(params.items)) throw new ProtocolError(Codes.InvalidParams, "An appearance's items are a list.");
        if (!session.appearances.has(params.id) && session.appearances.size >= kAppearancesPerSession) {
          throw new ProtocolError(Codes.OverLimit, `A session shows ${kAppearancesPerSession} appearances at most: clear one first.`);
        }
        const report = await this.#page("appearance.set", { owner: this.#owner(session), params });
        if (report?.error) throw new ProtocolError(Codes.InvalidParams, report.error);
        // Set again, it goes last, as the viewer has it: it wins where another gives the same.
        session.appearances.delete(params.id);
        session.appearances.set(params.id, params);
        const { owner, ...rest } = report ?? {};
        return rest;
      }

      case "appearance.clear": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "appearance.clear is protocol 2's: say hello with protocols [2, 1].");
        if (params.id !== undefined && !session.appearances.has(params.id)) {
          throw new ProtocolError(Codes.NotYours, `This session has no appearance ${params.id}.`);
        }
        if (session.appearances.size > 0 && this.#bridge.connected) {
          await this.#page("appearance.clear", { owner: this.#owner(session), ...(params.id !== undefined ? { id: params.id } : {}) });
        }
        if (params.id === undefined) session.appearances.clear();
        else session.appearances.delete(params.id);
        return {};
      }

      // The hook points this session answers, in place of those it answered before.
      case "hooks.set": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "hooks.set is protocol 2's: say hello with protocols [2, 1].");
        if (!Array.isArray(params.points) || params.points.some((point) => typeof point !== "string")) {
          throw new ProtocolError(Codes.InvalidParams, `A hook's points are a list: ${kHookPoints.join(", ")}.`);
        }
        const unknown = params.points.filter((point) => !kHookPoints.includes(point));
        if (unknown.length > 0) {
          throw new ProtocolError(Codes.NotOffered, `Not offered: ${unknown.join(", ")}.`, { points: kHookPoints });
        }
        session.hooks = new Set(params.points);
        session.late.clear();
        for (const point of params.points) session.hooksOff.delete(point);
        if (session.declared === 0) session.declared = this.#declarations++;
        await this.#hooksChanged();
        // Each point: this session's to answer, or another's first in the person's order.
        return { points: Object.fromEntries([...session.hooks].map((point) =>
          [point, this.#hookOwners(point)[0] === session ? "owner" : "waiting"])) };
      }

      default:
        throw new ProtocolError(kMethods.includes(method) ? Codes.NotOffered : Codes.NoMethod,
                                `This viewer offers no ${method}.`);
    }
  }

  // Tells the page which events to send: those some session asked for. Nothing is made for none.
  async #subscribe() {
    const events = [...new Set([...this.#sessions].flatMap((s) => (s.client ? [...s.events] : [])))].sort();
    const key = events.join(" ");
    if (key === this.#subscribed || !this.#bridge.connected) return;
    this.#subscribed = key;
    try {
      await this.#bridge.request("subscribe", { events }, { waitMs: 0, timeoutMs: 10_000 });
    } catch {
      this.#subscribed = ""; // the page went: told again when one connects
    }
  }

  // ---- Hooks (ADR 0023, decision 3; Docs/api/protocol-2.md, "Hooks")

  // The sessions that answer `point`, in the person's order: the first owns it.
  #hookOwners(point) {
    return [...this.#sessions].filter((s) => s.client && s.hooks.has(point))
      .sort((a, b) => (this.#ranks.get(a.client.name) ?? Infinity) - (this.#ranks.get(b.client.name) ?? Infinity) ||
                      a.id - b.id);
  }

  // Which hook points programs answer changed: their places in the order are read, a program new
  // to it going last, and the viewer is told which points to ask. Nothing is asked for none.
  async #hooksChanged({ declare = true } = {}) {
    const hooked = [...this.#sessions].filter((s) => s.client && s.hooks.size > 0);
    this.#ranks = hooked.length > 0 ? this.#order.ranks(hooked.map((s) => s.client.name)) : new Map();
    const points = kHookPoints.filter((point) => hooked.some((s) => s.hooks.has(point)));
    // The Programs view says who answers what, and in which order.
    if (declare && this.#bridge.connected) this.#declare().catch(() => {});
    const key = points.join(" ");
    if (key === this.#hooked || !this.#bridge.connected) return;
    this.#hooked = key;
    try {
      await this.#bridge.request("hooks.set", { points }, { waitMs: 0, timeoutMs: 10_000 });
    } catch {
      this.#hooked = null; // told again at the next change
    }
  }

  // The viewer asks what to do at a hook point: each program that answers it, in order, until one
  // answers other than `default`; its answer goes back, or `default` if all passed.
  async #hookAsk({ ask, point, ...asked } = {}) {
    if (!kHookPoints.includes(point) || !Number.isInteger(ask)) return;
    let answer = { default: true };
    let owner = "";
    for (const session of this.#hookOwners(point)) {
      const reply = await this.#askHook(session, point, asked);
      if (!reply || reply.default === true) continue;
      answer = this.#hookAnswer(session, point, reply);
      owner = this.#owner(session);
      break;
    }
    if (!this.#bridge.connected) return;
    await this.#bridge.request("hook.answer", { ask, owner, answer }, { waitMs: 0, timeoutMs: 10_000 }).catch(() => {});
  }

  // What a hook point is asked with, as this session may hear it: what is under the pointer, or
  // what the card is about.
  #hookParams(session, point, { under = {}, shift = false, selection = { count: 0, selected: [] }, focus } = {}) {
    if (point === "card") return { selection, ...(focus ? { focus: this.#ownIds(session, focus) } : {}) };
    return { under: this.#ownIds(session, under), ...(point === "click" ? { shift: shift === true } : {}) };
  }

  // A program's answer, as the viewer takes it: what it shows, selects, or puts in the card.
  #hookAnswer(session, point, reply) {
    if (point === "hover") return Array.isArray(reply.show) ? { show: reply.show } : {};
    if (point === "click") return Array.isArray(reply.select) ? { select: reply.select } : {};
    if (!Array.isArray(reply.rows)) return {};
    return { rows: reply.rows, ...(typeof reply.title === "string" ? { title: reply.title } : {}),
             program: session.client.name };
  }

  // One program's answer, or null for none: an error, or nothing in kHookWaitMs.
  #askHook(session, point, asked) {
    const id = `hook-${this.#nextAsk++}`;
    const started = performance.now();
    return new Promise((resolve) => {
      const finish = (reply, counted = true) => {
        if (!session.asks.delete(id)) return;
        clearTimeout(timer);
        if (counted) this.#timed(session, point, performance.now() - started);
        resolve(reply && typeof reply === "object" && !Array.isArray(reply) ? reply : null);
      };
      const timer = setTimeout(() => finish(null), kHookWaitMs);
      session.asks.set(id, finish);
      this.#send(session, { id, method: `hook.${point}`, params: this.#hookParams(session, point, asked) });
    });
  }

  // An answer came in its time, or late: the third late in a row takes the hook point from it.
  #timed(session, point, ms) {
    if (ms <= kHookBudgetMs[point]) {
      session.late.set(point, 0);
      return;
    }
    const late = (session.late.get(point) ?? 0) + 1;
    session.late.set(point, late);
    if (late < kLateInARow || !session.hooks.has(point)) return;
    session.hooks.delete(point);
    session.late.delete(point);
    session.hooksOff.add(point);
    this.#deliver(session, "hooks.off", { method: "hooks.off", params: {
      point, why: `Three answers in a row came later than ${kHookBudgetMs[point]} ms.` } });
    this.#hooksChanged().catch(() => {});
  }

  // A program's commands and panels must fit their limit, or none of the change is kept.
  #fits(commands, panels) {
    if (Buffer.byteLength(JSON.stringify({ commands, panels: [...panels.values()] })) > kDeclaredBytes) {
      throw new ProtocolError(Codes.OverLimit, `A program's commands and panels are ${kDeclaredBytes} bytes at most.`);
    }
  }

  // The sessions that declared commands or panels, in the order they first did: the first to ask
  // for a key has it.
  #declaring() {
    return [...this.#sessions].filter((s) => s.client && s.declared > 0 &&
                                             (s.commands.length > 0 || s.panels.size > 0 || s.hooks.size > 0 ||
                                              s.hooksOff.size > 0))
      .sort((a, b) => a.declared - b.declared);
  }

  // The program asked before `session` at each of its hook points where one is: the person may ask
  // it first instead.
  #askedBefore(session) {
    const before = {};
    for (const point of kHookPoints) {
      if (!session.hooks.has(point)) continue;
      const owners = this.#hookOwners(point);
      const at = owners.indexOf(session);
      if (at > 0) before[point] = owners[at - 1].client.name;
    }
    return before;
  }

  // A session's declarations changed: within its limit, every program's go to the viewer, which
  // answers with what they came to. Without a viewer, they wait for one.
  async #declared(session) {
    if (session.declared === 0) session.declared = this.#declarations++;
    try {
      const report = await this.#declare();
      if (report?.error) throw new ProtocolError(Codes.InvalidParams, report.error);
      return report;
    } catch (error) {
      // Refused whole: its declarations are taken back, so the others' still show.
      if (!(error instanceof ProtocolError)) throw error;
      session.commands = [];
      session.panels.clear();
      await this.#declare().catch(() => {});
      throw error;
    }
  }

  async #declare() {
    if (!this.#bridge.connected) return null;
    const programs = this.#declaring().map((s) => ({
      client: s.id, name: s.client.name, version: s.client.version ?? "",
      commands: s.commands, panels: [...s.panels.values()],
      ...(s.hooks.size > 0 ? { hooks: kHookPoints.filter((p) => s.hooks.has(p)), after: this.#askedBefore(s) } : {}),
      ...(s.hooksOff.size > 0 ? { off: kHookPoints.filter((p) => s.hooksOff.has(p)) } : {}),
    }));
    const report = await this.#bridge.request("programs", { programs }, { waitMs: 0, timeoutMs: 10_000 });
    this.#keys.clear();
    for (const entry of report?.programs ?? []) {
      for (const command of entry.commands ?? []) if (command.key) this.#keys.set(`${entry.client} ${command.id}`, command.key);
    }
    return report;
  }

  // What a session's own declarations came to: its commands' keys, and its problems. Not shown
  // without a viewer, or past the sixteenth program to declare any.
  #ownReport(session, report) {
    const own = (report?.programs ?? []).find((entry) => entry.client === session.id);
    if (!own) {
      return { shown: false, commands: [], problems: report === null ? [] :
               [`The first ${kMostDeclaring} programs' commands and panels are shown.`] };
    }
    return { shown: true, commands: own.commands ?? [], problems: own.problems ?? [] };
  }

  // Tells the page who is connected, for the person to see and disconnect.
  #listSessions() {
    if (!this.#bridge.connected) return;
    this.#bridge.request("clients", { sessions: this.sessions }, { waitMs: 0, timeoutMs: 10_000 }).catch(() => {});
  }

  // An event from the page, to each session that asked for it; or the person disconnecting one.
  #event(event, params) {
    if (event === "client.disconnect") {
      for (const session of this.#sessions) if (session.id === params?.id) session.connection.close(1000);
      return;
    }
    // Every drawing and appearance went, as everything closed: pictures gcli draws leave them out
    // too.
    if (event === "drawings.cleared") {
      for (const session of this.#sessions) {
        session.drawings.clear();
        session.appearances.clear();
      }
      return;
    }
    // The viewer asks programs what a hook point does.
    if (event === "hook.ask") {
      this.#hookAsk(params ?? {}).catch(() => {});
      return;
    }
    // The person asked a program first for its hook points: it goes first in their order.
    if (event === "command" && params?.command === "#first") {
      const session = [...this.#sessions].find((s) => s.id === params?.client && s.client);
      if (session) {
        this.#order.move(session.client.name, 0);
        this.#hooksChanged().catch(() => {});
      }
      return;
    }
    // The person used a program's command or control: that program alone is told.
    if (event === "command") {
      const owner = [...this.#sessions].find((s) => s.id === params?.client && s.client);
      const { client, ...rest } = params ?? {};
      if (owner) this.#deliver(owner, event, { method: "command", params: rest });
      return;
    }
    for (const session of this.#sessions) {
      if (!session.client || !session.events.has(event)) continue;
      this.#deliver(session, event, { method: event, params: this.#ownIds(session, params) });
    }
  }

  // An event to a session: at once, or after what waits for it if it is behind.
  #deliver(session, event, message) {
    if (session.connection.buffered < kBufferedBytes && session.waiting.length === 0) {
      this.#send(session, message);
    } else if (kCoalesced.has(event)) {
      session.pending.set(event, message);
    } else if (session.waiting.length < kQueuedEvents) {
      session.waiting.push(message);
    } else {
      session.connection.close(1008); // it stopped reading
    }
  }

  // Sends what waited for a slow client, once it has read: in order, the newest of each place last.
  #flush(session) {
    while (session.connection.buffered < kBufferedBytes && session.waiting.length > 0) {
      this.#send(session, session.waiting.shift());
    }
    if (session.waiting.length === 0) {
      for (const message of session.pending.values()) this.#send(session, message);
      session.pending.clear();
    }
  }
}
