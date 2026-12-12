// Types for the GeometryView protocol's client (index.mjs) and the documents it sends: the
// annotation layer (Docs/api/annotations-1.md), the protocol's methods and events
// (Docs/api/protocol-1.md), and commands and panels. They describe what version 1 reads; a viewer
// skips and reports what it doesn't know. Docs/EXTENDING.md is the guide.

// ---------------------------------------------------------------------------------------------
// Annotation layers: geometryview.annotations/1

/** Millimetres in the file's frame. */
export type Point = [number, number, number];

/** What kind of model a file is, by its name: .step and .stp files are "step". */
export type FileKind = "step" | "stl";

/** General levels of emphasis, never colours: GeometryView picks each style's. */
export type Tone = "critical" | "caution" | "accent" | "note" | "partner" | "reference";

/** What a shape is, which picks its line pattern: continuous, phantom, centre or measured. */
export type Role = "feature" | "limit" | "measure" | "result";

/** A STEP entity's id, as the file names it: `"#412"`. */
export type SourceId = `#${number}`;

/** A step of a path by names: a name, or a name and which of its siblings of that name. */
export type NameStep = string | [string, number];

/** What a target names: one occurrence by its path of source ids, by names, or every placement of
 * a part; with `faces`, those faces of it by their ids in the file. */
export type Target =
  | { occurrence: SourceId[]; faces?: SourceId[] }
  | { names: NameStep[]; faces?: SourceId[] }
  | { part: SourceId; faces?: SourceId[] };

export interface Emphasis {
  target: Target;
  tone: Tone;
}

export interface Box {
  min: Point;
  max: Point;
}

/** A cut: it removes the side its normal points to. */
export interface Plane {
  point: Point;
  normal: Point;
}

interface ShapeCommon {
  role?: Role;
  tone?: Tone;
  /** Drawn in this part's frame, at every placement of it, in place of the file's. */
  in?: Target;
}

export type Shape = ShapeCommon &
  (
    | { kind: "point"; at: Point }
    | { kind: "polyline"; points: Point[]; closed?: boolean }
    | { kind: "circle"; center: Point; normal: Point; radius: number }
    | { kind: "axis"; from: Point; to: Point }
    | { kind: "box"; min: Point; max: Point }
    | { kind: "mesh"; positions: number[]; triangles: number[] }
    | { kind: "dimension"; from: Point; to: Point; text?: string }
  );

export interface Item {
  /** Letters, digits and `. _ : -`, up to 64. */
  id: string;
  title: string;
  /** Shown by its pin, in the view: short. */
  label?: string;
  /** Plain text, shown in the detail card. */
  body?: string;
  tone?: Tone;
  /** Where its pin stands, if not at the middle of its shapes or what it tones. */
  anchor?: Point;
  emphasis?: Emphasis[];
  shapes?: Shape[];
  /** How a focus on it frames the view: this box, from this direction, cut by these planes;
   * (0.10) with a detail view of a small region. */
  view?: { frame?: Box; from?: Point; section?: Plane[]; detail?: Detail };
  /** Whether a focus shows what it names that the person hid. True unless false. */
  reveal?: boolean;
  /** (0.10) The places `}` and `{` step through, in this order, in place of the parts it names. */
  places?: Place[];
  /** (0.10) How much it shows until it is focused, in place of its layer's. */
  show?: Show;
  /** (0.10) The heading the Annotations list shows it under. */
  group?: string;
  /** (0.10) Rows of its detail card, 32 at most, which its Copy puts on the clipboard. */
  facts?: Array<{ key: string; value: string | number }>;
}

/** (0.10) How much items show until one is focused: while none is, and beside another's focus. */
export interface Show {
  overview?: "everything" | "label" | "pin";
  aside?: "faded" | "pin" | "nothing";
}

/** (0.10) A small region shown enlarged in a corner while its item is focused, `size` across. */
export interface Detail {
  at: Point;
  /** Above 0. A view that already shows it as large shows none. */
  size: number;
  /** 1 to 3 letters or digits; "A" if absent. */
  letter?: string;
}

/** (0.10) A place an item gives: a frame, or tones of its own, or both. */
export interface Place {
  title?: string;
  frame?: Box;
  /** From the place toward the eye; else the item's view's, else as the view looks then. */
  from?: Point;
  /** In place of the item's view's section; `[]` for none. */
  section?: Plane[];
  /** What it tones while it is the place shown, in place of the item's own emphasis. */
  emphasis?: Emphasis[];
  /** A detail view while it is the place shown, in place of the item's view's. */
  detail?: Detail;
}

