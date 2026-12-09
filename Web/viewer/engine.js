// The engine in the page: loads the WebAssembly module, answers its host calls, streams files into
// it, draws the overlay's text, and wraps its geo_web_* functions. Framework-free; everything runs
// on the main thread, as the engine does.

import createGeometryView from "./build/geometryview-web.mjs";
import { readItems } from "./display-list.js";

// GeoEventKind, as engine.h numbers them.
export const Events = Object.freeze({
  Loading: 0, SceneReady: 1, Failed: 2, Progress: 3, ModelReady: 4, SelectionChanged: 5,
  HoverChanged: 6, LooksChanged: 7, VisibilityChanged: 8, Annotations: 9, FocusChanged: 10,
  AnnotationLayers: 11, DetailChanged: 12, Answer: 13, CameraMoved: 14, Picked: 15,
  Programs: 16, ProgramsChanged: 17, ProgramCommand: 18, TrianglesChanged: 19, Drawing: 20,
  HookAsk: 21, Pointer: 22, Key: 23,
});
// The hook points programs answer (engine.h's GeoHook), as `setHooks` takes them.
export const Hooks = Object.freeze({ Hover: 1, Click: 2, Card: 4 });
// How the pointer picks: what a click selects (engine.h's GeoSelectionMode).
export const SelectionModes = Object.freeze({ Faces: 0, Bodies: 1, Parts: 2, Triangles: 3 });
const kHoveredTriangle = 0xFFFFFFFF;
// What `ask` can ask, and the reports `setReports` turns on (engine.h).
export const Questions = Object.freeze({ Camera: 0, Pick: 1, Selection: 2, Files: 3, Scene: 4, Query: 5 });
export const Reports = Object.freeze({ Camera: 1, Picks: 2, Pointer: 4, Keys: 8 });
const kCameraFields = Object.freeze({ eye: 1, target: 2, up: 4, height: 8, fov: 16, projection: 32 });
export const Actions = Object.freeze({
  Fit: 0, ClearSelection: 1, ToggleProjection: 2, ShowAll: 3, UnghostAll: 4, Isolate: 5,
  HideSelection: 6, GhostSelection: 7, Undo: 8, Redo: 9, ViewFront: 10, ViewBack: 11,
  ViewLeft: 12, ViewRight: 13, ViewTop: 14, ViewBottom: 15, ViewIso: 16, FitSelection: 17,
  ToggleSeeThrough: 18, LeaveFocus: 19, NextItem: 20, PreviousItem: 21, NextPlacement: 22,
  PreviousPlacement: 23,
});
export const Pointer = Object.freeze({ Move: 0, Down: 1, Up: 2, Scroll: 3, Magnify: 4, Leave: 5,
                                       Cancel: 6 });
export const Buttons = Object.freeze({ None: 0, Left: 1, Right: 2, Middle: 3 });
export const Modifiers = Object.freeze({ Shift: 1, Control: 2, Option: 4, Command: 8, Space: 16 });
export const NodeKinds = Object.freeze({ Assembly: 0, Part: 1, Body: 2 });
export const NodeActions = Object.freeze({ Hide: 0, Show: 1, Ghost: 2, Unghost: 3, Isolate: 4 });
export const Tools = Object.freeze({ Select: 0, Hide: 1, Ghost: 2 });

// The overlay atlas's layout, as gpu_types.h fixes it.
const kAtlasWidth = 512, kAtlasHeight = 6 * 48 + 48;
const kLabelWidth = 144, kLabelHeight = 48, kGlyphWidth = 28, kGlyphHeight = 48;
const kAtlasGlyphs = " 0123456789.kmu";

// Bytes handed to the engine at a time, through one staging buffer it owns.
const kStage = 1 << 20;

// Why the frame loop runs, from its stat: just started, the core wants frames (something moves, or
// it lingers after), the still view's samples are yet to be drawn, or both.
const kLoopCauses = [null, "starting", "moving", "settling", "moving, settling"];

export class Engine {
  // `canvas` is drawn into; `handlers` takes the engine's events: { event(kind, document, node,
  // done, total, message), framesRunning(running) }.
  static async start(canvas, handlers, { phone = false } = {}) {
    const engine = new Engine(canvas, handlers, phone);
    await engine.#load();
    return engine;
  }

  #module = null;
  #canvas;
  #handlers;
  #sources = new Map(); // what each open path streams from
  #originals = new Map(); // the file each open path was imported from, where it can be read again
  #sourceBytes = new Map(); // the size of the file opened, where the page said, for each open path
  #imports = new Map(); // token to its stream's state
  #nextSource = 1;
  #stage = 0;
  // How the last file read arrived: { bytes, pieces, largest, firstMs, ms }, the times from
  // asking for it. A file whose length WebKit knows can come in one piece, all at the end.
  lastRead = null;

  constructor(canvas, handlers, phone) {
    this.#canvas = canvas;
    this.#handlers = handlers;
    this.phone = phone;
  }

