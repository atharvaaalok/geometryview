// The sessions of programs that drive the viewer: the GeometryView protocol, geometryview.api/1
// (Docs/api/protocol-1.md) and api/2 (Docs/api/protocol-2.md, ADR 0023). One hub a viewer has,
// shared by the launcher (Launcher/src/clients.mjs, programs over its /client WebSocket, and
// extensions inside a page it opened) and by a page with no launcher (extensions.js, extensions
// inside the hosted site's page and the iPhone's). Nothing here is Node's or the browser's own.
//
// A session says which protocol it speaks in `hello`; version 2 is version 1's methods and events
// with drawing, hooks and more as its milestones land. Its requests go over the bridge to the
// viewer, and the events it subscribes to come back from it. Each session's layers, drawings and
// appearances are its own: their ids are prefixed for the viewer, so two clients' `review` layers
// are two layers, and a session changes only those it made.
//
// A program outside presents a token in `hello` (the hub's `authorise` checks it), and is then
// trusted as the person is: it could read the model's file itself. An extension inside the viewer
// is attached by the page that runs it, and is not: it opens no file by path, and hears its own
// session's events alone.

import { fileKind } from "./kinds.js";
import { viewOf } from "./view.js";

export const kProtocol = "1.3";
export const kProtocol2 = "2.4";
const kMessageBytes = 16 << 20;
const kRequestsPerSecond = 1000;
const kOutstanding = 64; // requests a session may have waiting at once
const kBufferedBytes = 4 << 20; // past this, events wait for the client to read
const kQueuedEvents = 1000; // past this many waiting, a client that doesn't read is closed
const kLayerIdLength = 64;
// The newest of these wins while a client is behind: each says where something is now.
const kCoalesced = new Set(["camera", "hover", "pointer.move"]);

export const kEvents = ["model", "selection", "hover", "pick", "camera", "style", "focus"];
// Version 2's (0.13): the pointer pressed, moved (at most once a frame) and released in the view,
// with what is under it; and keys neither the viewer nor a program's command took.
const kEvents2 = ["pointer", "key"];
// Sent to the program whose command or control the person used, asked for or not.
const kOwnEvents = ["command"];
const kContexts = ["quiet", "glass", "hidden"]; // what a focus shows the rest as
const kMethods = ["open", "describe", "structure", "layers.set", "layers.patch", "layers.clear",
                  "layers.list", "focus", "focus.step", "focus.context", "camera.get", "camera.set",
                  "camera.frame", "section", "picture", "pick", "subscribe", "commands.set",
                  "commands.list", "commands.run", "panels.set", "panels.clear"];
// The geometry queries (ADR 0023, X10), answered by the engine from the bodies as drawn, each
// reading at most so many triangles (core_queries.cpp).
const kSceneQueries = ["scene.box", "scene.faces", "scene.mesh", "scene.distance", "scene.at"];
const kSceneTriangles = 4_000_000;
// files.read (0.12): an open file's bytes, at most this many a request.
const kReadBytes = 4 << 20;
// Version 2's own (ADR 0023): drawing on the model and the view, and showing its parts, each
// drawing and appearance its session's.
const kMethods2 = ["draw.set", "draw.clear", "draw.focus", "draw.hover", "appearance.set", "appearance.clear",
                   "hooks.set", "views.set", "views.clear", "camera.back", "html.show", "html.hide", "html.post",
                   ...kSceneQueries];
// Hook points (ADR 0023, decision 3): what a program may answer in place of the viewer's default,
// and how long its answer may take from outside. Late, the default shows; three late in a row, the
// hook is the session's no longer. An answer not come in kHookWaitMs is not waited for.
const kHookPoints = ["hover", "click", "card"];
const kHookTargets = 1000; // a session's hook scope's targets, at most
// The viewer's own wait for an answer, from when it asks (core_hooks.cpp, kHoverSeconds…; hub.test
// holds them the same); and what the ask and answer take between it and the hub, before it.
const kHookBudgetMs = { hover: 50, click: 200, card: 200 };
const kHookMarginMs = 5;
// An extension inside the viewer answers without a socket between: its answers have less time.
const kInsideBudgetMs = { hover: 4, click: 16, card: 16 };
const kLateInARow = 3;
const kHookWaitMs = 2000;
// `host` (2.3): what the session is offered changed, as the viewer requests go to did.
const kOwnEvents2 = ["hooks.off", "html.message", "html.closed", "host"];
// HTML panels (ADR 0023, decision 5): a session's pages beside the view or in a sheet, each of
// them and each message to or from one at most so large. Sizes are in points, clamped to these.
const kHtmlPerSession = 4;
const kHtmlBytes = 2 << 20;
const kHtmlMessageBytes = 1 << 20;
const kHtmlTitleLength = 120;
const kHtmlSizes = { side: { height: [80, 1000, 240] }, sheet: { width: [280, 1200, 560], height: [160, 1000, 420] } };
// The icons a command's toolbar button may show, as the engine takes them (annotate/programs.h's
// kToolbarIcons), and how many buttons the toolbar has room for, every program's.
const kToolbarIcons = ["alert", "assembly", "atlas", "camera", "catalogue", "check", "cube", "eye", "eyeSlash",
                       "file", "fit", "folder", "ghost", "layer", "palette", "parts", "plates", "plus", "poster",
                       "redo", "scissors", "scope", "search", "seeThrough", "sheet", "ladders", "triangles", "undo"];
const kMostToolbar = 8;
const kStorageBytes = 1 << 20; // an extension's storage, as JSON
const kStorageKeys = 1000;
const kStorageKeyLength = 128;

// A drawing as the viewer keeps it, for pictures drawn elsewhere: a mesh given by its id alone has
// the positions and triangles it had in the drawing's `last` version, as the engine gives it them.
// Whether a session shows views, or a focus, hover or section of its own (0.13, 2.3), to clear
// when it goes.
function presents(session) {
  return session.views.size > 0 || session.focus !== null || session.hover !== null || session.section !== null;
}

// Version 2's methods, said so to a session that spoke version 1.
function requireTwo(session, method) {
  if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, `${method} is protocol 2's: say hello with protocols [2, 1].`);
}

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
// A session's close views beside the main one (0.13): the kit's shows first, else the last set.
const kViewsPerSession = 8;
// How the other items' meshes show while one is focused (draw.focus); as they are, if none.
const kFocusMeshes = ["quiet", "glass", "hidden"];
// A program's commands and panels, all together: sixteen programs' fit the core's limit
// (annotate/programs.h), which it shows the first of.
const kDeclaredBytes = 32 << 10;
const kEncoder = new TextEncoder();
const kMostDeclaring = 16;
// A package's commands, shown before its program runs (0.12), go to the viewer as a program's
// would, under client numbers no session has: from here up, one a package, below the 10^9 the
// core reads a client number up to (annotate/programs.cpp).
const kWaitingClients = 900_000_000;

// The group each method is of, by its first word, for #call; and what a group's handler gives
// for a method it doesn't answer.
const kCallGroups = new Map([
  ...["hello", "open", "describe", "structure"].map((word) => [word, "model"]),
  ...["layers"].map((word) => [word, "layers"]),
  ...["focus"].map((word) => [word, "focus"]),
  ...["camera", "section", "picture", "pick", "scene", "views"].map((word) => [word, "view"]),
  ...["commands", "panels"].map((word) => [word, "commands"]),
  ...["subscribe", "hooks"].map((word) => [word, "events"]),
  ...["draw", "appearance"].map((word) => [word, "drawings"]),
  ...["html"].map((word) => [word, "html"]),
  ...["package", "files"].map((word) => [word, "files"]),
  ...["storage"].map((word) => [word, "storage"]),
]);
const kUnanswered = Symbol("unanswered");

// How long a command pressed before its program ran waits for the program to declare it.
const kPressWaitMs = 15_000;
// The panel the hub adds to a package's program in the Programs view: its state, and Start or
// Stop. Panel ids beginning `geometryview.` are the viewer's.
const kProgramPanel = "geometryview.program";
const kMostPanels = 4; // a program's, as the core shows (annotate/programs.h)
const kStateWords = { running: "Running", restarting: "Starting again", stopped: "Stopped", exited: "Ended",
                      failed: "Failed", waiting: "Starts once a model is open" };

export const Codes = Object.freeze({
  Parse: -32700, InvalidRequest: -32600, NoMethod: -32601, InvalidParams: -32602, Internal: -32603,
  NotAuthorised: -32001, OverLimit: -32002, NotYours: -32003, NoModel: -32004, NotOffered: -32005,
});

export class ProtocolError extends Error {
  constructor(code, message, data) {
    super(message);
    this.code = code;
    this.data = data;
  }
}

// What a viewer does from each version on, as protocol 2.4 (0.15), 2.3 (0.14), 2.2 (0.13) and 2.1
// (0.12) added it: a viewer before one, a Mac app not yet updated that joins a newer launcher, is
// offered none of it, and speaks the `protocol` before. Each hook's scope, a drawing's dimensions and
// mesh looks, and camera.frame's turn came with 0.13 too; an appearance's quiet with 0.14 (welcome,
// #lacks); describe's style, projection and focus with 0.15, which the viewer gives or doesn't.
const kSince = [
  { version: "0.15.0", protocol: "2.3", methods: [], events: [] },
  { version: "0.14.0", protocol: "2.2", methods: [], events: [] },
  { version: "0.13.0", protocol: "2.1", methods: ["draw.focus", "draw.hover", "views.set", "views.clear", "camera.back"],
    events: ["pointer", "key"] },
  { version: "0.12.0", protocol: "2.0", methods: ["files.read"], events: [] },
];

// Whether GeometryView `version` is before `than`, both x.y.z.
function before(version, than) {
  const a = String(version).split(".").map(Number), b = than.split(".").map(Number);
  for (let i = 0; i < 3; ++i) if ((a[i] || 0) !== b[i]) return (a[i] || 0) < b[i];
  return false;
}