export interface AnnotationLayer {
  schema: "geometryview.annotations/1";
  id: string;
  title: string;
  producer?: { name: string; version?: string };
  /** The model it was made for: a different name, size or hash shows it with a warning. */
  model?: { name: string; bytes?: number; hash?: string };
  /** (0.10) How much its items show until one is focused; each may say otherwise. */
  show?: Show;
  items: Item[];
}

/** How a layer's targets resolved, or why it was refused (annotations-1.md, "The report"). */
export interface LayerReport {
  layer?: string;
  title?: string;
  file?: number;
  stale?: boolean;
  items?: number;
  targets?: { ok: number; missing: number; ambiguous: number; stale: number; unsupported: number };
  problems?: Array<{
    item: string;
    emphasis?: number;
    shape?: number;
    status: "missing" | "ambiguous" | "stale" | "unsupported";
    step?: number;
    count?: number;
    faces?: SourceId[];
  }>;
  overlaps?: Array<{ item: string; emphasis: number }>;
  missingGlyphs?: Array<{ item: string; label?: true; shape?: number; count: number }>;
  skipped?: string[];
  refused?: string;
  /** (1.3, 0.15) False with no viewer connected: the layer is kept, and shown, and resolved, when
   *  one joins. */
  shown?: false;
}

// ---------------------------------------------------------------------------------------------
// Commands and panels

/** A key asked for: a letter or a digit, or `shift+` and a letter. */
export type Key = string;

/** Protocol 2: an icon of the viewer's, for a command's toolbar button. The welcome's
 *  `toolbar.icons` lists those a viewer offers. */
export type ToolbarIcon =
  | "alert" | "assembly" | "atlas" | "camera" | "catalogue" | "check" | "cube" | "eye" | "eyeSlash"
  | "file" | "fit" | "folder" | "ghost" | "layer" | "palette" | "parts" | "plates" | "plus" | "poster"
  | "redo" | "scissors" | "scope" | "search" | "seeThrough" | "sheet" | "ladders" | "triangles" | "undo";

export interface Command {
  id: string;
  title: string;
  key?: Key;
  /** Protocol 2: a button in the toolbar, with this icon and the title as its tip. */
  toolbar?: ToolbarIcon;
}

export type Row =
  | { kind: "heading"; text: string }
  | { kind: "text"; text: string }
  | { kind: "value"; key: string; value: string | number }
  | { kind: "list"; items: string[] }
  | { kind: "toggle"; id: string; label: string; on: boolean }
  | { kind: "choice"; id: string; label: string; options: string[]; value: string }
  | { kind: "button"; id: string; label: string };

export interface Panel {
  id: string;
  title: string;
  rows: Row[];
}

/** (api/2) A program's own page, beside the view or in a sheet (Docs/api/protocol-2.md, "HTML
 *  panels"). Sizes in points, kept within the viewer's bounds. */
export interface HtmlPanel {
  id: string;
  title?: string;
  /** The page, as text: 2 MB at most. It reaches nothing on the network, and talks to its program
   *  through `geometryView.post(message)` and `geometryView.onmessage`. */
  html: string;
  where?: "side" | "sheet";
  /** 80 to 1000 beside the view (240 if not given); 160 to 1000 in a sheet (420). */
  height?: number;
  /** A sheet's: 280 to 1200 (560). */
  width?: number;
}

export interface Declared {
  /** False past the first 16 programs, whose are shown. */
  shown: boolean;
  /** `toolbar`: the icon of the command's button, when it has one. */
  commands: Array<({ id: string; key: Key } | { id: string; key?: undefined; refused?: string }) &
                  { toolbar?: ToolbarIcon }>;
  problems: string[];
}

// ---------------------------------------------------------------------------------------------
// The protocol: geometryview.api/1

export interface Description {
  names: string[];
  assemblies: number;
  parts: number;
  bodies: number;
  faces: number;
  triangles: number;
  min: Point;
  max: Point;
  /** `path`, where the viewer has one: not for a file dropped on a page. */
  files: Array<{ document: number; name: string; kind?: FileKind; bytes: number; hash: string; path?: string }>;
  /** (1.3 and 2.4, GeometryView 0.15) The state a program starts in: the look, as the `style` event
   *  gives it; the projection, as camera.get gives it; and the focus, as the `focus` event would
   *  give it now, or `{}`. A viewer before 0.15 gives none. */
  style?: Events["style"];
  projection?: Camera["projection"];
  focus?: Focus;
}