  async #load() {
    const phone = this.phone;
    const module = await createGeometryView();
    this.#module = module;
    const ready = new Promise((resolve, reject) => {
      module.geoHost = {
        ready: () => resolve(),
        failed: (message) => reject(new Error(message)),
        runFrames: (running) => this.#handlers.framesRunning?.(running),
        // WebAssembly hands unsigned values over as signed ones.
        // A throw here would unwind through the engine, so the page's errors stop at this edge.
        event: (kind, document, node, done, total, message) => {
          try {
            if (kind === Events.Answer) {
              this.#answered(done >>> 0, message);
              return;
            }
            if (kind === Events.Drawing && done >>> 0 !== 0) {
              const resolve = this.#drawings.get(done >>> 0);
              this.#drawings.delete(done >>> 0);
              resolve?.(message);
              return;
            }
            this.#handlers.event?.(kind >>> 0, document >>> 0, node >>> 0, done >>> 0, total >>> 0, message);
          } catch (error) {
            reportError(error);
          }
        },
        startImport: (token, path) => this.#startImport(token, path),
        cancelImport: (token) => this.#imports.get(token)?.cancel(),
        // An annotation layer's meshes, to pack as an import packs a file: the page answers
        // through the stream, later, never at once.
        packMeshes: (token, pointer, size) => {
          this.#packMeshes(token, this.#module.HEAPU8.slice(pointer, pointer + size));
        },
        // Finer geometry for some of a document's definitions, from the file it was imported
        // from: the page answers through refineSegment and finishRefinement, later, never at once.
        startRefinement: (token, path, level, definitions) => {
          const name = path.slice(path.indexOf("/") + 1);
          const refine = this.#handlers.refine;
          if (refine) {
            refine(token, name, level, Array.from(definitions));
          } else {
            setTimeout(() => this.finishRefinement(token, false));
          }
        },
        cancelRefinement: () => this.#handlers.cancelRefinement?.(),
        // An open file's cache file again, for the face records an annotation layer names, which
        // the GPU alone keeps here: answered through geo_web_faces_*, later, never at once.
        readFaces: (read, path) => { this.#readFaces(read, path); },
        // A few bytes of an open file, or of its cache file: a triangle's number, or its corners.
        readBytes: (read, path, source, offset, length) => {
          this.#readBytes(read, path, source, offset, length);
        },
        snapshot: (pointer, width, height, bgra) => this.#snapshotArrived(pointer, width, height, bgra),
        loadLabelAtlas: () => { this.#loadLabelAtlas(); },
      };
    });
    const { width, height, scale } = this.#size();
    if (!this.#canvas.id) this.#canvas.id = "viewport";
    const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
    this.#withString(`#${this.#canvas.id}`, (selector) => module._geo_web_start(
        selector, width, height, scale, (reduceMotion ? 1 : 0) | (phone ? 2 : 0)));
    await ready;
    this.#stage = module._geo_web_staging(kStage);
    await this.#drawAtlas();
  }

  // ---- Sizes and input ---------------------------------------------------------------------