// Bytes as base64, in Node and in a page alike.
function base64Of(bytes) {
  if (typeof Buffer !== "undefined") return Buffer.from(bytes.buffer ?? bytes, bytes.byteOffset ?? 0, bytes.length).toString("base64");
  let binary = "";
  for (let i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(binary);
}

/// The capability report `hello` answers with (welcome-1.schema.json; version 2's adds `groups`
/// and `drawing`): what a viewer of GeometryView `viewer`, on `surface`, does, through a hub of
/// `version`. A viewer older than its hub is offered only what it does (kSince).
export function welcome(version, surface = "browser", protocol = 1, viewer = version) {
  const two = protocol === 2;
  const older = kSince.filter((since) => before(viewer, since.version));
  const lacks = new Set(older.flatMap((since) => [...since.methods, ...since.events]));
  const latest = !before(viewer, "0.13.0"); // 0.13's, or later
  const quiet = !before(viewer, "0.14.0");
  return {
    protocol: two ? (older.at(-1)?.protocol ?? kProtocol2)
      : before(viewer, "0.12.0") ? "1.1" : before(viewer, "0.15.0") ? "1.2" : kProtocol,
    ...(two ? { groups: kGroups.filter((group) => latest || group !== "views") } : {}),
    preview: true,
    host: { version: viewer, surface },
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
    methods: (two ? [...kMethods, ...kMethods2] : kMethods).filter((method) => !lacks.has(method)),
    events: [...kEvents, ...kOwnEvents, ...(two ? [...kEvents2, ...kOwnEvents2] : [])].filter((event) => !lacks.has(event)),
    ...(two ? {
      scene: { queries: kSceneQueries, triangles: kSceneTriangles },
      appearance: {
        most: kAppearancesPerSession,
        parts: ["colour", "tone", "opacity", ...(quiet ? ["quiet"] : []), "hidden", "lit"],
        faces: ["tone", "hidden", "lit"],
      },
      drawing: {
        most: kDrawingsPerSession,
        items: ["line", "point", "text", "mesh", "legend", ...(latest ? ["dimension"] : [])],
        maps: ["viridis", "inferno", "coolwarm", "grey"],
        shapes: ["disc", "square", "diamond", "cross"],
        hidden: ["dashed", "hide", "faint", "over"],
        patterns: ["solid", "dashed", "phantom", "centre"],
        anchors: ["model", "view"],
        layouts: ["fixed", "service"],
        ...(latest ? { mesh: ["cap", "edges", "outline"], focusMeshes: kFocusMeshes } : {}),
      },
      ...(latest ? { views: { most: kViewsPerSession } } : {}),
      hooks: { points: kHookPoints, ...(latest ? { scopes: ["all", "own"] } : {}), budgetMs: kHookBudgetMs },
      toolbar: { most: kMostToolbar, icons: kToolbarIcons },
      html: { most: kHtmlPerSession, bytes: kHtmlBytes, messageBytes: kHtmlMessageBytes,
              where: Object.keys(kHtmlSizes) },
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

export class Sessions {
  #bridge;
  #version;
  #authorise;
  #open;
  #launch;
  #renderNative;
  #packages;
  #storage;
  #methods;
  #watch;
  #warn;
  #programs;
  #waitingClients = new Map(); // package id to the client number its commands go under, before it runs
  #nextWaiting = kWaitingClients;
  #pressed = new Map(); // package id to { command, timer }: pressed before its program declared it
  #openKinds = new Set(); // the kinds of file open, for commands' `when`
  #following = false; // whether the viewer's model events are followed for them
  #storing = new Map(); // id to its last storage.set, so each reads what the one before wrote
  #sessions = new Set();
  #declarations = 1; // counts sessions as they first declare commands or panels
  #keys = new Map(); // "<session> <command>" to the key the viewer granted
  #next = 1;
  #subscribed = ""; // the events the page was last asked to send, joined
  #order;
  #ranks = new Map(); // each hooked program's place in the person's order
  #hooked = ""; // the hook points the viewer was last told programs answer, joined
  #nextAsk = 1;
  // The layers sessions known by an id left as they closed, as the viewer knows them, to that id:
  // the next session with the id clears them as it says hello.
  #leftLayers = new Map();
  // When each thing a session shows was set, counted across the hub, so a viewer that becomes the
  // newest is shown it all in the order the last one was; and the sessions whose focus and hover
  // show now, of the one of each a viewer has.
  #stamp = 1;
  #holders = { focus: null, hover: null, section: null };
  #modelAsks = 0; // counts the times what is open was asked as the viewer changed

  /// `bridge` reaches the viewer: `request(method, params, {waitMs, timeoutMs})`, `connected`,
  /// `kind` ("browser", "mac" or "iphone"), and `onevent` and `onattach`, which the hub sets; where there may
  /// be more than one viewer, `requestTo(viewer, method, params, {timeoutMs})` and `pages` too,
  /// `onevent` is told which viewer sent it, `onattach` which one requests went to before, and
  /// `ondetach`, which the hub sets too, that the last went.
  /// `order` keeps the person's order of programs: `ranks(names)` and `move(name, index)`.
  /// `authorise(token)` says whether a program outside may say hello with this token; none may
  /// without it. `open(params, page)` opens a file by path for a program outside; without it,
  /// `open` is not offered. `launch()` opens a viewer when none is connected;
  /// `renderNative(path, view)` pictures a file with gcli, where it is built.
  /// `authorise` may answer with `{ program: { id, name, version } }` for a program the owner
  /// started (a package's), which the session then is.
  /// `packages`, where there are some (ADR 0023, decision 7): `of(id)`, an installed package's
  /// `{ id, manifest }` or null, and `read(id, path)`, one of its files' bytes. `storage` keeps
  /// each extension's, by its id: `read(id)` and `write(id, values)`, both async. `methods` are
  /// the owner's own, by name, `(params) => result`, offered to the person's programs alone.
  /// `watch`, the owner's own interest in the viewer's events: `events()`, their names, and
  /// `heard(event, params)`. `warn(text)` hears of what failed with nothing waiting on it: a
  /// request to a viewer that went (`error.gone`) is not said.
  /// `programs`, where the owner runs packages' programs (a launcher): `list()`, each installed
  /// package's program as `{ id, name, version, enabled, state, why, log }`, `start(id)`,
  /// which resolves once it has started or rejects saying why, and `note(id, text)`, a line for
  /// its log and its why. Each enabled one's manifest commands
  /// show in the viewer before it runs; pressing one starts it, and the command reaches it once it
  /// has declared it (0.12).
  constructor({ bridge, version, order, authorise = () => false, open = null, launch = async () => {},
                renderNative = null, packages = null, storage = null, methods = {}, watch = null,
                warn = () => {}, programs = null }) {
    this.#bridge = bridge;
    this.#version = version;
    this.#authorise = authorise;
    this.#open = open;
    this.#launch = launch;
    this.#renderNative = renderNative;
    this.#packages = packages;
    this.#storage = storage;
    this.#methods = methods;
    this.#watch = watch;
    this.#warn = warn;
    this.#programs = programs;
    this.#order = order;
    bridge.onevent = (event, params, viewer) => this.#event(event, params, viewer);
    // A page that connects starts with no programs listed and no events asked for: it is told only
    // of those there are, and shown what programs show. The one requests went to before is cleared.
    bridge.onattach = (previous = null) => {
      if (previous) this.#leave(previous);
      this.#subscribed = "";
      this.#subscribe();
      this.#hooked = "";
      this.#quietly(this.#hooksChanged({ declare: false }), "hooks.set"); // declared below, if anything is
      if (this.sessions.length > 0) this.#listSessions();
      this.#following = false;
      // What programs declare, and packages' commands before their programs run, if there are any:
      // a viewer that starts has none to clear.
      const anything = () => this.#declaring().length > 0 || this.#waiting().length > 0;
      if (this.#programs) this.#quietly(this.#followFiles().then(() => (anything() ? this.#declare() : null)), "programs");
      else if (anything()) this.#quietly(this.#declare(), "programs");
      // Programs' layers, drawings, appearances, views and HTML panels, as they were: a page
      // reloaded shows them again, and so does one that is the newest now. In the order they were
      // set, every session's together, so the same wins where two give the same; and what is still
      // on its way to the viewer before, which is kept as it is asked for, or was kept while none
      // was connected. A drawing or appearance set while none was, which this viewer refuses, is
      // let go (#checked).
      const show = (method, params, checked = null) =>
        this.#quietly(this.#bridge.request(method, params, { waitMs: 0, timeoutMs: 10_000 }).then((answer) => {
          checked?.(!answer?.error);
        }), method);
      const shows = [];
      for (const session of this.#sessions) {
        const owner = this.#owner(session);
        const add = (key, method, params, checked) => shows.push({ at: session.stamps.get(key) ?? 0, method, params, checked });
        for (const document of session.layers.values()) {
          add(`layer ${document.id}`, "annotations",
              { text: JSON.stringify({ ...document, id: this.#layerId(session, document.id) }) });
        }
        for (const params of session.drawings.values()) {
          add(`drawing ${params.id}`, "drawing.set", { owner, params }, (ok) => this.#checked(session, "drawing", params, ok));
        }
        for (const params of session.appearances.values()) {
          add(`appearance ${params.id}`, "appearance.set", { owner, params }, (ok) => this.#checked(session, "appearance", params, ok));
        }
        for (const params of session.views.values()) {
          add(`view ${params.id}`, "present", { owner, method: "views.set", params });
        }
        for (const shown of session.html.values()) add(`html ${shown.id}`, "html.show", shown);
      }
      for (const { method, params, checked } of shows.sort((a, b) => a.at - b.at)) show(method, params, checked);
      // The one section, focus and hover a viewer has: their holders', once their drawings are there.
      const sectioned = this.#holders.section;
      if (sectioned?.section) show("section", { ...sectioned.section, owner: this.#owner(sectioned) });
      for (const [key, method] of [["focus", "draw.focus"], ["hover", "draw.hover"]]) {
        const holder = this.#holders[key];
        if (holder?.[key]) show("present", { owner: this.#owner(holder), method, params: holder[key] });
      }
      // What each session is offered is this viewer's, and what is open is its.
      this.#hostChanged();
      this.#modelChanged();
    };
    // None is left: what sessions show is kept for the next, and they hear so.
    bridge.ondetach = () => {
      this.#hostChanged();
      this.#modelChanged();
    };
  }

  // The viewer requests go to changed, came or went (2.4): each session of version 2 hears what it
  // is offered now, whether subscribed or not, as hello would answer.
  #hostChanged() {
    for (const session of this.#sessions) {
      if (session.client && session.protocol === 2) this.#deliver(session, "host", { method: "host", params: this.#offer(session) });
    }
  }

  // The viewer requests go to changed, came or went (2.4): each session that hears `model` is told
  // what it has open, as describe gives the files; none with none connected. Only the latest is
  // said, if the viewer changes again before it answers.
  async #modelChanged() {
    const hearing = () => [...this.#sessions].filter((s) => s.client && s.events.has("model"));
    const asked = ++this.#modelAsks;
    if (hearing().length === 0) return;
    let files = [];
    if (this.#bridge.connected) {
      const answer = await this.#bridge.request("api.describe", {}, { waitMs: 0, timeoutMs: 10_000 })
        .catch((error) => (error?.code === Codes.NoModel ? { files: [] } : null));
      if (!answer) return; // it went, or couldn't say: the next change says
      files = Array.isArray(answer.files) ? answer.files : [];
    }
    if (asked !== this.#modelAsks) return;
    for (const session of hearing()) this.#deliver(session, "model", { method: "model", params: this.#forSession(session, { files }) });
  }

  // A viewer took a drawing or appearance as it was shown it, or refused it (`ok` false). One set
  // while no viewer was connected, which the viewer is the first to check, is let go if refused,
  // unless it was set again since, as one refused as it is set is never kept; a drawing's focus and
  // hover go with it. Any other stays, for viewers that take it.
  #checked(session, kind, params, ok) {
    const key = `${kind} ${params.id}`;
    const kept = kind === "drawing" ? session.drawings : session.appearances;
    if (kept.get(params.id) !== params || !session.unchecked.has(key)) return;
    session.unchecked.delete(key);
    if (ok) return;
    kept.delete(params.id);
    session.stamps.delete(key);
    if (kind !== "drawing") return;
    for (const key of ["focus", "hover"]) {
      if (session[key]?.drawing !== params.id) continue;
      session[key] = null;
      if (this.#holders[key] === session) this.#holders[key] = null;
    }
  }

  // A viewer requests no longer go to: what programs showed there is cleared, and it is told to
  // send and ask nothing more. What can't be told, it being on its way out, is let go.
  #leave(viewer) {
    const tell = (method, params) =>
      this.#quietly(this.#bridge.requestTo(viewer, method, params, { timeoutMs: 10_000 }), method);
    tell("subscribe", { events: [] });
    tell("hooks.set", { points: [] });
    tell("programs", { programs: [] });
    tell("clients", { sessions: [] });
    for (const session of this.#sessions) {
      for (const id of session.layers.keys()) tell("annotations.clear", { id: this.#layerId(session, id) });
      if (session.drawings.size > 0) tell("drawing.clear", { owner: this.#owner(session) });
      if (session.appearances.size > 0) tell("appearance.clear", { owner: this.#owner(session) });
      if (presents(session)) tell("present", { owner: this.#owner(session), method: "clear" });
      if (session.html.size > 0) tell("html.hide", { owner: this.#owner(session) });
    }
  }

  // What nothing waits on: a failure is said to the owner's warn, unless the viewer it went to
  // went, as one closing does.
  #quietly(promise, what) {
    return promise.catch((error) => {
      if (!error?.gone) this.#warn(`${what}: ${error?.message ?? error}`);
    });
  }

  /// The sessions connected, as the status card lists them.
  get sessions() {
    return [...this.#sessions].filter((s) => s.client).map((s) => ({ id: s.id, ...s.client }));
  }

  /// The viewer this hub reaches, for its owner's own requests.
  get bridge() {
    return this.#bridge;
  }

  /// Takes a session's connection: `send(text)`, `close(code)`, `buffered`, and `onmessage`,
  /// `ondrain` and `onclose`, which the hub sets. `inside`: an extension the viewer runs, attached
  /// by the page that runs it; it says hello with what it is, and no token.
  attach(connection, { inside = false } = {}) {
    const session = { id: this.#next++, connection, client: null, protocol: 1, events: new Set(), layers: new Map(),
                      inside: inside ? {} : null, // what an extension inside is: its id and permissions
                      drawings: new Map(), // id to its params, for pictures gcli draws
                      appearances: new Map(), // the same
                      views: new Map(), // id to its view, in the order set
                      focus: null, hover: null, // its drawn item focused and hovered, as sent
                      section: null, // its section's params, as sent (2.3)
                      stamps: new Map(), // "<kind> <id>" to when what it shows was set (#stamp)
                      unchecked: new Set(), // "<kind> <id>" of those set with no viewer, none has taken yet
                      commands: [], panels: new Map(), declared: 0,
                      hooks: new Set(), late: new Map(), asks: new Map(), // hook points, late answers, asks out
                      hooksOff: new Set(), // taken from it for answering late
                      scope: { own: false, faces: true, targets: [] }, // what hover and clicks ask it of
                      html: new Map(), // its HTML panels: id to what the viewer was asked to show
                      window: [], outstanding: 0, waiting: [], pending: new Map() };
    this.#sessions.add(session);
    connection.onmessage = (text) => this.#message(session, text);
    connection.ondrain = () => this.#flush(session);
    connection.onclose = () => {
      this.#sessions.delete(session);
      // Closed for breaking a limit (a message too large): the person hears which program and
      // why, rather than waiting on it, and so does its log.
      if (connection.closedFor) {
        const text = `${session.client?.name ?? "A program"} was disconnected: ${connection.closedFor}.`;
        this.#notice(text, 30);
        if (session.program) this.#programs?.note?.(session.program.id, text);
        this.#warn(text);
      }
      // Its layers stay, until the program or extension it was runs again (#hello).
      const known = session.client ? this.#identity(session) : null;
      if (known) for (const id of session.layers.keys()) this.#leftLayers.set(this.#layerId(session, id), known);
      this.#subscribe();
      if (session.client) this.#listSessions();
      // Its commands and panels go with it: nothing would answer them. So do its drawings and
      // appearances, a presentation nobody is left to clear.
      if (session.declared > 0) this.#quietly(this.#declare(), "programs");
      // Its hook points pass to the next in order, or back to the viewer; what it was asked, too.
      for (const finish of [...session.asks.values()]) finish(null, false);
      for (const key of ["focus", "hover", "section"]) if (this.#holders[key] === session) this.#holders[key] = null;
      if (session.hooks.size > 0) {
        session.hooks.clear();
        this.#quietly(this.#hooksChanged(), "hooks.set");
      }
      for (const [kept, method] of [[session.drawings, "drawing.clear"], [session.appearances, "appearance.clear"],
                                    [session.html, "html.hide"]]) {
        if (kept.size > 0 && this.#bridge.connected) {
          this.#quietly(this.#bridge.request(method, { owner: this.#owner(session) }, { waitMs: 0, timeoutMs: 10_000 }),
                        method);
        }
      }
      if (presents(session) && this.#bridge.connected) {
        this.#quietly(this.#bridge.request("present", { owner: this.#owner(session), method: "clear" },
                                           { waitMs: 0, timeoutMs: 10_000 }), "present");
      }
    };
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
      session.asks.get(id)(message.error !== undefined ? null : message.result, true, message.tookMs);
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

  #hello(session, id, { token, protocols, client, inside }) {
    const allowed = session.inside ? true : this.#authorise(token);
    if (!allowed) {
      this.#fail(session, id, new ProtocolError(Codes.NotAuthorised, "The token is not this launcher's."));
      session.connection.close(1008);
      return;
    }
    // A program its owner started, with a token of its own: its package's.
    if (typeof allowed === "object" && allowed.program) session.program = allowed.program;
    // With the token, a session may still be an extension's, as the Mac app's are while it has
    // joined the launcher: it says so, and is trusted as one. Its answers come as a program's do,
    // through a socket and the app, and have a program's time.
    if (!session.inside && inside !== undefined && inside !== null && typeof inside === "object") {
      session.inside = true;
      session.relayed = true;
    }
    if (!Array.isArray(protocols) || !(protocols.includes(1) || protocols.includes(2))) {
      this.#fail(session, id, new ProtocolError(Codes.NotOffered, "This viewer speaks protocols 2 and 1.",
                                                { protocols: [2, 1] }));
      return;
    }
    const text = (value, most) => (typeof value === "string" ? value.slice(0, most) : "");
    session.client = { name: session.program?.name ?? (text(client?.name, 64) || "client"),
                       version: session.program?.version ?? text(client?.version, 32) };
    session.protocol = protocols.includes(2) ? 2 : 1;
    // An extension inside: its manifest's id, and what the person granted it.
    if (session.inside) {
      const origins = Array.isArray(inside?.permissions?.network) ? inside.permissions.network : [];
      session.inside = { id: text(inside?.id, 128), permissions: { network: origins.filter((o) => typeof o === "string")
                                                                                   .slice(0, 64) } };
    }
    // Its package, if it has one: its files, panels and hook points are its manifest's.
    const known = this.#identity(session);
    session.package = known && this.#packages ? this.#packages.of(known) : null;
    if (known) this.#clearLeft(known);
    this.#answer(session, id, this.#offer(session));
    this.#listSessions();
  }

  // What a session is offered, and no more, by the viewer requests go to now: an extension inside
  // opens no file by path and runs no others' commands; a hub that opens none offers no open.
  #offer(session) {
    const known = this.#identity(session);
    const surface = ["mac", "iphone"].includes(this.#bridge.kind) ? this.#bridge.kind : "browser";
    const report = welcome(this.#version, surface, session.protocol, this.#viewerVersion());
    const refused = new Set([...(session.inside ? ["open", "commands.list", "commands.run"] : []),
                             ...(this.#open ? [] : ["open"])]);
    report.methods = report.methods.filter((method) => !refused.has(method));
    if (session.protocol === 2) {
      const storage = Boolean(known && this.#storage);
      const lacks = this.#lacks();
      report.methods = [...report.methods,
                        ...(storage ? ["storage.get", "storage.set"] : []),
                        ...(session.package ? ["package.read"] : []),
                        ...(this.#readsFiles(session) && !lacks.has("files.read") ? ["files.read"] : []),
                        ...(!session.inside && !session.program ? Object.keys(this.#methods) : [])];
      if (storage) report.groups = [...report.groups, "storage"];
      if (session.package) report.package = { id: session.package.id, version: session.package.manifest.version };
      // Whether a viewer is connected (2.4): with none, the report is the hub's own.
      report.host = { ...report.host, connected: Boolean(this.#bridge.connected) };
    }
    return session.inside && session.protocol === 2
      ? { ...report, inside: session.inside, hooks: { ...report.hooks, budgetMs: this.#budget(session) } } : report;
  }

  // The GeometryView the viewer requests go to is: where it didn't say, as a page the launcher
  // serves doesn't, this hub's own.
  #viewerVersion() {
    return this.#bridge.version ?? this.#version;
  }

  // What the viewer requests go to doesn't do, as kSince says it: methods and events, each to the
  // version that does it.
  #lacks() {
    const viewer = this.#viewerVersion();
    return new Map(kSince.filter((since) => before(viewer, since.version))
      .flatMap((since) => [...since.methods, ...since.events].map((name) => [name, since.version])));
  }

  // What isn't offered while the viewer is older than `version`, said so.
  #notOffered(what, version = null) {
    const viewer = { mac: "The Mac app", iphone: "The iPhone's viewer" }[this.#bridge.kind] ?? "The viewer";
    return new ProtocolError(Codes.NotOffered, `${viewer} here, GeometryView ${this.#viewerVersion()}, doesn't offer ` +
                             `${what}: ${version ? `GeometryView ${version} or later does` : "a later GeometryView may"}.`);
  }

  // What the last runs of the program or extension known by `id` left: its layers, on every viewer.
  #clearLeft(id) {
    for (const [layer, known] of this.#leftLayers) {
      if (known !== id) continue;
      this.#leftLayers.delete(layer);
      this.#tellEvery("annotations.clear", { id: layer });
    }
  }

  // Tells every viewer connected, where there may be several, else the one there is.
  #tellEvery(method, params) {
    if (!this.#bridge.connected) return;
    for (const viewer of this.#bridge.pages ?? [null]) {
      this.#quietly(viewer ? this.#bridge.requestTo(viewer, method, params, { timeoutMs: 10_000 })
                           : this.#bridge.request(method, params, { waitMs: 0, timeoutMs: 10_000 }), method);
    }
  }

  // Keeps what a session asks a viewer to show as it asks, stamped, so a viewer that becomes the
  // newest before the answer comes is shown it too; `send()` asks. Refused, it is taken back, and
  // what was there before stays. One kept in place, as the viewer keeps layers and drawings set
  // again, keeps its first stamp; the others go last, as the viewer has them. With no viewer
  // connected, it is kept for the next, and `unshown` is the answer (2.4).
  async #keep(session, kept, kind, id, value, send, { last = true, unshown = { shown: false } } = {}) {
    const key = `${kind} ${id}`;
    const before = { had: kept.has(id), value: kept.get(id), stamp: session.stamps.get(key),
                     at: [...kept.keys()].indexOf(id) };
    const stamp = last || !before.had ? this.#stamp++ : before.stamp;
    if (last) kept.delete(id);
    kept.set(id, value);
    session.stamps.set(key, stamp);
    if (!this.#bridge.connected) {
      session.unchecked.add(key);
      return unshown;
    }
    try {
      const answer = await send();
      if (kept.get(id) === value) session.unchecked.delete(key);
      return answer;
    } catch (error) {
      // Gone with the viewer it went to, it is still shown on the next, which was shown it.
      if (!error?.gone && kept.get(id) === value && session.stamps.get(key) === stamp) {
        if (before.had) {
          // Back where it was in the order, which says what goes over what.
          const entries = [...kept].filter(([k]) => k !== id);
          entries.splice(Math.min(before.at, entries.length), 0, [id, before.value]);
          kept.clear();
          for (const [k, v] of entries) kept.set(k, v);
          session.stamps.set(key, before.stamp);
        } else {
          kept.delete(id);
          session.stamps.delete(key);
        }
      }
      throw error;
    }
  }

  // A picture: what the person sees, or a view asked for (viewOf), with a layer and item of this
  // session's own. The viewer pictures what the person sees; other views of a file open there are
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
    // Another view is drawn apart from the person's, by gcli, never in the view they are looking
    // at: that is theirs (ADR 0023, decision 2).
    const mac = this.#bridge.kind === "mac";
    const { files = [] } = await this.#page(mac ? "api.files" : "api.describe", {});
    const where = mac ? "The Mac app" : "The viewer";
    if (files.length !== 1 || typeof files[0]?.path !== "string" || !this.#renderNative) {
      throw new ProtocolError(Codes.NotOffered, files.length !== 1
        ? `${where} pictures other views of one file open at a time: leave the view out for what the person sees.`
        : !this.#renderNative
          ? `Other views need gcli, the native engine, which isn't here: leave the view out for what the person sees.`
          : `${where} pictures other views of a file opened by its path: leave the view out for what the person sees.`);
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
  // What a session is told of the open files: an extension inside the viewer their names, not
  // where they are on this computer, which a program outside could read anyway.
  #forSession(session, value) {
    if (!session.inside || !Array.isArray(value?.files)) return value;
    return { ...value, files: value.files.map((file) => {
      if (!file || typeof file !== "object") return file;
      const { path, ...rest } = file;
      return rest;
    }) };
  }

  // What describe answers a session: the files as it may hear of them, and the focus (2.4) as its
  // focus event would say it now.
  #described(session, answer) {
    const said = this.#forSession(session, answer);
    if (!said || typeof said !== "object" || said.focus === undefined) return said;
    return { ...said, focus: this.#ownIds(session, said.focus) ?? {} };
  }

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
    const report = await this.#keep(session, session.layers, "layer", document.id, document,
                                    () => this.#page("annotations", { text: JSON.stringify({ ...document, id: viewerId }) }),
                                    { last: false, unshown: { layer: document.id, title: document.title, shown: false } });
    return this.#ownIds(session, report);
  }

  // A session's call, answered by the group its method is of, or, if none answers it, by what
  // the hub was given to offer (#offered).
  async #call(session, method, params) {
    const needs = session.protocol === 2 ? this.#lacks().get(method) : undefined;
    if (needs) throw this.#notOffered(method, needs);
    try {
      const answer = await this.#callIn(kCallGroups.get(method.split(".")[0]), session, method, params);
      return answer === kUnanswered ? this.#offered(session, method, params) : answer;
    } catch (error) {
      // The viewer doesn't know what it was asked: it is older than this hub.
      if (error instanceof ProtocolError || error?.code !== Codes.NoMethod) throw error;
      throw this.#notOffered(method);
    }
  }

  #callIn(group, session, method, params) {
    switch (group) {
      case "model": return this.#modelCall(session, method, params);
      case "layers": return this.#layersCall(session, method, params);
      case "focus": return this.#focusCall(session, method, params);
      case "view": return this.#viewCall(session, method, params);
      case "commands": return this.#commandsCall(session, method, params);
      case "events": return this.#eventsCall(session, method, params);
      case "drawings": return this.#drawingsCall(session, method, params);
      case "html": return this.#htmlCall(session, method, params);
      case "files": return this.#filesCall(session, method, params);
      case "storage": return this.#storageCall(session, method, params);
      default: return kUnanswered;
    }
  }

  // Saying hello again, opening a file by its path, and what is open.
  async #modelCall(session, method, params) {
    switch (method) {
      case "hello":
        throw new ProtocolError(Codes.InvalidRequest, "Hello was said already.");

      // A file by its path: a program outside's, where the hub can open one.
      case "open": {
        if (session.inside) {
          throw new ProtocolError(Codes.NotOffered, "An extension inside the viewer opens no file by path.");
        }
        if (!this.#open) throw new ProtocolError(Codes.NotOffered, "This viewer opens no file by path.");
        await this.#open(params, (method, asked, options) => this.#page(method, asked, options));
        // With the files' hashes, as describe gives them.
        return this.#described(session, await this.#page("api.describe", {}));
      }

      case "describe":
        return this.#described(session, await this.#page("api.describe", {}));

      case "structure":
        return this.#page("api.structure", {
          filter: typeof params.filter === "string" ? params.filter : "",
          max: Number.isInteger(params.max) && params.max > 0 ? params.max : 10000,
          ...(Number.isInteger(params.document) ? { document: params.document } : {}),
        });

      default:
        return kUnanswered;
    }
  }

  // A session's own annotation layers.
  async #layersCall(session, method, params) {
    switch (method) {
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
          // With no viewer, it was never shown: kept no longer, nothing is left to clear.
          if (this.#bridge.connected) await this.#page("annotations.clear", { id: this.#layerId(session, id) });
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

      default:
        return kUnanswered;
    }
  }

  // Focus, and stepping through items.
  async #focusCall(session, method, params) {
    switch (method) {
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

      default:
        return kUnanswered;
    }
  }

  // The camera, the section, pictures, picks and the geometry queries.
  async #viewCall(session, method, params) {
    const invalid = (message) => new ProtocolError(Codes.InvalidParams, message);
    switch (method) {
      case "camera.frame":
        if (params.turn !== undefined && typeof params.turn !== "boolean") throw invalid("turn is true or false.");
        if (params.turn !== undefined) requireTwo(session, "camera.frame's turn");
        if (params.turn !== undefined && before(this.#viewerVersion(), "0.13.0")) {
          throw this.#notOffered("camera.frame's turn", "0.13.0");
        }
        return this.#page(method, params);

      case "camera.get":
      case "camera.set":
        return this.#page(method, params);

      // A session's section (2.3): the viewer shows it in place of the person's while it lives,
      // until they change theirs.
      case "section": {
        if (session.protocol < 2) return this.#page(method, params);
        // The viewer has one, the last set by any session, until its session clears it; kept as it
        // is asked, so a viewer that comes later is shown it too, or the first, with none connected.
        const planes = Array.isArray(params.planes) ? params.planes : [];
        const three = (v) => Array.isArray(v) && v.length === 3 && v.every(Number.isFinite);
        if (planes.length > 6 || !planes.every((p) => three(p?.point) && three(p?.normal))) {
          throw invalid("A section is up to six planes, each { point, normal }.");
        }
        const before = { section: session.section, holder: this.#holders.section };
        session.section = planes.length > 0 ? { planes } : null;
        if (session.section) this.#holders.section = session;
        else if (before.holder === session) this.#holders.section = null;
        if (!this.#bridge.connected) return session.section ? { shown: false } : {};
        try {
          return await this.#page(method, { ...params, owner: this.#owner(session) });
        } catch (error) {
          if (!error?.gone) {
            session.section = before.section;
            this.#holders.section = before.holder;
          }
          throw error;
        }
      }

      // Back to the view the first framing with turn left, turning about everything again.
      case "camera.back":
        requireTwo(session, method);
        if (params.fly !== undefined && typeof params.fly !== "boolean") throw invalid("fly is true or false.");
        return this.#page("camera.back", { fly: params.fly ?? true });

      // A close view beside the main one, as the kit's detail views: of `size` millimetres about
      // `at`, its spot marked with `letter`.
      case "views.set": {
        requireTwo(session, method);
        if (typeof params.id !== "string" || params.id.length > kDrawingIdLength ||
            !/^[A-Za-z0-9][A-Za-z0-9._:-]*$/.test(params.id)) {
          throw invalid("A view needs an id: 1 to 64 letters, digits and . _ : -");
        }
        if (!(Array.isArray(params.at) && params.at.length === 3 && params.at.every(Number.isFinite))) {
          throw invalid("A view's at is a point in the model: three numbers, in millimetres.");
        }
        if (!(Number.isFinite(params.size) && params.size > 0)) {
          throw invalid("A view's size is how much of the model it shows across, in millimetres, above 0.");
        }
        if (params.letter !== undefined && !(typeof params.letter === "string" && /^[A-Za-z0-9]{1,3}$/.test(params.letter))) {
          throw invalid("A view's letter is 1 to 3 letters or digits.");
        }
        if (!session.views.has(params.id) && session.views.size >= kViewsPerSession) {
          throw new ProtocolError(Codes.OverLimit, `A session shows ${kViewsPerSession} views at most: clear one first.`);
        }
        const view = { id: params.id, at: params.at, size: params.size, ...(params.letter ? { letter: params.letter } : {}) };
        // Set again, it goes last: the last set shows.
        return this.#keep(session, session.views, "view", view.id, view, async () => {
          await this.#page("present", { owner: this.#owner(session), method, params: view });
          return {};
        });
      }

      case "views.clear": {
        requireTwo(session, method);
        if (params.id !== undefined && !session.views.has(params.id)) {
          throw new ProtocolError(Codes.NotYours, `This session has no view ${params.id}.`);
        }
        if (session.views.size > 0 && this.#bridge.connected) {
          await this.#page("present", { owner: this.#owner(session), method, params: params.id !== undefined ? { id: params.id } : {} });
        }
        if (params.id === undefined) session.views.clear();
        else session.views.delete(params.id);
        return {};
      }

      case "picture": {
        const picture = await this.#picture(session, params);
        return picture.annotations ? { ...picture, annotations: this.#ownIds(session, picture.annotations) } : picture;
      }

      case "pick":
        return this.#ownIds(session, await this.#page("pick", { x: params.x, y: params.y }));

      case "scene.box":
      case "scene.faces":
      case "scene.mesh":
      case "scene.distance":
      case "scene.at": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, `${method} is protocol 2's: say hello with protocols [2, 1].`);
        const answer = await this.#page("scene.query", { method, params });
        return method === "scene.at" ? this.#ownIds(session, answer) : answer;
      }

      default:
        return kUnanswered;
    }
  }

  // Commands and panels: a session's own, and every program's for MCP's run_command.
  async #commandsCall(session, method, params) {
    switch (method) {
      case "commands.set": {
        if (!Array.isArray(params.commands)) throw new ProtocolError(Codes.InvalidParams, "commands is an array.");
        this.#fits(params.commands, session.panels);
        session.commands = params.commands;
        const report = this.#ownReport(session, await this.#declared(session));
        this.#deliverPressed(session);
        return report;
      }

      case "panels.set": {
        if (typeof params.id !== "string" || !Array.isArray(params.rows)) {
          throw new ProtocolError(Codes.InvalidParams, "A panel is { id, title, rows }.");
        }
        if (params.id.startsWith("geometryview.")) {
          throw new ProtocolError(Codes.InvalidParams, "Panel ids beginning geometryview. are the viewer's own.");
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

      // Every program's commands, as the person sees them, for MCP's run_command: the AI app's,
      // and a program's outside; an extension inside hears of none but its own. A package's,
      // shown before its program runs, says which it `starts`.
      case "commands.list": {
        if (session.inside) throw new ProtocolError(Codes.NotOffered, "An extension inside the viewer lists no others' commands.");
        const listed = this.#programs?.list() ?? [];
        const starts = (client) => {
          const id = this.#waitingPackage(client);
          return { id, state: listed.find((p) => p.id === id)?.state };
        };
        return {
          commands: [...this.#declaring().flatMap((s) => s.commands.map((command) => ({
            client: { id: s.id, ...s.client }, id: command?.id, title: command?.title,
            key: this.#keys.get(`${s.id} ${command?.id}`) ?? null,
          }))), ...this.#waiting(listed).flatMap((program) => program.commands.map((command) => ({
            client: { id: program.client, name: program.name, version: program.version }, id: command.id,
            title: command.title, key: this.#keys.get(`${program.client} ${command.id}`) ?? null,
            starts: starts(program.client),
          })))],
        };
      }

      // Uses a program's command as the person would.
      case "commands.run": {
        if (session.inside) throw new ProtocolError(Codes.NotOffered, "An extension inside the viewer runs no others' commands.");
        const waiting = this.#waitingPackage(params.client);
        if (waiting !== undefined) return this.#runWaiting(waiting, params.command);
        const owner = [...this.#sessions].find((s) => s.id === params.client && s.client);
        if (!owner || !owner.commands.some((command) => command?.id === params.command)) {
          throw new ProtocolError(Codes.InvalidParams, `No program has the command ${params.command}.`);
        }
        this.#deliver(owner, "command", { method: "command", params: { command: params.command } });
        return {};
      }

      default:
        return kUnanswered;
    }
  }

  // What a session hears: events it subscribes to, and the hook points it answers.
  async #eventsCall(session, method, params) {
    switch (method) {
      case "subscribe": {
        const events = (Array.isArray(params.events) ? params.events : [])
          .filter((e) => !kOwnEvents.includes(e) && !kOwnEvents2.includes(e));
        const lacks = this.#lacks();
        const offered = (session.protocol >= 2 ? [...kEvents, ...kEvents2] : kEvents).filter((event) => !lacks.has(event));
        const unknown = events.filter((event) => !offered.includes(event));
        if (unknown.length > 0) {
          const needs = unknown.map((event) => lacks.get(event)).find(Boolean);
          if (needs) throw this.#notOffered(unknown.join(", "), needs);
          throw new ProtocolError(Codes.NotOffered, `Not offered: ${unknown.join(", ")}.`, { events: offered });
        }
        session.events = new Set(events);
        await this.#subscribe();
        return { events: [...session.events] };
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
        // A package's are those its manifest contributes, as the person saw them when adding it.
        const allowed = session.package?.manifest.contributes.hooks;
        const unlisted = allowed ? params.points.filter((point) => !allowed.includes(point)) : [];
        if (unlisted.length > 0) {
          throw new ProtocolError(Codes.NotOffered, `Its manifest doesn't contribute ${unlisted.join(", ")}: add it to ` +
                                  "contributes.hooks.", { points: allowed });
        }
        // What it is asked about: everything, or its own drawings' and layers' items and its
        // targets' parts (0.13); from face to face of a part, or as the pointer moves between
        // bodies, which its own are unless it says.
        if (params.scope !== undefined && params.scope !== "all" && params.scope !== "own") {
          throw new ProtocolError(Codes.InvalidParams, 'A hook\'s scope is "all" or "own".');
        }
        if (params.faces !== undefined && typeof params.faces !== "boolean") {
          throw new ProtocolError(Codes.InvalidParams, "A hook's faces is true or false.");
        }
        const targets = params.targets ?? [];
        if (!Array.isArray(targets) || targets.length > kHookTargets ||
            targets.some((target) => !target || typeof target !== "object" || Array.isArray(target))) {
          throw new ProtocolError(Codes.InvalidParams, `A hook's targets are a list of at most ${kHookTargets}, ` +
                                  "each named as a layer names one.");
        }
        if (targets.length > 0 && params.scope !== "own") {
          throw new ProtocolError(Codes.InvalidParams, 'A hook\'s targets are for the scope "own".');
        }
        if ((params.scope !== undefined || params.faces !== undefined || params.targets !== undefined) &&
            before(this.#viewerVersion(), "0.13.0")) {
          throw this.#notOffered("a hook's scope", "0.13.0");
        }
        const own = params.scope === "own";
        session.scope = { own, faces: params.faces ?? !own, targets };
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
        return kUnanswered;
    }
  }

  // A session's drawings and appearances.
  async #drawingsCall(session, method, params) {
    switch (method) {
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
        const report = await this.#keep(session, session.drawings, "drawing", params.id,
                                        withKeptMeshes(params, session.drawings.get(params.id)), async () => {
          const answer = await this.#page("drawing.set", { owner: this.#owner(session), params });
          if (answer?.error) throw new ProtocolError(Codes.InvalidParams, answer.error);
          return answer;
        }, { last: false, unshown: { drawing: params.id, shown: false } });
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
        // Its focus and hover go with the drawing, as the viewer lets them go.
        for (const key of ["focus", "hover"]) {
          if (session[key] && (params.id === undefined || session[key].drawing === params.id)) {
            session[key] = null;
            if (this.#holders[key] === session) this.#holders[key] = null;
          }
        }
        return {};
      }

      // One of this session's drawn items focused, the others stepping back, or shown as hovered;
      // {} for none.
      case "draw.focus":
      case "draw.hover": {
        requireTwo(session, method);
        const focus = method === "draw.focus";
        let item = null;
        if (params.drawing !== undefined || params.item !== undefined) {
          const drawing = session.drawings.get(params.drawing);
          if (!drawing) throw new ProtocolError(Codes.NotYours, `This session has no drawing ${params.drawing}.`);
          const count = Array.isArray(drawing.items) ? drawing.items.length : 0;
          if (!(Number.isInteger(params.item) && params.item >= 0 && params.item < count)) {
            throw new ProtocolError(Codes.InvalidParams, `item is the place of one of drawing ${params.drawing}'s ${count} items, from 0.`);
          }
          if (focus && params.meshes !== undefined && !kFocusMeshes.includes(params.meshes)) {
            throw new ProtocolError(Codes.InvalidParams, "meshes is quiet, glass or hidden.");
          }
          item = { drawing: params.drawing, item: params.item, ...(focus && params.meshes ? { meshes: params.meshes } : {}) };
        }
        // The viewer has one of each: the last set, by any session, until it is left. Kept as it is
        // asked, as #keep keeps the rest.
        const key = focus ? "focus" : "hover";
        const before = { item: session[key], holder: this.#holders[key] };
        session[key] = item;
        if (item) this.#holders[key] = session;
        else if (before.holder === session) this.#holders[key] = null;
        // With no viewer, kept for the next.
        if (!this.#bridge.connected) return item ? { shown: false } : {};
        try {
          if (item || before.item) await this.#page("present", { owner: this.#owner(session), method, params: item ?? {} });
        } catch (error) {
          if (!error?.gone && session[key] === item) {
            session[key] = before.item;
            this.#holders[key] = before.holder;
          }
          throw error;
        }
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
        // Set again, it goes last, as the viewer has it: it wins where another gives the same.
        const report = await this.#keep(session, session.appearances, "appearance", params.id, params, async () => {
          const answer = await this.#page("appearance.set", { owner: this.#owner(session), params });
          if (answer?.error) throw new ProtocolError(Codes.InvalidParams, answer.error);
          return answer;
        }, { unshown: { appearance: params.id, shown: false } });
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

      default:
        return kUnanswered;
    }
  }

  // A session's HTML panels.
  async #htmlCall(session, method, params) {
    switch (method) {
      case "html.show": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "html.show is protocol 2's: say hello with protocols [2, 1].");
        if (typeof params.id !== "string" || params.id.length > kDrawingIdLength ||
            !/^[A-Za-z0-9][A-Za-z0-9._:-]*$/.test(params.id)) {
          throw new ProtocolError(Codes.InvalidParams, "A panel needs an id: 1 to 64 letters, digits and . _ : -");
        }
        // A panel its manifest lists, by its id alone: its page, title and place are the manifest's.
        if (params.html === undefined) {
          const listed = session.package?.manifest.contributes.panels.find((panel) => panel.id === params.id);
          if (!listed) {
            throw new ProtocolError(Codes.InvalidParams, "A panel's html is its page, as text, unless its manifest lists one by that id.");
          }
          params = { ...params, html: new TextDecoder().decode(await this.#packages.read(session.package.id, listed.page)),
                     title: params.title ?? listed.title, where: params.where ?? listed.where };
        }
        if (typeof params.html !== "string") throw new ProtocolError(Codes.InvalidParams, "A panel's html is its page, as text.");
        if (kEncoder.encode(params.html).length > kHtmlBytes) {
          throw new ProtocolError(Codes.OverLimit, `A panel's page is ${kHtmlBytes} bytes at most.`);
        }
        const where = params.where ?? "side";
        if (!Object.hasOwn(kHtmlSizes, where)) throw new ProtocolError(Codes.InvalidParams, "A panel shows where \"side\" or \"sheet\".");
        if (params.title !== undefined && typeof params.title !== "string") {
          throw new ProtocolError(Codes.InvalidParams, "A panel's title is text.");
        }
        if (!session.html.has(params.id) && session.html.size >= kHtmlPerSession) {
          throw new ProtocolError(Codes.OverLimit, `A session shows ${kHtmlPerSession} HTML panels at most: hide one first.`);
        }
        const size = {};
        for (const [key, [least, most, otherwise]] of Object.entries(kHtmlSizes[where])) {
          if (params[key] !== undefined && !Number.isFinite(params[key])) {
            throw new ProtocolError(Codes.InvalidParams, `A panel's ${key} is a number of points.`);
          }
          size[key] = Math.round(Math.min(most, Math.max(least, params[key] ?? otherwise)));
        }
        const shown = { owner: this.#owner(session), id: params.id, title: (params.title ?? "").slice(0, kHtmlTitleLength),
                        html: params.html, where, ...size, program: session.client?.name ?? "" };
        session.html.delete(params.id);
        session.html.set(params.id, shown);
        session.stamps.set(`html ${params.id}`, this.#stamp++);
        if (!this.#bridge.connected) return { shown: false };
        await this.#page("html.show", shown);
        return { shown: true };
      }

      case "html.hide": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "html.hide is protocol 2's: say hello with protocols [2, 1].");
        if (params.id !== undefined && !session.html.has(params.id)) {
          throw new ProtocolError(Codes.NotYours, `This session has no HTML panel ${params.id}.`);
        }
        if (session.html.size > 0 && this.#bridge.connected) {
          await this.#page("html.hide", { owner: this.#owner(session), ...(params.id !== undefined ? { id: params.id } : {}) });
        }
        if (params.id === undefined) session.html.clear();
        else session.html.delete(params.id);
        return {};
      }

      // A message to one of its panels' pages, as it is: JSON, as the page posts its own.
      case "html.post": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "html.post is protocol 2's: say hello with protocols [2, 1].");
        if (!session.html.has(params.id)) throw new ProtocolError(Codes.NotYours, `This session has no HTML panel ${params.id}.`);
        if (!("message" in params)) throw new ProtocolError(Codes.InvalidParams, "html.post sends a message.");
        if (kEncoder.encode(JSON.stringify(params.message) ?? "").length > kHtmlMessageBytes) {
          throw new ProtocolError(Codes.OverLimit, `A panel's message is ${kHtmlMessageBytes} bytes at most.`);
        }
        await this.#page("html.post", { owner: this.#owner(session), id: params.id, message: params.message });
        return {};
      }

      default:
        return kUnanswered;
    }
  }

  // Its package's files, and the open files' bytes.
  async #filesCall(session, method, params) {
    switch (method) {
      // A file of its package, as bytes in base64: what it needs that isn't in its module.
      case "package.read": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "package.read is protocol 2's: say hello with protocols [2, 1].");
        if (!session.package) throw new ProtocolError(Codes.NotOffered, "package.read is for an installed package's program.");
        if (typeof params.path !== "string") throw new ProtocolError(Codes.InvalidParams, "package.read needs a path in the package.");
        let bytes;
        try {
          bytes = await this.#packages.read(session.package.id, params.path);
        } catch (error) {
          throw new ProtocolError(Codes.InvalidParams, error.message);
        }
        return { bytes: base64Of(bytes), size: bytes.length };
      }

      // An open file's bytes, as the viewer holds them, in base64: what a program or an extension
      // reads the file itself from, wherever it came from (0.12).
      case "files.read": {
        if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "files.read is protocol 2's: say hello with protocols [2, 1].");
        if (!this.#readsFiles(session)) {
          throw new ProtocolError(Codes.NotOffered, "files.read is for packages whose manifest asks for permissions.files [\"open\"].");
        }
        const { document = 0, offset = 0, length = kReadBytes } = params;
        const whole = (n) => Number.isSafeInteger(n) && n >= 0;
        if (!whole(document) || !whole(offset) || !whole(length) || length < 1 || length > kReadBytes) {
          throw new ProtocolError(Codes.InvalidParams, `files.read is { document, offset, length }: whole numbers, length 1 to ${kReadBytes}.`);
        }
        const answer = await this.#page("files.read", { document, offset, length });
        return { document, offset, size: answer.size, bytes: answer.bytes };
      }

      default:
        return kUnanswered;
    }
  }

  // What an extension keeps from one run to the next.
  async #storageCall(session, method, params) {
    switch (method) {
      // What an extension keeps from one run to the next, by its id: JSON values by key.
      case "storage.get": {
        const id = this.#storageOf(session);
        if (params.keys !== undefined && (!Array.isArray(params.keys) || params.keys.some((k) => typeof k !== "string"))) {
          throw new ProtocolError(Codes.InvalidParams, "storage.get's keys are a list of text, or left out for all.");
        }
        const kept = await this.#storage.read(id);
        const keys = params.keys ?? Object.keys(kept);
        return { values: Object.fromEntries(keys.filter((key) => Object.hasOwn(kept, key)).map((key) => [key, kept[key]])) };
      }
      case "storage.set": {
        const id = this.#storageOf(session);
        const values = params.values;
        if (!values || typeof values !== "object" || Array.isArray(values)) {
          throw new ProtocolError(Codes.InvalidParams, "storage.set takes values: { key: JSON value }, null taking a key away.");
        }
        // One at a time for an id, so each reads what the one before wrote.
        const before = this.#storing.get(id) ?? Promise.resolve();
        const now = before.then(() => this.#store(id, values));
        // The next waits on this one whether or not it failed; its failure is this caller's.
        this.#storing.set(id, now.catch(() => {}));
        await now;
        return {};
      }

      default:
        return kUnanswered;
    }
  }

  // A method the hub was given to offer, for the person's own programs; or none.
  async #offered(session, method, params) {
    if (Object.hasOwn(this.#methods, method) && !session.inside && !session.program) {
      try {
        return await this.#methods[method](params);
      } catch (error) {
        if (error instanceof ProtocolError) throw error;
        throw new ProtocolError(Codes.InvalidParams, error.message);
      }
    }
    throw new ProtocolError(kMethods.includes(method) ? Codes.NotOffered : Codes.NoMethod,
                            `This viewer offers no ${method}.`);
  }

  // Changes an extension's storage: values by key, null taking one away, within its limits.
  async #store(id, values) {
    const kept = { ...(await this.#storage.read(id)) };
    for (const [key, value] of Object.entries(values)) {
      if (key.length === 0 || key.length > kStorageKeyLength) {
        throw new ProtocolError(Codes.InvalidParams, `A storage key is 1 to ${kStorageKeyLength} characters.`);
      }
      if (value === null) delete kept[key];
      else kept[key] = value;
    }
    if (Object.keys(kept).length > kStorageKeys) {
      throw new ProtocolError(Codes.OverLimit, `An extension keeps ${kStorageKeys} keys at most.`);
    }
    if (kEncoder.encode(JSON.stringify(kept)).length > kStorageBytes) {
      throw new ProtocolError(Codes.OverLimit, `An extension keeps ${kStorageBytes >> 20} MB at most.`);
    }
    await this.#storage.write(id, kept);
  }

  // The id a session is known by, where it has one: its package's, or an extension's inside.
  #identity(session) {
    return session.program?.id ?? (session.inside?.id || null);
  }

  // Where its storage is: its id's, for one that has an id.
  #storageOf(session) {
    if (session.protocol < 2) throw new ProtocolError(Codes.NoMethod, "Storage is protocol 2's: say hello with protocols [2, 1].");
    const id = this.#identity(session);
    if (!id || !this.#storage) {
      throw new ProtocolError(Codes.NotOffered, "Storage is for an extension, or a package's program: one with an id.");
    }
    return id;
  }

  // The name a session has in the person's order: its id where it has one, else its name.
  #key(session) {
    return this.#identity(session) ?? session.client.name;
  }

  /// The owner's interest in the viewer's events changed (`watch`): the viewer is told again.
  watchChanged() {
    this.#quietly(this.#subscribe(), "subscribe");
  }

  // Tells the page which events to send: those some session asked for, and the owner watches.
  // Nothing is made for none.
  async #subscribe() {
    const events = [...new Set([...[...this.#sessions].flatMap((s) => (s.client ? [...s.events] : [])),
                                ...(this.#watch?.events() ?? []), ...(this.#whenMatters() ? ["model"] : [])])].sort();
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
      .sort((a, b) => (this.#ranks.get(this.#key(a)) ?? Infinity) - (this.#ranks.get(this.#key(b)) ?? Infinity) ||
                      a.id - b.id);
  }

  // Which hook points programs answer changed: their places in the order are read, a program new
  // to it going last, and the viewer is told which points to ask. Nothing is asked for none.
  async #hooksChanged({ declare = true } = {}) {
    const hooked = [...this.#sessions].filter((s) => s.client && s.hooks.size > 0);
    this.#ranks = hooked.length > 0 ? this.#order.ranks(hooked.map((s) => this.#key(s))) : new Map();
    const points = kHookPoints.filter((point) => hooked.some((s) => s.hooks.has(point)));
    // The Programs view says who answers what, and in which order.
    if (declare && this.#bridge.connected) this.#quietly(this.#declare(), "programs");
    // Each session's scope, so the viewer asks hover and clicks only over what one takes in, and
    // says whose to ask.
    const scopes = hooked.map((s) => ({
      owner: this.#owner(s), points: [...s.hooks], scope: s.scope.own ? "own" : "all", faces: s.scope.faces,
      ...(s.scope.targets.length > 0 ? { targets: s.scope.targets } : {}),
    }));
    // None is "", as a page that attaches starts: it is told nothing until a program hooks.
    const key = points.length > 0 ? JSON.stringify({ points, scopes }) : "";
    if (key === this.#hooked || !this.#bridge.connected) return;
    this.#hooked = key;
    try {
      await this.#bridge.request("hooks.set", { points, scopes }, { waitMs: 0, timeoutMs: 10_000 });
    } catch {
      this.#hooked = null; // told again at the next change
    }
  }

  // The viewer asks what to do at a hook point: every program that answers it, at once, as the
  // viewer waits for them all together. The answer, or `default` if all passed, goes back. A
  // hover's `default` with a show is an answer: the viewer's own hover, and the show too (2.3).
  async #hookAsk({ ask, point, for: owners, ...asked } = {}, viewer = null) {
    if (!kHookPoints.includes(point) || !Number.isInteger(ask)) return;
    const asking = this.#hookOwners(point).filter((s) => this.#asksOf(s, point, owners, asked));
    const chosen = await this.#firstAnswer(asking, point, asked);
    const answer = chosen ? this.#hookAnswer(chosen.session, point, chosen.reply) : { default: true };
    const owner = chosen ? this.#owner(chosen.session) : "";
    if (!this.#bridge.connected) return;
    // To the viewer that asked, though another may be the newest by now.
    const params = { ask, owner, answer };
    await this.#quietly(viewer ? this.#bridge.requestTo(viewer, "hook.answer", params, { timeoutMs: 10_000 })
                               : this.#bridge.request("hook.answer", params, { waitMs: 0, timeoutMs: 10_000 }),
                        "hook.answer");
  }

  // Whether a session is asked at a hook point: those whose scope takes in what is under, where the
  // viewer says (0.13); the card, of one scoped to its own, only about its own item focused; else
  // every one.
  #asksOf(session, point, owners, asked) {
    if (Array.isArray(owners)) return owners.includes(this.#owner(session));
    if (point === "card" && session.scope.own) return this.#ownId(session, asked.focus?.layer) !== null;
    return true;
  }

  // Asks each of `asking` at once, and settles on the first in their order to answer other than
  // `default`, once all before it have passed, or haven't answered as the viewer's time runs out:
  // `{session, reply}`, or null once all pass. Past that time, the first to answer other than
  // `default` still goes, late, for the viewer to show if it can; so one yet to answer is waited
  // for, up to kHookWaitMs.
  #firstAnswer(asking, point, asked) {
    const answers = (reply) => reply.default !== true || (point === "hover" && Array.isArray(reply.show));
    return new Promise((resolve) => {
      const replies = asking.map(() => undefined); // undefined while awaited; null for none
      let late = false;
      const settle = (chosen) => {
        clearTimeout(timer);
        resolve(chosen);
      };
      const choose = () => {
        for (let i = 0; i < asking.length; ++i) {
          if (replies[i] === undefined && !late) return;
          if (replies[i] && answers(replies[i])) return settle({ session: asking[i], reply: replies[i] });
        }
        if (replies.every((reply) => reply !== undefined)) settle(null);
      };
      const timer = setTimeout(() => {
        late = true;
        choose();
      }, kHookBudgetMs[point] - kHookMarginMs);
      asking.forEach((session, i) => this.#askHook(session, point, asked).then((reply) => {
        replies[i] = reply;
        choose();
      }));
      choose();
    });
  }

  // What a hook point is asked with, as this session may hear it: what is under the pointer, or
  // what the card is about.
  #hookParams(session, point, { under = {}, shift = false, selection = { count: 0, selected: [] }, focus } = {}) {
    if (point === "card") return { selection, ...(focus ? { focus: this.#ownIds(session, focus) } : {}) };
    return { under: this.#ownIds(session, under), ...(point === "click" ? { shift: shift === true } : {}) };
  }

  // A program's answer, as the viewer takes it: what it shows, selects, or puts in the card.
  #hookAnswer(session, point, reply) {
    if (point === "hover") {
      return Array.isArray(reply.show) ? { show: reply.show, ...(reply.default === true ? { default: true } : {}) } : {};
    }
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
      // An extension inside the viewer says how long it took, from hearing the ask to answering:
      // that is what counts, and not the viewer's own wait on either side, as while it draws a
      // frame before the ask can go (ADR 0023, "Built (X10)"). Others are timed there and back.
      const finish = (reply, counted = true, took = undefined) => {
        if (!session.asks.delete(id)) return;
        clearTimeout(timer);
        const own = session.inside && !session.relayed && Number.isFinite(took) && took >= 0 ? took : null;
        if (counted) this.#timed(session, point, own ?? performance.now() - started);
        resolve(reply && typeof reply === "object" && !Array.isArray(reply) ? reply : null);
      };
      const timer = setTimeout(() => finish(null), kHookWaitMs);
      session.asks.set(id, finish);
      this.#send(session, { id, method: `hook.${point}`, params: this.#hookParams(session, point, asked) });
    });
  }

  // How long a session's hook answers may take: an extension's inside the viewer less than a
  // program's, which come through a socket.
  #budget(session) {
    return session.inside && !session.relayed ? kInsideBudgetMs : kHookBudgetMs;
  }

  // An answer came in its time, or late: the third late in a row takes the hook point from it.
  #timed(session, point, ms) {
    const budget = this.#budget(session)[point];
    if (ms <= budget) {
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
      point, why: `Three answers in a row came later than ${budget} ms.` } });
    this.#quietly(this.#hooksChanged(), "hooks.set");
  }

  // A program's commands and panels must fit their limit, or none of the change is kept.
  #fits(commands, panels) {
    if (kEncoder.encode(JSON.stringify({ commands, panels: [...panels.values()] })).length > kDeclaredBytes) {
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
      await this.#quietly(this.#declare(), "programs");
      throw error;
    }
  }

  async #declare() {
    if (!this.#bridge.connected) return null;
    const listed = this.#programs?.list() ?? [];
    const programs = [...this.#declaring().map((s) => ({
      client: s.id, name: s.client.name, version: s.client.version ?? "",
      commands: s.program ? s.commands.filter((c) => this.#shows(this.#whenOf(s.program.id, c?.id))) : s.commands,
      panels: [...s.panels.values(), ...this.#programPanel(listed.find((p) => p.id === s.program?.id), s.panels.size)],
      ...(s.hooks.size > 0 ? { hooks: kHookPoints.filter((p) => s.hooks.has(p)), after: this.#askedBefore(s) } : {}),
      ...(s.hooksOff.size > 0 ? { off: kHookPoints.filter((p) => s.hooksOff.has(p)) } : {}),
    })), ...this.#waiting(listed)];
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

  // Whether a session may read the open files' bytes: the person's own programs, as they could
  // read them anyway, and a package's code whose manifest asks to.
  #readsFiles(session) {
    if (session.package) return session.package.manifest.permissions.files?.includes("open") === true;
    return !session.inside && !session.program;
  }

  /// The owner's packages or their programs changed: what the viewer shows of them is said again.
  programsChanged() {
    if (!this.#programs) return;
    this.#subscribe();
    this.#quietly(this.#followFiles().then(() => this.#declare()), "programs");
  }

  // ---- Commands before their programs run (0.12)

  // The program a package's session is, once it has said hello: its token was its package's.
  #programSession(id) {
    return [...this.#sessions].find((s) => s.client && s.program?.id === id) ?? null;
  }

  // A manifest command's `when`, or undefined.
  #whenOf(id, command) {
    return this.#packages?.of(id)?.manifest?.contributes?.commands?.find((c) => c.id === command)?.when;
  }

  #shows(when) {
    return !when || when.files.some((kind) => this.#openKinds.has(kind));
  }

  // Whether an enabled package has a command shown only with files of a kind: what is open is
  // then followed.
  #whenMatters() {
    return Boolean(this.#programs && this.#packages) && this.#programs.list().some((program) => program.enabled &&
      (this.#packages.of(program.id)?.manifest?.contributes?.commands ?? []).some((command) => command.when));
  }

  // Each enabled package's program that hasn't declared anything yet: its manifest's commands,
  // shown as the program's would be, and its state, under a client number of its own. Their keys
  // are taken only once it runs: a key pressed by chance, or meant for another, starts nothing.
  #waiting(listed = this.#programs?.list() ?? []) {
    if (!this.#packages) return [];
    return listed.flatMap((program) => {
      if (!program.enabled) return [];
      if (this.#programSession(program.id)?.declared > 0) return [];
      const keys = program.state === "running";
      const commands = (this.#packages.of(program.id)?.manifest?.contributes?.commands ?? [])
        .filter((command) => this.#shows(command.when))
        .map(({ id, title, key, toolbar }) => ({ id, title, ...(key && keys ? { key } : {}), ...(toolbar ? { toolbar } : {}) }));
      if (!this.#waitingClients.has(program.id)) this.#waitingClients.set(program.id, this.#nextWaiting++);
      return [{ client: this.#waitingClients.get(program.id), name: program.name, version: program.version ?? "",
                commands, panels: this.#programPanel(program, 0) }];
    });
  }

  // The package a client number shown before its program ran is, or undefined.
  #waitingPackage(client) {
    return [...this.#waitingClients].find(([, number]) => number === client)?.[0];
  }

  // A package's command, as listed before its program ran, run for the AI app: held for the
  // program until it declares it, as the person's press is, and answered once it has. Only a
  // program that runs, or has, takes it: programs.propose starts one, asking the person where it
  // must; another program may not.
  #runWaiting(id, command) {
    const program = this.#programs?.list().find((p) => p.id === id);
    const offered = [...(this.#packages?.of(id)?.manifest?.contributes?.commands ?? []),
                     ...(this.#programSession(id)?.commands ?? [])];
    if (!program || !offered.some((c) => c?.id === command)) {
      throw new ProtocolError(Codes.InvalidParams, `No program has the command ${command}.`);
    }
    if (program.state !== "running") {
      throw new ProtocolError(Codes.NotOffered, `${program.name} isn't running, so it can't take ${command}: ` +
                              "programs.propose starts it, asking the person where it must.");
    }
    return new Promise((resolve, reject) => this.#press(id, command, { resolve, reject }));
  }

  // A package's program's state, and Start or Stop: a panel of its own, if it has room for one.
  #programPanel(program, panels) {
    if (!program || panels >= kMostPanels) return [];
    const running = program.state === "running" || program.state === "restarting";
    return [{ id: kProgramPanel, title: "Program", rows: [
      { kind: "value", key: "State", value: kStateWords[program.state] ?? program.state },
      ...(program.why && program.state !== "running" ? [{ kind: "text", text: program.why.slice(0, 1000) }] : []),
      running ? { kind: "button", id: "stop", label: "Stop" } : { kind: "button", id: "start", label: "Start" },
    ] }];
  }

  // The person pressed Start or Stop for a package's program.
  #startOrStop(id, which) {
    const program = this.#programs.list().find((p) => p.id === id);
    if (!program) return;
    if (which === "stop") {
      this.#quietly(this.#programs.stop(id), "stop");
      return;
    }
    this.#programs.start(id).catch((error) => this.#notice(`${program.name} didn't start: ${error?.message ?? error}`));
  }

  // While an enabled package has a command for files of a kind, what is open is followed: from
  // what the viewer has open, as that begins, then its model events.
  async #followFiles() {
    const follow = this.#whenMatters();
    const begins = follow && !this.#following;
    this.#following = follow;
    if (begins) await this.#learnFiles({ declare: false });
  }

  // The kinds of file open, as a model event or describe lists them; what shows is said again if
  // they changed.
  #filesOpen(files, { declare = true } = {}) {
    const kinds = new Set(files.map((file) => fileKind(file?.name)).filter(Boolean));
    const changed = kinds.size !== this.#openKinds.size || [...kinds].some((kind) => !this.#openKinds.has(kind));
    this.#openKinds = kinds;
    if (changed && declare) this.#quietly(this.#declare(), "programs");
  }

  // What a viewer has open: nothing, if it says no model is.
  async #learnFiles({ declare = true } = {}) {
    const mac = this.#bridge.kind === "mac";
    const answer = await this.#bridge.request(mac ? "api.files" : "api.describe", {}, { waitMs: 0, timeoutMs: 10_000 })
      .catch(() => ({ files: [] }));
    this.#filesOpen(Array.isArray(answer?.files) ? answer.files : [], { declare });
  }

  // A package's command pressed before its program declared it: started, and the command held for
  // it. If it hasn't declared the command in kPressWaitMs, the person is told why; or, run for the
  // AI app, `waiter` is.
  #press(id, command, waiter = null) {
    const program = this.#programs.list().find((p) => p.id === id);
    if (!program) return;
    const session = this.#programSession(id);
    if (session?.commands.some((c) => c?.id === command)) {
      this.#deliver(session, "command", { method: "command", params: { command } });
      waiter?.resolve({});
      return;
    }
    const before = this.#pressed.get(id);
    if (before) {
      clearTimeout(before.timer);
      before.waiter?.reject(new ProtocolError(Codes.InvalidParams, `${program.name} was given ${command} before it took ${before.command}.`));
    }
    const pressed = { command, waiter };
    const fail = (text) => {
      if (this.#pressed.get(id) !== pressed) return;
      clearTimeout(pressed.timer);
      this.#pressed.delete(id);
      if (waiter) waiter.reject(new ProtocolError(Codes.Internal, text));
      else this.#notice(text);
    };
    pressed.timer = setTimeout(() => {
      const now = this.#programs.list().find((p) => p.id === id) ?? program;
      const why = now.state === "failed" || now.state === "restarting" ? ` ${now.why}`
        : now.state === "running" ? " It is running, but didn't offer that command." : ` It is ${now.state}.`;
      fail(`${program.name} didn't take the command in ${kPressWaitMs / 1000} seconds.${why} Its log: ${now.log}`);
    }, kPressWaitMs);
    pressed.timer.unref?.();
    this.#pressed.set(id, pressed);
    if (program.state !== "running") this.#notice(`Starting ${program.name}…`, 2);
    this.#programs.start(id).catch((error) => fail(`${program.name} didn't start: ${error?.message ?? error}`));
  }

  // A package's program declared its commands: one pressed before it did reaches it now.
  #deliverPressed(session) {
    const id = session.program?.id;
    const pressed = id ? this.#pressed.get(id) : null;
    if (!pressed || !session.commands.some((c) => c?.id === pressed.command)) return;
    clearTimeout(pressed.timer);
    this.#pressed.delete(id);
    this.#deliver(session, "command", { method: "command", params: { command: pressed.command } });
    pressed.waiter?.resolve({});
  }

  // A line for the person, in the viewer: for `seconds`.
  #notice(text, seconds = 10) {
    if (!this.#bridge.connected) return;
    this.#quietly(this.#bridge.request("notice", { text, seconds }, { waitMs: 0, timeoutMs: 10_000 }), "notice");
  }

  // Tells the page who is connected, for the person to see and disconnect.
  #listSessions() {
    if (!this.#bridge.connected) return;
    this.#quietly(this.#bridge.request("clients", { sessions: this.sessions }, { waitMs: 0, timeoutMs: 10_000 }),
                  "clients");
  }

  // An event from the page, to each session that asked for it; or the person disconnecting one.
  #event(event, params, viewer = null) {
    this.#watch?.heard(event, params);
    // What is open, for commands shown only with files of a kind.
    if (event === "model" && this.#programs) this.#filesOpen(Array.isArray(params?.files) ? params.files : []);
    // Start or Stop, in the panel the hub adds to a package's program.
    if (event === "command" && params?.panel === kProgramPanel) {
      const id = params.client >= kWaitingClients ? this.#waitingPackage(params.client)
        : [...this.#sessions].find((s) => s.id === params.client)?.program?.id;
      if (id && (params.command === "start" || params.command === "stop")) this.#startOrStop(id, params.command);
      return;
    }
    // A package's command, pressed before its program declared it: the program is started, and
    // told once it has.
    if (event === "command" && params?.client >= kWaitingClients) {
      const id = this.#waitingPackage(params.client);
      if (id && typeof params.command === "string" && params.command !== "#first") this.#press(id, params.command);
      return;
    }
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
        session.views.clear();
        session.focus = session.hover = session.section = null;
      }
      this.#holders = { focus: null, hover: null, section: null };
      return;
    }
    // The viewer asks programs what a hook point does.
    if (event === "hook.ask") {
      this.#quietly(this.#hookAsk(params ?? {}, viewer), "hook.ask");
      return;
    }
    // The person asked a program first for its hook points: it goes first in their order.
    if (event === "command" && params?.command === "#first") {
      const session = [...this.#sessions].find((s) => s.id === params?.client && s.client);
      if (session) {
        this.#order.move(this.#key(session), 0);
        this.#quietly(this.#hooksChanged(), "hooks.set");
      }
      return;
    }
    // A panel's page posted its program a message, or the person closed the panel: its program
    // alone is told.
    if (event === "html.message" || event === "html.closed") {
      const owner = [...this.#sessions].find((s) => this.#owner(s) === params?.owner && s.html.has(params?.id));
      if (!owner) return;
      if (event === "html.closed") owner.html.delete(params.id);
      const said = event === "html.message" ? { id: params.id, message: params.message } : { id: params.id };
      this.#deliver(owner, event, { method: event, params: said });
      return;
    }
    // The person used a program's command or control: that program alone is told.
    if (event === "command") {
      const owner = [...this.#sessions].find((s) => s.id === params?.client && s.client);
      const { client, ...rest } = params ?? {};
      if (owner) this.#deliver(owner, event, { method: "command", params: rest });
      return;
    }
    // The pointer: what is under it, as each session may hear of it; the newest move wins while a
    // session is behind, a press or release never.
    if (event === "pointer") {
      for (const session of this.#sessions) {
        if (!session.client || !session.events.has(event)) continue;
        const said = { ...params, under: this.#forSession(session, this.#ownIds(session, params?.under ?? {})) };
        this.#deliver(session, params?.kind === "move" ? "pointer.move" : event, { method: event, params: said });
      }
      return;
    }
    for (const session of this.#sessions) {
      if (!session.client || !session.events.has(event)) continue;
      this.#deliver(session, event, { method: event, params: this.#forSession(session, this.#ownIds(session, params)) });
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