/** Where a click landed: on a part, on one of a layer's marks, or on nothing (`{}`). */
export type PickResult =
  | {
      document: number;
      node: number;
      name: string;
      path: SourceId[];
      part: number;
      partPath: SourceId[];
      face: number;
      point: Point;
      layer?: undefined;
    }
  | { layer: string; item: string; point?: undefined; path?: undefined }
  /** (api/2) An item of this session's own drawing: its place in the drawing's items. */
  | { drawing: string; item: number; layer?: undefined; point?: undefined; path?: undefined }
  | { layer?: undefined; point?: undefined; path?: undefined };

/** (api/2) How a drawn thing looks (Docs/api/protocol-2.md, "Looks"); the style's where not given. */
export interface DrawLook {
  /** "#rrggbb" or "#rrggbbaa". */
  colour?: string;
  color?: string;
  tone?: Tone;
  opacity?: number;
  /** A line's, in points. */
  width?: number;
  /** A named pattern, or on and off lengths in points. */
  pattern?: "solid" | "dashed" | "phantom" | "centre" | Role | number[];
  hidden?: "dashed" | "faint" | "hide" | "over";
  /** Toward the eye, in points. */
  lift?: number;
  anchor?: "model" | "view";
  /** Drawn at each placement of this node, in its frame. */
  frame?: Target & { document?: number };
}

/** (api/2) A point in the model, or `[x, y]` in points on the view. */
export type DrawnPoint = Point | [number, number];

/** (api/2) A mesh's values, one a point, through a colour map over a range. */
export interface DrawField {
  values: number[];
  /** A name the welcome's `drawing.maps` lists, or 2 to 64 colours `"#rrggbb"`, evenly spaced. */
  map?: string | string[];
  /** The values at the map's ends; the values' own least and greatest without it. */
  range?: [number, number];
}

/** (api/2, 0.13) A mesh's edges in a look of their own: its creases, its border and its outline,
 *  each field the mesh's where not given, at an opacity of 1. */
export interface DrawEdges {
  colour?: string;
  color?: string;
  tone?: Tone;
  opacity?: number;
  width?: number;
  pattern?: DrawLook["pattern"];
  hidden?: DrawLook["hidden"];
  lift?: number;
}

/** (api/2) An item of a drawing. */
export type DrawItem = DrawLook & {
  /** 1 to 64 letters, digits and . _ : -, unique in its drawing. */
  id?: string;
} & (
    | {
        kind: "line";
        points: DrawnPoint[];
        closed?: boolean;
        /** (0.13) In points: each stroke stands off square to itself on the screen, so a line
         *  along an edge is drawn beside it. */
        offset?: number;
        /** (2.3) An arrow at its first point, its last, or both. */
        arrows?: "start" | "end" | "both";
      }
    | { kind: "point"; at: DrawnPoint; shape?: "disc" | "square" | "diamond" | "cross"; size?: number }
    | {
        kind: "text";
        at: DrawnPoint;
        text: string;
        layout?: "fixed" | "service";
        size?: number;
        offset?: [number, number];
        align?: "start" | "middle" | "end";
      }
    | {
        /** A surface in the model: x, y, z a point, flat. */
        kind: "mesh";
        positions: number[];
        /** Three indices into the points a triangle, counter-clockwise seen from outside. */
        triangles: number[];
        /** Values at its points, drawn through a colour map in place of its colour. */
        field?: DrawField;
        /** (0.13) False: open where a section cuts it, its inside showing, rather than capped. */
        cap?: boolean;
        /** (0.13) False: no outline round it; a part in front of it keeps its own. */
        outline?: boolean;
        /** (0.13) False: none of its edges; or its creases, border and outline in a look of their
         *  own. The style's without it. */
        edges?: false | DrawEdges;
      }
    | {
        /** A mesh kept from the drawing's last version by its id: its points and triangles. */
        kind: "mesh";
        id: string;
        positions?: undefined;
        triangles?: undefined;
        field?: DrawField;
        cap?: boolean;
        outline?: boolean;
        edges?: false | DrawEdges;
      }
    | {
        /** A key to a colour map, on the view: `at` its top left, in points. */
        kind: "legend";
        at: [number, number];
        range: [number, number];
        map?: DrawField["map"];
        title?: string;
        /** A count, 2 to 11, or up to 11 values within the range. 5 without. */
        ticks?: number | number[];
        /** Width and length in points. [12, 160] without. */
        bar?: [number, number];
        direction?: "up" | "right";
        size?: number;
      }
    | {
        /** (0.13) A dimension between two points in the model: a line, an arrow at each end, and
         *  its value beside it. Never on the view. */
        kind: "dimension";
        from: Point;
        to: Point;
        /** In points: the line stands off its points, square to itself on the screen, toward up
         *  the screen (or `side`), with an extension line from each; negative, the other way.
         *  Between the points without it. */
        offset?: number;
        /** Its value: the distance between its points in the model's units, in four figures,
         *  without it. */
        text?: string;
        /** Its value's height, in points. */
        size?: number;
        /** (2.3) A direction in the model, `[x, y, z]`, it stands off toward, in place of up the
         *  screen. */
        side?: Point;
      }
  );