  #size() {
    const scale = this.scale;
    const rect = this.#canvas.getBoundingClientRect();
    const width = Math.max(1, Math.round(rect.width * scale));
    const height = Math.max(1, Math.round(rect.height * scale));
    this.#canvas.width = width;
    this.#canvas.height = height;
    return { width, height, scale };
  }

  // Pixels per CSS pixel. Phones draw at 2 at most: the third costs more than it shows.
  get scale() {
    return this.phone ? Math.min(devicePixelRatio, 2) : devicePixelRatio;
  }

  resize() {
    const { width, height, scale } = this.#size();
    this.#module._geo_web_resize(width, height, scale);
  }

  setInsets(left, top, right, bottom) {
    this.#module._geo_web_set_insets(left, top, right, bottom);
  }

  /** Whether the view cube and scale bar are drawn. */
  setOverlayShown(shown) {
    this.#module._geo_web_set_overlay_shown(shown ? 1 : 0);
  }

  pointer(kind, button, x, y, delta = 0, modifiers = 0, timestamp = performance.now() / 1000) {
    this.#module._geo_web_pointer(kind, button, x, y, delta, modifiers, timestamp);
  }

  perform(action) { this.#module._geo_web_perform(action); }
  setSelectionMode(mode) { this.#module._geo_web_set_selection_mode(mode); }
  setTool(tool) { this.#module._geo_web_set_tool(tool); }
  setLook({ style, colorMode, ghostStyle, castShadow, grain, wobble }) {
    this.#module._geo_web_set_look(style, colorMode, ghostStyle, castShadow ? 1 : 0, grain, wobble);
  }
  /** Inks each triangle's sides, or stops: how the surfaces are tessellated. */
  setTriangles(shown) { this.#module._geo_web_set_triangles(shown ? 1 : 0); }
  // The cache file version this engine reads.
  get cacheVersion() { return this.#module._geo_web_cache_version(); }
  /** How the gallery's pictures are drawn: part of a kept picture's key. */
  get pictureDrawing() { return this.#module._geo_web_picture_drawing(); }
  /** The release, as the Mac app gives it. */
  get version() { return this.#module.UTF8ToString(this.#module._geo_web_version()); }
  /** How to cite GeometryView: "text", a line in APA's style, or "bibtex", an entry. */
  citation(format) {
    return this.#module.UTF8ToString(this.#module._geo_web_citation(format === "bibtex" ? 1 : 0));
  }
  /**
   * A PNG's bytes, tagged with what made it: GeometryView and its version, and how to cite it, as
   * PNG text that image viewers show. The bytes as they were if they are not a PNG.
   */
  tagPicture(png) {
    const m = this.#module;
    const input = m._malloc(png.length);
    const size = m._malloc(4);
    m.HEAPU8.set(png, input);
    const output = m._geo_web_tag_picture(input, png.length, size);
    const length = new Uint32Array(m.HEAPU8.buffer, size, 1)[0];
    m._free(input);
    m._free(size);
    if (!output) return png;
    const tagged = m.HEAPU8.slice(output, output + length);
    m._free(output);
    return tagged;
  }

  // The look every app starts with, as setLook takes it: the engine's, so all agree.
  defaultLook() {
    const m = this.#module;
    const out = m._malloc(6 * 8);
    m._geo_web_default_look(out);
    const v = new Float64Array(m.HEAPU8.buffer, out, 6).slice();
    m._free(out);
    return { style: v[0], colorMode: v[1], ghostStyle: v[2], castShadow: v[3] !== 0, grain: v[4], wobble: v[5] };
  }
  // `cuts` is three { enabled, position, flip }.
  setSection(cuts) {
    let bits = 0;
    cuts.forEach((cut, axis) => {
      if (cut.enabled) bits |= 1 << axis;
      if (cut.flip) bits |= 16 << axis;
    });
    this.#module._geo_web_set_section(bits, cuts[0].position, cuts[1].position, cuts[2].position);
  }
  // The section as up to six planes in millimetres, each { point: [x, y, z], normal: [x, y, z] },
  // the normal pointing to the side cut away. They replace the axis cuts until setSection.
  setSectionPlanes(planes) {
    const m = this.#module;
    const count = Math.min(planes.length, 6);
    const pointer = m._malloc(Math.max(count, 1) * 48);
    const values = new Float64Array(m.HEAPU8.buffer, pointer, count * 6);
    for (let p = 0; p < count; ++p) values.set([...planes[p].point, ...planes[p].normal], p * 6);
    m._geo_web_set_section_planes(pointer, count);
    m._free(pointer);
  }
  selectNode(document, node, extend) { this.#module._geo_web_select_node(document, node, extend ? 1 : 0); }
  hoverNode(document, node) { this.#module._geo_web_hover_node(document, node); }
  nodeAction(document, node, action) { this.#module._geo_web_node_action(document, node, action); }
  requestFrame() { this.#module._geo_web_request_frame(); }
  /** The gallery covers the canvas: no frames until uncovered. */
  setCovered(covered) { this.#module._geo_web_set_covered(covered ? 1 : 0); }
  /** The engine's module, for the gallery's layout core, which lives in it too. */
  get module() { return this.#module; }
  // ---- For programs that drive the viewer (Docs/api/protocol-1.md) ----

  #asks = new Map(); // ask number to its promise's resolve
  #nextAsk = 1;

  #answered(ask, message) {
    const resolve = this.#asks.get(ask);
    this.#asks.delete(ask);
    resolve?.(JSON.parse(message));
  }

  /**
   * Asks the engine a question (Questions), at (x, y) in points for a pick, or with x the most
   * entries for the selection: a promise of its answer, as engine.h gives each.
   */
  ask(question, x = 0, y = 0) {
    const ask = this.#nextAsk++;
    const answer = new Promise((resolve) => this.#asks.set(ask, resolve));
    this.#module._geo_web_ask(ask, question, x, y);
    return answer;
  }

  /**
   * A geometry query (ADR 0023, X10; Docs/api/protocol-2.md, "Scene"): scene.box, scene.faces,
   * scene.mesh, scene.distance or scene.at with its params. A promise of its result, or of
   * { error: { code, message } }; what it needs of the cache file is read first.
   */
  query(method, params = {}) {
    const ask = this.#nextAsk++;
    const answer = new Promise((resolve) => this.#asks.set(ask, resolve));
    const m = this.#module;
    const bytes = new TextEncoder().encode(JSON.stringify(params));
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    this.#withString(method, (name) => m._geo_web_query(ask, name, pointer, bytes.length));
    m._free(pointer);
    return answer;
  }

  /** The reports made as things happen (Reports bits): none, as at first, makes none. */
  setReports(reports) { this.#module._geo_web_set_reports(reports); }

  /**
   * Moves the camera: any of { eye, target, up: [x, y, z], height, fov, projection: "orthographic"
   * or "perspective" }, in millimetres and degrees; the rest stay. Flies there if `fly`.
   */
  setCamera(camera, fly = false) {
    const m = this.#module;
    let fields = 0;
    for (const [name, bit] of Object.entries(kCameraFields)) if (camera[name] !== undefined) fields |= bit;
    const pointer = m._malloc(11 * 8);
    const values = new Float64Array(m.HEAPU8.buffer, pointer, 11);
    values.set([...(camera.eye ?? [0, 0, 0]), ...(camera.target ?? [0, 0, 0]), ...(camera.up ?? [0, 0, 0]),
                camera.height ?? 0, camera.fov ?? 0]);
    m._geo_web_set_camera(pointer, camera.projection === "perspective" ? 1 : 0, fields, fly ? 1 : 0);
    m._free(pointer);
  }

  /** Frames a box { min, max } in millimetres in the clear area, from `from` if given. */
  // With `turn`, the view turns about the box from then on, and cameraBack goes back to the view
  // the first such framing left.
  frameBox(box, from, fly = false, turn = false) {
    const m = this.#module;
    const pointer = m._malloc(9 * 8);
    new Float64Array(m.HEAPU8.buffer, pointer, 9).set([...box.min, ...box.max, ...(from ?? [0, 0, 0])]);
    m._geo_web_frame_box(pointer, from ? 1 : 0, fly ? 1 : 0, turn ? 1 : 0);
    m._free(pointer);
  }

  // Back to the view the first framing with `turn` left, turning about everything shown again.
  cameraBack(fly = true) { this.#module._geo_web_camera_back(fly ? 1 : 0); }

  // A session's say in what the view shows (engine.h, geo_engine_present): views.set, views.clear,
  // draw.focus or draw.hover with its params, or "clear" for all of `owner`'s.
  present(owner, method, params = {}) {
    const bytes = new TextEncoder().encode(JSON.stringify(params));
    const m = this.#module;
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    this.#withString(owner, (o) => this.#withString(method, (w) => m._geo_web_present(o, w, pointer, bytes.length)));
    m._free(pointer);
  }

  // Looks at what is shown from a direction, in degrees around Z and above the XY plane.
  setView(azimuth, elevation, perspective) {
    this.#module._geo_web_set_view(azimuth, elevation, perspective ? 1 : 0);
  }

  // The latest GPU error the engine saw, for diagnosing.
  lastError() { return this.#module.UTF8ToString(this.#module._geo_web_last_error()); }

  // The scene's bounds and face count.
  sceneInfo() {
    const m = this.#module;
    const out = m._malloc(8 * 8);
    m._geo_web_scene_info(out);
    const v = new Float64Array(m.HEAPU8.buffer, out, 8).slice();
    m._free(out);
    return { min: [v[0], v[1], v[2]], max: [v[3], v[4], v[5]], faces: v[6], triangles: v[7] };
  }

  // ---- Files -------------------------------------------------------------------------------

  // Opens a cache file from a URL or a File, replacing what is open or added to it. `name` is
  // what the interface calls it. `original`, a File or a URL, is the file it was imported from,
  // for reading single triangles' corners from in triangle mode: one on disk, or one a URL serves
  // in ranges, never bytes held in memory for it. `bytes` is the size of the file the person
  // opened, which describe gives: the cache file's own if it isn't given, null if not known.
  open(source, name, { add = false, original = null, bytes } = {}) {
    const path = `${this.#nextSource++}/${name}`;
    this.#sources.set(path, source);
    if (original) this.#originals.set(path, original);
    if (bytes !== undefined) this.#sourceBytes.set(path, bytes);
    this.#withString(path, (pointer) => this.#module._geo_web_open(pointer, add ? 1 : 0));
  }

  // Opens a document whose segments the page will hand over as an importer writes them, so the
  // model shows while it imports. `bytes` is the size of the file imported. Resolves to the
  // import's token.
  openImport(name, { add = false, bytes = null } = {}) {
    return new Promise((resolve) => {
      const path = `${this.#nextSource++}/${name}`;
      this.#sources.set(path, { importing: resolve, bytes });
      this.#withString(path, (pointer) => this.#module._geo_web_open(pointer, add ? 1 : 0));
    });
  }

  // Tells the engine what the page knows of the file opened for `token`: its size, or null, and
  // its contents' hash as 32 hex digits, or null to take the cache file's header's.
  #source(token, bytes, hash = null) {
    const m = this.#module;
    const digits = typeof hash === "string" && /^[0-9a-f]{32}$/.test(hash) ? hash : null;
    const pointer = digits ? m._malloc(16) : 0;
    if (digits) for (let i = 0; i < 16; i++) m.HEAPU8[pointer + i] = parseInt(digits.slice(2 * i, 2 * i + 2), 16);
    m._geo_web_source(token, Number.isFinite(bytes) && bytes >= 0 ? bytes : -1, pointer);
    if (pointer) m._free(pointer);
  }

  // Closes everything open, stopping its imports, and draws the empty view.
  close() {
    this.#module._geo_web_close();
  }

  // Shows an annotation layer, a geometryview.annotations/1 document as text, on the open file it
  // names, else the first; one with the same id is replaced. Its report comes as an Annotations
  // event, whose message is the report as JSON.
  setAnnotations(text) {
    const m = this.#module;
    const bytes = new TextEncoder().encode(text);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    m._geo_web_set_annotations(pointer, bytes.length);
    m._free(pointer);
  }

  // Takes away the annotation layer `id`, or every layer if none is given.
  clearAnnotations(id = "") {
    this.#withString(id, (pointer) => this.#module._geo_web_clear_annotations(pointer));
  }

  #drawings = new Map(); // request number to its report's resolve: drawings' and appearances'
  #nextDrawing = 1;

  // Sends an owner's document, as text, through `call`, and resolves with its report.
  #owned(call, owner, text) {
    const request = this.#nextDrawing;
    this.#nextDrawing = (this.#nextDrawing + 1) >>> 0 || 1;
    const report = new Promise((resolve) => this.#drawings.set(request, resolve));
    const m = this.#module;
    const bytes = new TextEncoder().encode(text);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    this.#withString(owner, (o) => call(o, request, pointer, bytes.length));
    m._free(pointer);
    return report.then((message) => JSON.parse(message));
  }

  // A style from an extension (Docs/api/style-1.schema.json), read: its name, base and what the
  // chrome needs of it (onDark, castsShadow, usesColour, grain, wobble), or { error }.
  readStyle(text) {
    return this.#styleCall((p, n) => this.#module._geo_web_read_style(p, n), text);
  }

  // Draws in a style from an extension, in place of the look's own, or the look's own again with
  // none. Answers as readStyle; one that can't be read leaves the style before.
  setStyleData(text = "") {
    return this.#styleCall((p, n) => this.#module._geo_web_set_style_data(p, n), text);
  }

  #styleCall(call, text) {
    const m = this.#module;
    const bytes = new TextEncoder().encode(text);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    const answer = JSON.parse(m.UTF8ToString(call(pointer, bytes.length)));
    m._free(pointer);
    return answer;
  }

  // Shows an extension's drawing (Docs/api/protocol-2.md, "Drawing"): draw.set's params, as text,
  // `owner`'s, in place of its drawing with the same id. Resolves with its report.
  setDrawing(owner, text) {
    return this.#owned((...args) => this.#module._geo_web_set_drawing(...args), owner, text);
  }

  // Shows an extension's appearance (Docs/api/protocol-2.md, "Appearance"): appearance.set's
  // params, as text, `owner`'s, in place of its own with the same id. Resolves with its report.
  setAppearance(owner, text) {
    return this.#owned((...args) => this.#module._geo_web_set_appearance(...args), owner, text);
  }

  // Which hook points programs answer, as Hooks bits: each is asked with a HookAsk event.
  setHooks(hooks) { this.#module._geo_web_set_hooks(hooks); }

  // Whom each hook point is asked of, by what is under the pointer: JSON, a list of {owner, points,
  // scope, faces, targets} (engine.h, geo_engine_set_hook_scopes).
  setHookScopes(json) {
    const m = this.#module;
    const bytes = new TextEncoder().encode(json);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    m._geo_web_set_hook_scopes(pointer, bytes.length);
    m._free(pointer);
  }

  // `owner`'s answer, as text, to the hook ask `ask` (Docs/api/protocol-2.md, "Hooks").
  answerHook(owner, ask, text) {
    const m = this.#module;
    const bytes = new TextEncoder().encode(text);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    this.#withString(owner, (o) => m._geo_web_answer_hook(o, ask, pointer, bytes.length));
    m._free(pointer);
  }

  // Takes away `owner`'s appearance `id`, or all of its own if none is given.
  clearAppearances(owner, id = "") {
    this.#withString(owner, (o) => this.#withString(id, (i) => this.#module._geo_web_clear_appearances(o, i)));
  }

  // Takes away `owner`'s drawing `id`, or all of its drawings if none is given.
  clearDrawings(owner, id = "") {
    this.#withString(owner, (o) => this.#withString(id, (i) => this.#module._geo_web_clear_drawings(o, i)));
  }

  // Focuses item `item` of layer `layer`: framed, cut, and shown over the rest in the context. No
  // item leaves the focus. A FocusChanged event follows, its message {layer, item} as JSON, or
  // empty when the focus is left.
  focus(layer, item = "") {
    this.#withString(layer, (l) => this.#withString(item, (i) => this.#module._geo_web_focus(l, i)));
  }

  // The item whose list row is under the pointer, shown as its focus would while nothing is
  // focused; no item for none. A HoverChanged event follows, its message {layer, item} as JSON.
  hoverItem(layer = "", item = "") {
    this.#withString(layer, (l) => this.#withString(item, (i) => this.#module._geo_web_hover_item(l, i)));
  }

  // Focuses the next annotation item (1) or the one before (-1).
  focusStep(step) {
    this.#module._geo_web_focus_step(step);
  }

  // Frames the focused item's place `place`, from 1: one it gives, else a placement of a part it
  // names; 0 the whole item. A FocusChanged event follows, with {place, places, title?}.
  focusPlace(place) {
    this.#module._geo_web_focus_place(place);
  }

  // The detail card's content width, and what the card covers while an item is focused, in points:
  // the focused item is framed and labelled clear of it. Its content comes with DetailChanged.
  setDetail(width, { left = 0, top = 0, right = 0, bottom = 0 } = {}) {
    this.#module._geo_web_set_detail(width, left, top, right, bottom);
  }

  // Folds the detail card to its head, or opens it whole: kept as the focus moves from item to
  // item. A DetailChanged event follows, with the card laid out again.
  setDetailFolded(folded) {
    this.#module._geo_web_set_detail_folded(folded ? 1 : 0);
  }

  // The focused item's detail card as last laid out: { items, height, text(item) }, the items a
  // display list's (display-list.js); null while nothing is focused.
  // The focused item's facts as the detail card's Copy gives them: a line each, tab-separated.
  detailFacts() {
    return this.#module.UTF8ToString(this.#module._geo_web_detail_facts());
  }

  detail() {
    const m = this.#module;
    const out = m._malloc(5 * 4);
    try {
      const shown = m._geo_web_detail(out, out + 4 * 4) !== 0;
      const words = new Uint32Array(m.HEAPU8.buffer, out, 4);
      const [base, count, textBase, textLength] = words;
      const height = new Float32Array(m.HEAPU8.buffer, out + 16, 1)[0];
      if (!shown) return null;
      const items = readItems(m.HEAPU8, base, count);
      const bytes = m.HEAPU8.slice(textBase, textBase + textLength);
      const decoder = new TextDecoder();
      return { items, height, text: (item) => decoder.decode(bytes.subarray(item.text, item.text + item.textLength)) };
    } finally {
      m._free(out);
    }
  }

  // What programs declare for the person to use: every connected program's commands and panels,
  // as JSON (engine.h, geo_engine_set_programs). A Programs event says which keys were granted.
  setPrograms(json) {
    const m = this.#module;
    const bytes = new TextEncoder().encode(json);
    const pointer = m._malloc(Math.max(bytes.length, 1));
    m.HEAPU8.set(bytes, pointer);
    m._geo_web_set_programs(pointer, bytes.length);
    m._free(pointer);
  }

  // The page's own keys, as "f shift+f h", which no program's command may take.
  setTakenKeys(keys) {
    this.#withString(keys, (pointer) => this.#module._geo_web_set_taken_keys(pointer));
  }

  // The Programs view's content width in points; its content comes with ProgramsChanged.
  setProgramsWidth(width) {
    this.#module._geo_web_set_programs_width(width);
  }

  // The Programs view as last laid out, as `detail` gives the detail card; null while no program
  // declares anything.
  programs() {
    const m = this.#module;
    const out = m._malloc(5 * 4);
    try {
      const shown = m._geo_web_programs(out, out + 4 * 4) !== 0;
      const [base, count, textBase, textLength] = new Uint32Array(m.HEAPU8.buffer, out, 4);
      const height = new Float32Array(m.HEAPU8.buffer, out + 16, 1)[0];
      if (!shown) return null;
      const items = readItems(m.HEAPU8, base, count);
      const bytes = m.HEAPU8.slice(textBase, textBase + textLength);
      const decoder = new TextDecoder();
      return { items, height, text: (item) => decoder.decode(bytes.subarray(item.text, item.text + item.textLength)) };
    } finally {
      m._free(out);
    }
  }

  // The person used a program's control: an item's target, of kind Targets.Program (gallery-core.js).
  useProgram(target) {
    this.#module._geo_web_use_program(target >>> 0);
  }

  // A key none of the page's own took, as "m" or "shift+m": true if a program's command has it.
  programKey(key) {
    let taken = false;
    this.#withString(key, (pointer) => { taken = this.#module._geo_web_program_key(pointer) !== 0; });
    return taken;
  }

  // Shows or hides the annotation layer `id`; an AnnotationLayers event lists them again.
  showAnnotations(id, shown) {
    this.#withString(id, (pointer) => this.#module._geo_web_show_annotations(pointer, shown ? 1 : 0));
  }

  // The colour style `style` marks annotation tone `tone` with (0 critical, through 5 reference),
  // as a CSS colour.
  toneSwatch(style, tone) {
    const color = this.#module._geo_web_tone_swatch(style, tone) >>> 0;
    return `rgb(${color & 255}, ${(color >>> 8) & 255}, ${(color >>> 16) & 255})`;
  }

  // Lands the camera's flight at once, for a picture of where it was going.
  settleCamera() {
    this.#module._geo_web_settle_camera();
  }

  // How a focused item shows what it doesn't name: "quiet", "glass" or "hidden".
  setFocusContext(context) {
    this.#module._geo_web_set_focus_context(Math.max(0, ["quiet", "glass", "hidden"].indexOf(context)));
  }

  // One whole segment, for the import of `token`, and where it is in the cache file kept, if it
  // is kept. False if the engine refused it or the import was cancelled.
  importSegment(token, bytes, offset = -1) {
    const m = this.#module;
    const pointer = m._malloc(bytes.length);
    m.HEAPU8.set(bytes, pointer);
    const taken = m._geo_web_import_segment(token, pointer, bytes.length, offset ?? -1);
    m._free(pointer);
    return taken > 0;
  }

  // One whole segment of the refinement of `token`'s document. False if the engine refused it or
  // the refinement was cancelled.
  refineSegment(token, bytes) {
    const m = this.#module;
    const pointer = m._malloc(bytes.length);
    m.HEAPU8.set(bytes, pointer);
    const taken = m._geo_web_refine_segment(token, pointer, bytes.length);
    m._free(pointer);
    return taken > 0;
  }

  // Ends the refinement of `token`'s document: every segment handed over if `ok`.
  finishRefinement(token, ok) {
    this.#module._geo_web_refine_end(token, ok ? 1 : 0);
  }

  // Where the import of `token` kept its cache file, to read again: `kept` resolves to it, as a
  // Blob, or to null.
  keepImported(token, kept) {
    for (const source of this.#sources.values()) {
      if (source?.importing && source.token === token) source.kept = kept;
    }
  }

  // Streams the cache file of the open file at `path` again, for its face records: the file or URL
  // it opened from, or for an import the cache file kept for it.
  async #readFaces(read, path) {
    const module = this.#module;
    let ok = false;
    try {
      await null; // never within the engine's call
      let source = this.#sources.get(path);
      if (source?.importing) source = await source.kept?.();
      let body = null, size = 0;
      if (typeof source === "string") {
        const response = await fetch(source);
        if (!response.ok) throw new Error(`${response.status}`);
        body = response.body;
        size = Number(response.headers.get("content-length") ?? response.headers.get("geometryview-size") ?? 0);
      } else if (source instanceof Blob) {
        body = source.stream();
        size = source.size;
      }
      if (body) {
        if (size > 0) module._geo_web_faces_size(read, size);
        const reader = body.getReader();
        ok = true;
        reading: for (;;) {
          const { done, value } = await reader.read();
          if (done) break;
          for (let at = 0; at < value.length; at += kStage) {
            const piece = value.subarray(at, Math.min(value.length, at + kStage));
            module.HEAPU8.set(piece, this.#stage);
            if (module._geo_web_faces_chunk(read, this.#stage, piece.length) <= 0) {
              reader.cancel();
              ok = false;
              break reading;
            }
          }
        }
      }
    } catch {
      ok = false;
    }
    module._geo_web_faces_end(read, ok ? 1 : 0);
  }

  // Reads `length` bytes at `offset` of the open file at `path`, `source` itself or else its cache
  // file, answering through geo_web_bytes_read, never within the engine's call. A URL is read in
  // a range: a server that sends the whole file instead is not read.
  async #readBytes(read, path, source, offset, length) {
    const module = this.#module;
    let bytes = null;
    try {
      await null;
      let from = source ? this.#originals.get(path) : this.#sources.get(path);
      if (from?.importing) from = await from.kept?.();
      if (typeof from === "string") {
        const response = await fetch(from, { headers: { Range: `bytes=${offset}-${offset + length - 1}` } });
        if (response.status === 206) bytes = new Uint8Array(await response.arrayBuffer());
        else response.body?.cancel();
      } else if (from instanceof Blob) {
        bytes = new Uint8Array(await from.slice(offset, offset + length).arrayBuffer());
      }
    } catch {
      bytes = null;
    }
    if (bytes?.length !== length) {
      module._geo_web_bytes_read(read, 0, -1);
      return;
    }
    const pointer = module._malloc(Math.max(length, 1));
    module.HEAPU8.set(bytes, pointer);
    module._geo_web_bytes_read(read, pointer, length);
    module._free(pointer);
  }

  // Ends the import of `token`: every segment handed over, or failed, as `message` says.
  finishImport(token, message = null, hash = null) {
    const source = [...this.#sources.values()].find((each) => each?.importing && each.token === token);
    if (message === null) this.#source(token, source?.bytes ?? null, hash);
    if (message === null) this.#module._geo_web_import_end(token, 0);
    else this.#withString(message, (pointer) => this.#module._geo_web_import_end(token, pointer));
  }

  // Packs an annotation layer's meshes with the page's packMeshes handler, which gives the cache
  // file's bytes, and streams them in for `token`.
  async #packMeshes(token, request) {
    const module = this.#module;
    const pack = this.#handlers.packMeshes;
    let cancelled = false;
    const job = pack ? pack(request) : null;
    this.#imports.set(token, { cancel: () => { cancelled = true; job?.cancel(); } });
    try {
      if (!job) throw new Error("This page can't pack meshes.");
      const blob = await job.done;
      if (cancelled) return;
      module._geo_web_stream_size(token, blob.length);
      for (let at = 0; at < blob.length; at += kStage) {
        const piece = blob.subarray(at, Math.min(blob.length, at + kStage));
        module.HEAPU8.set(piece, this.#stage);
        if (module._geo_web_stream_chunk(token, this.#stage, piece.length) <= 0) return;
      }
      module._geo_web_stream_end(token, 0);
    } catch (error) {
      if (!cancelled) {
        this.#withString(`The meshes could not be packed: ${error.message}`,
                         (message) => module._geo_web_stream_end(token, message));
      }
    } finally {
      this.#imports.delete(token);
    }
  }

  async #startImport(token, path) {
    const source = this.#sources.get(path);
    if (source?.importing) {
      source.token = token;
      source.importing(token);
      return;
    }
    const module = this.#module;
    let cancelled = false;
    let reader = null;
    this.#imports.set(token, { cancel: () => { cancelled = true; reader?.cancel(); } });
    const asked = performance.now();
    const read = { bytes: 0, pieces: 0, largest: 0, firstMs: null, ms: null };
    try {
      let body = source, size = 0;
      if (typeof source === "string") {
        const response = await fetch(source);
        body = response.body;
        // The launcher and the iPhone shell send files chunked, which WebKit streams, with their
        // size apart.
        const length = response.headers.get("content-length") ?? response.headers.get("geometryview-size");
        size = Number(length ?? 0);
      } else if (source instanceof Blob) {
        body = source.stream();
        size = source.size;
      }
      // The file's real size bounds what its header may ask to be placed.
      if (size > 0) module._geo_web_stream_size(token, size);
      // The file opened: this one, unless the page said it opened another, whose cache this is.
      this.#source(token, this.#sourceBytes.has(path) ? this.#sourceBytes.get(path) : size > 0 ? size : null);
      reader = body.getReader();
      for (;;) {
        const { done, value } = await reader.read();
        if (cancelled) return;
        if (done) break;
        read.firstMs ??= performance.now() - asked;
        read.pieces += 1;
        read.bytes += value.length;
        read.largest = Math.max(read.largest, value.length);
        for (let at = 0; at < value.length; at += kStage) {
          const piece = value.subarray(at, Math.min(value.length, at + kStage));
          module.HEAPU8.set(piece, this.#stage);
          if (module._geo_web_stream_chunk(token, this.#stage, piece.length) <= 0) {
            reader.cancel();
            return;
          }
        }
      }
      read.ms = performance.now() - asked;
      this.lastRead = read;
      module._geo_web_stream_end(token, 0);
    } catch (error) {
      if (!cancelled) {
        this.#withString(`The file could not be read: ${error.message}`,
                         (message) => module._geo_web_stream_end(token, message));
      }
    } finally {
      this.#imports.delete(token);
    }
  }

  // The view as drawn, with all its samples, and the view cube and scale bar unless `overlay` is
  // false: { width, height, pixels } with pixels as RGBA, or null if nothing is open.
  snapshot({ overlay = true } = {}) {
    return new Promise((resolve) => {
      this.#snapshots.push({ resolve, overlay });
      if (this.#snapshots.length === 1) this.#module._geo_web_snapshot(overlay ? 1 : 0);
    });
  }

  #snapshots = [];

  #snapshotArrived(pointer, width, height, bgra) {
    const { resolve } = this.#snapshots.shift() ?? {};
    let image = null;
    if (pointer !== 0 && width > 0) {
      const pixels = this.#module.HEAPU8.slice(pointer, pointer + width * height * 4);
      if (bgra) {
        for (let p = 0; p < pixels.length; p += 4) {
          const b = pixels[p];
          pixels[p] = pixels[p + 2];
          pixels[p + 2] = b;
        }
      }
      image = { width, height, pixels };
    }
    resolve?.(image);
    if (this.#snapshots.length > 0) this.#module._geo_web_snapshot(this.#snapshots[0].overlay ? 1 : 0);
  }

  // ---- What the engine publishes -----------------------------------------------------------

  // A document's tree: rows of { parent, end, firstOccurrence, occurrenceEnd, name, kind,
  // sourceId }. sourceId is the file's id for what placed the row, or 0 (see GeoNode).
  model(document) {
    const m = this.#module;
    const count = m._geo_web_model_node_count(document);
    if (count === 0) return null;
    const words = new Uint32Array(m.HEAPU8.buffer, m._geo_web_model_nodes(document), count * 8);
    const strings = new Uint8Array(m.HEAPU8.buffer, m._geo_web_model_strings(document),
                                   m._geo_web_model_strings_size(document));
    const decoder = new TextDecoder();
    const nodes = new Array(count);
    for (let n = 0; n < count; ++n) {
      const w = n * 8;
      nodes[n] = {
        parent: words[w] === 0xFFFFFFFF ? -1 : words[w],
        end: words[w + 1],
        firstOccurrence: words[w + 2],
        occurrenceEnd: words[w + 3],
        name: decoder.decode(strings.subarray(words[w + 4], words[w + 4] + words[w + 5])),
        kind: words[w + 6],
        sourceId: words[w + 7],
      };
    }
    return nodes;
  }

  // Whether the model keeps the file's own ids: for its nodes, and for its faces.
  modelIds(document) {
    const flags = this.#module._geo_web_model_flags(document);
    return { nodes: (flags & 1) !== 0, faces: (flags & 2) !== 0 };
  }

  // One NodeVisibility per row: 0 shown, 1 hidden, 2 ghosted, 3 mixed.
  nodeStates(document) {
    const m = this.#module;
    const count = m._geo_web_node_state_count(document);
    return count === 0 ? new Uint8Array(0)
                       : new Uint8Array(m.HEAPU8.buffer, m._geo_web_node_states(document), count).slice();
  }

  // Each occurrence's swatch, RGBA8 with red in the low byte, in global order, and each
  // document's first occurrence.
  swatches() {
    const m = this.#module;
    const at = (pointer, count) => count === 0 ? new Uint32Array(0)
                                               : new Uint32Array(m.HEAPU8.buffer, pointer, count).slice();
    return { colors: at(m._geo_web_swatches(), m._geo_web_swatch_count()),
             bases: at(m._geo_web_swatch_bases(), m._geo_web_swatch_base_count()) };
  }

  summary() {
    const m = this.#module;
    const out = m._malloc(9 * 4);
    m._geo_web_summary(out);
    const v = new Uint32Array(m.HEAPU8.buffer, out, 9).slice();
    m._free(out);
    return { occurrences: v[0], faces: v[1], document: v[2], node: v[3] === 0xFFFFFFFF ? -1 : v[3],
             mode: v[4], selected: v[5], hidden: v[6], triangles: v[7], meshes: v[8] !== 0 };
  }

  // Triangle mode's selected triangle at `index`, in the order clicked, or null: its document and
  // body row, its facet's number in the file from 0 (or -1), whether the corners are the file's
  // own, the corners placed as shown, the unit normal from their order, and the area.
  triangle(index) {
    return this.#triangle(index);
  }

  // The triangle under the pointer in triangle mode, as `triangle` gives it, or null.
  hoveredTriangle() {
    return this.#triangle(kHoveredTriangle);
  }

  #triangle(index) {
    const m = this.#module;
    const out = m._malloc(17 * 8);
    const found = m._geo_web_triangle(index >>> 0, out) !== 0;
    const v = new Float64Array(m.HEAPU8.buffer, out, 17).slice();
    m._free(out);
    if (!found) return null;
    return { document: v[0], node: v[1], number: v[2], exact: v[3] !== 0,
             corners: [[v[4], v[5], v[6]], [v[7], v[8], v[9]], [v[10], v[11], v[12]]],
             normal: [v[13], v[14], v[15]], area: v[16] };
  }

  stats() {
    const m = this.#module;
    const out = m._malloc(9 * 8);
    m._geo_web_stats(out);
    const v = new Float64Array(m.HEAPU8.buffer, out, 9).slice();
    m._free(out);
    return { frames: v[0], settledFrames: v[1], gpuMs: v[2], bufferMB: v[3], targetMB: v[4],
             triangles: v[5], edgeSegments: v[6], looping: v[7] !== 0, loopCause: kLoopCauses[v[7]],
             hovered: v[8], heapMB: m.HEAPU8.length / 1048576 };
  }

  // ---- The overlay's text ------------------------------------------------------------------

  // The view cube's labels and the scale bar's glyphs, drawn as the Mac draws them with Core
  // Text: IBM Plex Mono SemiBold, white on black, each centred on its cap height in its cell.
  async #drawAtlas() {
    const family = "GeometryView Plex Mono";
    try {
      const face = new FontFace(family, `url(${new URL("./fonts/IBMPlexMono-SemiBold.ttf", import.meta.url)})`,
                                { weight: "600" });
      document.fonts.add(await face.load());
    } catch {
      // The browser's own monospace stands in.
    }
    const canvas = new OffscreenCanvas(kAtlasWidth, kAtlasHeight);
    const context = canvas.getContext("2d", { willReadFrequently: true });
    context.fillStyle = "#000";
    context.fillRect(0, 0, kAtlasWidth, kAtlasHeight);
    context.fillStyle = "#fff";
    context.textBaseline = "alphabetic";
    const draw = (text, size, left, width, top, height) => {
      context.font = `600 ${size}px "${family}", Menlo, monospace`;
      const capHeight = context.measureText("H").actualBoundingBoxAscent;
      const x = left + (width - context.measureText(text).width) / 2;
      context.fillText(text, x, top + (height + capHeight) / 2);
    };
    ["FRONT", "BACK", "LEFT", "RIGHT", "TOP", "BOTTOM"].forEach((label, face) => {
      draw(label, 23, 0, kLabelWidth, face * kLabelHeight, kLabelHeight);
    });
    // The glyph strip, drawn for a 2x display: 11 points is 22 pixels.
    [...kAtlasGlyphs].forEach((c, cell) => {
      draw(c === "u" ? "µ" : c, 22, cell * kGlyphWidth, kGlyphWidth, 6 * kLabelHeight, kGlyphHeight);
    });
    context.font = `600 22px "${family}", Menlo, monospace`;
    const advance = context.measureText("0").width;
    const rgba = context.getImageData(0, 0, kAtlasWidth, kAtlasHeight).data;
    const m = this.#module;
    const pixels = m._malloc(kAtlasWidth * kAtlasHeight);
    const coverage = new Uint8Array(m.HEAPU8.buffer, pixels, kAtlasWidth * kAtlasHeight);
    for (let p = 0; p < coverage.length; ++p) coverage[p] = rgba[p * 4];
    m._geo_web_set_atlas(pixels, kAtlasWidth * kAtlasHeight, advance);
    m._free(pixels);
  }

  // ---- The labels' atlas -------------------------------------------------------------------

  // The labels' glyphs (Engine/render/label_atlas.png), read the first time there are labels: a
  // distance field in its grey, as stored, untouched by colour management.
  async #loadLabelAtlas() {
    try {
      const response = await fetch(new URL("./build/label-atlas.png", import.meta.url));
      if (!response.ok) throw new Error(`label-atlas.png: ${response.status}`);
      const image = await createImageBitmap(await response.blob(), {
        colorSpaceConversion: "none", premultiplyAlpha: "none",
      });
      const canvas = new OffscreenCanvas(image.width, image.height);
      const context = canvas.getContext("2d", { willReadFrequently: true });
      context.drawImage(image, 0, 0);
      const rgba = context.getImageData(0, 0, image.width, image.height).data;
      const m = this.#module;
      const size = image.width * image.height;
      const pixels = m._malloc(size);
      const field = new Uint8Array(m.HEAPU8.buffer, pixels, size);
      for (let p = 0; p < size; ++p) field[p] = rgba[p * 4];
      m._geo_web_set_label_atlas(pixels, size);
      m._free(pixels);
    } catch (error) {
      reportError(error); // labels stay undrawn
    }
  }

  // Calls `use` with `text` in the module's memory, which the engine copies if it keeps it.
  #withString(text, use) {
    const m = this.#module;
    const size = m.lengthBytesUTF8(text) + 1;
    const pointer = m._malloc(size);
    m.stringToUTF8(text, pointer, size);
    try {
      return use(pointer);
    } finally {
      m._free(pointer);
    }
  }
}