/** (api/2) draw.set's params. */
export interface Drawing {
  id: string;
  look?: DrawLook;
  items: DrawItem[];
}

/** (api/2) A face as layers name it: "#id", the file's id, where the file keeps them; else its
 *  number in the body. */
export type FaceName = string | number;

/** (api/2) scene.box's: the box of each node's points as drawn, in millimetres in the files'
 *  frame; `exact` false where it is the looser box of its parts, their geometry not arrived or
 *  past an answer's 4,000,000 triangles. */
export interface SceneBox {
  document: number;
  node: number;
  min: Point | null;
  max: Point | null;
  exact: boolean;
}

/** (api/2) scene.faces': a face's area (mm²), its centre (by area) and, where it is flat, its
 *  normal; its kind of surface where the file says. */
export interface SceneFace {
  face: FaceName;
  area: number;
  center: Point;
  normal?: Point;
  kind?: "plane" | "cylinder" | "cone" | "sphere" | "torus" | "revolution" | "extrusion" | "bspline" | "offset" | "other";
}

/** (api/2) scene.mesh's: the node's triangles placed as drawn. Positions are x, y, z for each
 *  point; triangles three points each; faces, each triangle's index into faceIds. With encoding
 *  base64, each list is the base64 of little-endian float32s or uint32s. */
export interface SceneMesh {
  document: number;
  node: number;
  encoding?: "base64";
  positions: number[] | string;
  triangles: number[] | string;
  faces: number[] | string;
  faceIds: Array<{ node: number; face: FaceName }>;
}

/** (api/2) What a drawing came to. */
export interface DrawingReport {
  drawing: string;
  items: number;
  drawn: number;
  problems?: Array<{ item: number; status: string; step?: number; count?: number }>;
  skipped?: string[];
}

/** Protocol 2: what an appearance's item gives what it names. A face takes a tone, hidden or lit. */
export interface AppearanceItem {
  target?: Target & { document?: number };
  targets?: Array<Target & { document?: number }>;
  /** "#rrggbb", or "#rrggbbaa" whose alpha is the opacity if none is given. */
  colour?: string;
  color?: string;
  tone?: Tone;
  opacity?: number;
  hidden?: boolean;
  /** True: lit as hover lights a part; (0.13) "#rrggbb": in that colour, not the style's. */
  lit?: boolean | string;
  /** (2.3) True: the style's quiet look; false: the part's own look again. A part's, not a face's. */
  quiet?: boolean;
}

export interface Appearance {
  id: string;
  items: AppearanceItem[];
}

export interface AppearanceReport {
  appearance: string;
  items: number;
  applied: number;
  problems?: Array<{ item: number; target: number; status: string; step?: number; count?: number;
                     missingFaces?: number; unreadFaces?: number }>;
  skipped?: string[];
}

export interface Camera {
  eye: Point;
  target: Point;
  up: Point;
  projection: "orthographic" | "perspective";
  height: number;
  fov: number;
  viewport: { width: number; height: number };
  clear: { left: number; top: number; right: number; bottom: number };
}

export interface Focus {
  layer?: string;
  item?: string;
  /** (0.10) The place framed, from 1, and how many the item has, once at one. */
  place?: number;
  places?: number;
  /** (0.10) The place's title, if it gives one. */
  title?: string;
  /** As 0.9 named `place` and `places`. */
  placement?: number;
  placements?: number;
}

/** (api/2) What a package's code may reach (Docs/api/packages.md, "A package"). */
export interface Permissions {
  /** Origins its code inside the viewer may fetch from. */
  network?: string[];
  /** `["open"]`: the files the person opens, which files.read gives it. */
  files?: "open"[];
}

/** (api/2) A program one of the person's packages runs, as the launcher has it
 *  (Docs/api/packages.md, "Programs"). */
export interface ProgramState {
  id: string;
  name: string;
  version: string;
  /** When the launcher starts it: while enabled, once a model is open, or when the person asks. */
  start: "enabled" | "model" | "asked";
  enabled: boolean;
  state: "running" | "restarting" | "stopped" | "exited" | "failed" | "waiting" | "disabled";
  /** Why it stopped or failed; "" if nothing is to be said. */
  why: string;
  /** While it runs. */
  pid?: number;
  /** Where its output goes. */
  log: string;
}

/** (api/2) A catalogue as the launcher reads it; `checked` is GeometryView's own. */
export interface CatalogueRef {
  url: string;
  name: string;
  checked: boolean;
}

/** (api/2) A catalogue's entry, as a search finds it (Docs/api/catalogues.md, "AI apps"). */
export interface CatalogueEntry {
  id: string;
  name: string;
  publisher: string;
  description: string;
  keywords: string[];
  icon?: string;
  homepage?: string;
  catalogue: CatalogueRef;
  /** The newest version that runs here; else the newest. */
  version: string;
  /** Whether a version of it runs here; `why` it doesn't, if not. */
  runs: boolean;
  why: string;
  permissions?: Permissions;
  /** The version installed, if one is. */
  installed: string | null;
  /** Whether `version` updates the one installed from this catalogue. */
  update: boolean;
}

/** (api/2) A package installed, as the Extensions page shows it. */
export interface InstalledExtension {
  id: string;
  name: string;
  publisher: string;
  version: string;
  description: string;
  homepage: string;
  enabled: boolean;
  /** Read from the person's folder, where it is. */
  linked: boolean;
  /** Why its manifest can't be read now, if it can't: it runs nothing. */
  problems: string[];
  /** Where it came from: none for one added from a folder. */
  catalogue: { url: string; checked: boolean } | null;
  signed: boolean;
  permissions: Permissions;
  /** Code inside the viewer, and the program on this computer, if any. */
  runs: { inside: boolean; outside: false | { command: string; args: string[]; start: ProgramState["start"] } };
  /** How many of each it adds, and the hook points it may answer. */
  contributes: { commands: number; panels: number; styles: number; hooks: HookPoint[] } | null;
  program: { state: ProgramState["state"]; why: string } | null;
}

/** Each method's params and result. */
export interface Methods {
  open: [{ path: string; add?: boolean; where?: "app" | "browser" }, Description];
  describe: [Record<string, never>, Description];
  structure: [
    { filter?: string; max?: number; document?: number },
    { count: number; rows: Array<{ document: number; node: number; parent: number; kind: string; name: string; path: SourceId[] }> },
  ];
  "layers.set": [AnnotationLayer, LayerReport];
  "layers.patch": [{ id: string; items: { set?: Item[]; remove?: string[] } }, LayerReport];
  "layers.clear": [{ id?: string }, Record<string, never>];
  "layers.list": [
    Record<string, never>,
    { layers: Array<{ id: string; title?: string; shown: boolean; resolved?: number; items?: number; closed?: true }> },
  ];
  focus: [{ layer?: string; item?: string; place?: number }, Focus];
  "focus.step": [{ by?: "item" | "place"; direction?: 1 | -1 }, Focus];
  "focus.context": [{ context: "quiet" | "glass" | "hidden" }, Record<string, never>];
  "camera.get": [Record<string, never>, Camera];
  "camera.set": [Partial<Pick<Camera, "eye" | "target" | "up" | "height" | "fov" | "projection">> & { fly?: boolean }, Record<string, never>];
  /** With `turn` (api/2, 0.13), the view turns about the box from then on; the first such framing
   *  keeps the view it left, for camera.back. */
  "camera.frame": [{ box: Box; from?: Point; fly?: boolean; turn?: boolean }, Record<string, never>];
  /** (api/2, 0.13) Back to the view the first framing with `turn` left, if one is kept, turning
   *  about everything shown again. Flies unless `fly` is false. */
  "camera.back": [{ fly?: boolean }, Record<string, never>];
  /** (api/2, 0.13) A close view beside the main one, `size` millimetres across about `at`, its spot
   *  marked with `letter`; the last set shows, while the person focuses nothing with a view. */
  "views.set": [{ id: string; at: Point; size: number; letter?: string }, NotShown];
  "views.clear": [{ id?: string }, Record<string, never>];
  /** Up to six planes. (api/2, 2.3) The session's own: shown in place of the person's, kept,
   *  while it lives, until the person changes theirs; `[]` for the person's again. */
  section: [{ planes: Plane[] }, NotShown];
  picture: [Record<string, unknown>, { png: string; width: number; height: number }];
  pick: [{ x: number; y: number }, PickResult];
  subscribe: [{ events: EventName[] }, { events: EventName[] }];
  "commands.set": [{ commands: Command[] }, Declared];
  "commands.list": [
    Record<string, never>,
    {
      commands: Array<{
        client: { id: string; name: string; version?: string };
        id: string;
        title: string;
        key: Key | null;
        /** A package's command shown before its program runs: running it needs the program running. */
        starts?: { id: string; state: string };
      }>;
    },
  ];
  "commands.run": [{ client: string; command: string }, Record<string, never>];
  "panels.set": [Panel, Declared];
  "panels.clear": [{ id?: string }, Record<string, never>];
  /** (api/2) This session's drawing, in place of the one with its id. */
  "draw.set": [Drawing, DrawingReport | { drawing: string; shown: false }];
  "draw.clear": [{ id?: string }, Record<string, never>];
  /** (api/2, 0.13) One of this session's drawn items focused, every other item stepping back, the
   *  others' meshes as `meshes` says; `{}` leaves it. */
  "draw.focus": [
    { drawing?: string; item?: number; meshes?: "quiet" | "glass" | "hidden" },
    NotShown,
  ];
  /** (api/2, 0.13) One of this session's drawn items shown as hovered: its label laid out first and
   *  shown though the pointer isn't on it; `{}` for none. */
  "draw.hover": [{ drawing?: string; item?: number }, NotShown];
  "appearance.set": [Appearance, AppearanceReport | { appearance: string; shown: false }];
  "appearance.clear": [{ id?: string }, Record<string, never>];
  /** (api/2) The hook points this session answers, in place of those before; each is this
   *  session's (`owner`) or another's that comes first in the person's order (`waiting`). */
  "hooks.set": [
    {
      points: HookPoint[];
      /** (0.13) `own`: asked only over this session's drawings' and layers' items and `targets`. */
      scope?: "all" | "own";
      /** (0.13) Asked as the pointer moves between faces; by body, if false. */
      faces?: boolean;
      targets?: Target[];
    },
    { points: Partial<Record<HookPoint, "owner" | "waiting">> },
  ];
  /** (api/2) This session's HTML panel, in place of the one with its id; `shown` is false while no
   *  viewer is connected, which shows it once one is. */
  "html.show": [HtmlPanel, { shown: boolean }];
  "html.hide": [{ id?: string }, Record<string, never>];
  /** (api/2) A message to a panel's page: JSON, 1 MB at most. */
  "html.post": [{ id: string; message: unknown }, Record<string, never>];
  /** (api/2) The box of each node's points, placed as drawn. */
  "scene.box": [{ document?: number; nodes: number[] }, { boxes: SceneBox[] }];
  /** (api/2) Each face of one body measured: a body's node, or a part's that has one body. */
  "scene.faces": [{ document?: number; node: number }, { document: number; node: number; faces: SceneFace[] }];
  /** (api/2) A node's triangles placed as drawn, to colour by values of its own. */
  "scene.mesh": [{ document?: number; node: number; encoding?: "json" | "base64" }, SceneMesh];
  /** (api/2) How far apart two targets are, and their nearest points; 0 where they touch. */
  "scene.distance": [
    { a: Target & { document?: number }; b: Target & { document?: number } },
    { distance: number; from: Point; to: Point },
  ];
  /** (api/2) A pick, with the surface's normal at its point where it is on a part. */
  "scene.at": [{ x: number; y: number }, PickResult & { normal?: Point }];
  /** (api/2, 0.12) An open file's bytes, base64: `length` (1 to 4 MiB) from `offset`, fewer or
   *  none past its end. For the person's own programs, and packages whose manifest asks for
   *  `permissions.files: ["open"]`. */
  "files.read": [{ document?: number; offset?: number; length?: number },
                 { document: number; offset: number; size: number; bytes: string }];
  /** (api/2) A file of its own package, base64: 12 MB at most. For a package's program and an
   *  extension inside. */
  "package.read": [{ path: string }, { bytes: string; size: number }];
  /** (api/2) What it kept, by key: those asked for, or all. For a package's program and an
   *  extension inside, kept in ~/.geometryview/storage/<id>.json. */
  "storage.get": [{ keys?: string[] }, { values: Record<string, unknown> }];
  /** (api/2) JSON values kept by key, `null` taking a key away: 1 MB, 1000 keys and keys of 128
   *  characters at most. Writes land in order. */
  "storage.set": [{ values: Record<string, unknown> }, Record<string, never>];
  /** (api/2) The launcher's, as the rest below, for the person's own programs (its token), not a
   *  package's: the programs the person's packages run. */
  "programs.list": [Record<string, never>, { programs: ProgramState[] }];
  /** (api/2) Starts one, answering once it has; an error says why it can't. */
  "programs.start": [{ id: string }, { programs: ProgramState[] }];
  /** (api/2) Stops one, answering once it has ended. */
  "programs.stop": [{ id: string }, { programs: ProgramState[] }];
  /** (api/2) Starts one: one the person starts themselves (`start: "asked"`) once they agree in
   *  the viewer. */
  "programs.propose": [{ id: string }, { started: boolean; programs: ProgramState[] }];
  /** (api/2) Entries across the person's catalogues, best first: every word found; all without one. */
  "extensions.search": [{ query?: string }, { results: CatalogueEntry[] }];
  /** (api/2) The packages installed, and the updates their catalogues have. */
  "extensions.list": [
    Record<string, never>,
    {
      installed: InstalledExtension[];
      updates: Array<{ id: string; name: string; installed: string; version: string; catalogue: string }>;
    },
  ];
  /** (api/2) The person's catalogues: how many entries each lists and how many it left out, and
   *  why. `fresh` reads each again. */
  "extensions.catalogues": [
    { fresh?: boolean },
    { catalogues: Array<CatalogueRef & { count: number; left: number; problems: string[]; error: string }> },
  ];
  /** (api/2) Shows the install sheet in the viewer, and answers once the person chose: within 10
   *  minutes. */
  "extensions.propose": [
    { id: string; catalogue?: string },
    { installed: boolean; version?: string; name?: string; why?: string },
  ];
}

/** (2.4, GeometryView 0.15) What a method that shows something answers with no viewer connected:
 *  it is kept, and shown when one joins; `{}` once shown, or for a clear. */
export type NotShown = Record<string, never> | { shown: false };

/** Each event's params. */
export interface Events {
  /** A file finished opening, or everything closed; (2.4) and as the viewer requests go to
   *  changes, what it has open, as describe gives the files, none as the last leaves. */
  model: { files: Array<{ document: number; name: string; kind?: FileKind; path?: string }> } | [];
  selection: { count: number; selected: Array<{ document: number; node: number; name: string; path: SourceId[]; face?: number }> };
  /** A part, an annotation item (0.10: `annotations.features` lists `hover`), or `{}`. */
  hover: PickResult | Record<string, never>;
  pick: PickResult;
  camera: Camera;
  /** `extension`: the style's package and file, for one a package adds. */
  style: { style: string; colour: string; dark: boolean; extension?: string };
  focus: Focus;
  /** (api/2, 0.13) The person pressed, moved (at most once a frame) or released the pointer in the
   *  view: where, in points; the button pressed or released, those held, the modifiers; and what
   *  is under it, as hover asks it, a drawing's item only to the session that drew it. */
  pointer: {
    kind: "down" | "move" | "up";
    x: number;
    y: number;
    button?: "left" | "right" | "middle";
    buttons: Array<"left" | "right" | "middle">;
    modifiers: Array<"shift" | "control" | "alt" | "command">;
    under: HookUnder | Record<string, never>;
  };
  /** (api/2, 0.13) A key neither the viewer nor a program's command took: a letter or a digit. */
  key: { key: string; modifiers: Array<"shift"> };
  /** One of this program's commands or controls used: sent whether subscribed to or not. */
  command: { command: string; panel?: string; value?: boolean | string };
  /** (api/2) A hook point is this session's no longer: three answers in a row were late. Sent
   *  whether subscribed to or not. */
  "hooks.off": { point: HookPoint; why: string };
  /** (api/2) A panel's page posted this program a message. Sent whether subscribed to or not. */
  "html.message": { id: string; message: unknown };
  /** (api/2) The person closed one of this program's panels. Sent whether subscribed to or not. */
  "html.closed": { id: string };
  /** (api/2.3) The viewer requests go to changed, and with it what this session is offered: the
   *  capability report, as hello answered it. `welcome` is it from then on. Sent whether
   *  subscribed to or not. (2.4) Each time it changes, a viewer joining, another becoming the
   *  newest or the last leaving; its `host.connected` says whether one is. */
  host: Record<string, unknown>;
}

export type EventName = keyof Events;

/** (api/2) A hook point a program may answer (Docs/api/protocol-2.md, "Hooks"). */
export type HookPoint = "hover" | "click" | "card";

/** (api/2) What is under the pointer, as a hook is asked it: as a pick says it, less the point. */
export type HookUnder = Omit<Extract<PickResult, { node: number }>, "point"> | Exclude<PickResult, { node: number }>;

/** (api/2) The viewer's questions a program answers with `handle`, each with its answer. */
export interface Hooks {
  /** What hover lights: appearance items, shown while the pointer stays; `default`: the viewer's
   *  own (or the next program's in order), and (2.3) with `show`, the viewer's and these too;
   *  `{}`: nothing. 50 ms from outside. */
  "hook.hover": [
    { under: HookUnder },
    { show: AppearanceItem[]; default?: true } | { default: true } | Record<string, never>,
  ];
  /** What a click selects, in place of the selection; `default`, or `{}` for nothing. 200 ms. */
  "hook.click": [{ under: HookUnder; shift: boolean }, { select: Target[] } | { default: true } | Record<string, never>];
  /** The detail card: rows, as a panel's, under a title, in place of the viewer's card; `{}`: no
   *  card. Asked as the selection (its first 16) or the focus changes. 200 ms. */
  "hook.card": [
    { selection: Events["selection"]; focus?: { layer: string; item: string } },
    { title?: string; rows: Row[] } | { default: true } | Record<string, never>,
  ];
}

/** An error the viewer answered with: its JSON-RPC code, and data where it gives some. */
export class ViewerError extends Error {
  code: number;
  data?: unknown;
}

export class Viewer {
  /** The capability report the viewer answered hello with (welcome-1.schema.json), or the last
   *  `host` event since. */
  welcome: Record<string, unknown>;
  /** Called once the connection closes: the viewer stopped, or the person disconnected this. */
  onclose?: () => void;
  /** The close frame's code once the viewer closed the connection: 1009 for a message too large. */
  closeCode: number | null;
  /** Its reason, as "it sent 85 MB at once, and a message can be 16 MB at most"; or "". */
  closeReason: string;
  request<M extends keyof Methods>(method: M, params?: Methods[M][0]): Promise<Methods[M][1]>;
  on<E extends EventName>(event: E, listener: (params: Events[E]) => void): this;
  off<E extends EventName>(event: E, listener: (params: Events[E]) => void): this;
  /** Asks for these events, in place of any asked for before. */
  subscribe(events: EventName[]): Promise<{ events: EventName[] }>;
  /** (api/2) Answers the viewer's `method` with what `handler` returns, or resolves to; `null`
   *  stops answering it. Register the hook point with `hooks.set` too. */
  handle<H extends keyof Hooks>(method: H, handler: ((params: Hooks[H][0]) => Hooks[H][1] | Promise<Hooks[H][1]>) | null): this;
  close(): void;
}

/** Where the launcher is, and its token: from run.json in `home` (~/.geometryview). */
export function findLauncher(home?: string): { port: number; token: string; version: string };

/** Connects to the launcher and says hello. `port` and `token` default to run.json's in `home`. */
export function connect(options?: {
  home?: string;
  port?: number;
  token?: string;
  client?: { name: string; version?: string };
  protocols?: number[];
}): Promise<Viewer>;
