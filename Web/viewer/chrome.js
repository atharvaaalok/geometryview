// The cards and overlays around the view, after the Mac app's Chrome folder: the masthead, the
// toolbar, the look, section and selection cards, the status card, the hold hint, the hover chip,
// the drop zone and the shortcuts sheet.

import { ascentOf, placeText, setBox } from "./display-list.js";
import { Actions, Tools } from "./engine.js";
import { iconNode, icons } from "./icons.js";
import { foldPlan, kProgramRank, ruleShows } from "./toolbar-fold.js";
import { el, formatNumber, keyCap, pill, segmented, slider } from "./ui.js";

// ---- The look ---------------------------------------------------------------------------------

// As engine.h numbers them. onDark: the sheet is dark, so the chrome drawn on it turns light.
const row = (title, usesColour, castsShadow, grain, wobble, onDark) =>
  ({ title, usesColour, castsShadow, grain, wobble, onDark });
export const Styles = [
  row("Illustration", true, true, true, true, false),
  row("Metal", true, true, false, false, false),
  row("Clay", true, true, false, false, false),
  row("Blueprint", false, false, true, false, true),
  row("Technical", false, false, false, false, false),
  row("Studio", true, true, false, false, true),
];

// Styles from extensions (ADR 0023, decision 2): data over a built-in style, as the person's
// packages give them, by key, `<package id>/<file>`: { key, name, json, row }, the row as a
// built-in style's, with its base. Set by setExtensionStyles.
export const extensionStyles = new Map();

/// The person's packages' styles, each `{ key, name, json, facts }`, the facts as the engine read
/// them (Engine.readStyle); those it couldn't read are left out.
export function setExtensionStyles(styles) {
  extensionStyles.clear();
  for (const { key, json, facts } of styles) {
    if (!facts || facts.error) continue;
    extensionStyles.set(key, { key, name: facts.name, json,
                               row: { ...row(facts.name, facts.usesColour, facts.castsShadow, facts.grain, facts.wobble,
                                             facts.onDark), base: facts.base } });
  }
}

/// The style `look` draws in, as a row: an extension's while its package gives it, else the
/// built-in one's.
export function styleRow(look) {
  return (look.custom && extensionStyles.get(look.custom)?.row) || Styles[look.style];
}

const Colours = [
  { title: "Material", summary: "Colours follow the material each name suggests." },
  { title: "Parts", summary: "Each part gets a colour of its own." },
  { title: "Mono", summary: "Every part in one neutral colour." },
  { title: "File", summary: "The colours stored in the file." },
];
const Ghosts = [{ title: "Shell", value: 1 }, { title: "Lines", value: 2 }, { title: "Both", value: 3 }];
const kWobbleSteps = [0, 1, 3, 5];

// How the model is drawn, as chosen; remembered in this browser between visits. Until the person
// chooses, it is the engine's default, which every app shares.
export class Look {
  style = 0; colour = 1; ghosts = 1; shadow = true; grain = true; wobble = 0;
  custom = ""; // an extension's style, by its key, over `style`, its base

  // `defaults` is the engine's default look, as Engine.defaultLook gives it.
  static saved(defaults) {
    const look = new Look();
    if (defaults) {
      Object.assign(look, { style: defaults.style, colour: defaults.colorMode, ghosts: defaults.ghostStyle,
                            shadow: defaults.castShadow, grain: defaults.grain > 0, wobble: defaults.wobble });
    }
    try {
      Object.assign(look, JSON.parse(localStorage.getItem("look") ?? "{}"));
    } catch {
      // A private window, or nothing saved yet.
    }
    return look;
  }

  save() {
    try {
      localStorage.setItem("look", JSON.stringify(this));
    } catch {
      // Not remembered, which costs nothing now.
    }
  }

  // Choosing a style also chooses its usual shadow.
  choose(style) {
    this.style = style;
    this.custom = "";
    this.shadow = Styles[style].castsShadow;
  }

  // An extension's style, by its key: drawn over its base.
  chooseExtension(key) {
    const chosen = extensionStyles.get(key);
    if (!chosen) return;
    this.custom = key;
    this.style = chosen.row.base;
    this.shadow = chosen.row.castsShadow;
  }

  /// The extension's style JSON the engine draws in, or "" for the built-in one.
  get styleData() {
    return (this.custom && extensionStyles.get(this.custom)?.json) || "";
  }

  get engineLook() {
    return { style: this.style, colorMode: this.colour, ghostStyle: this.ghosts, castShadow: this.shadow,
             grain: this.grain ? 1 : 0, wobble: this.wobble };
  }

  toJSON() {
    const { style, colour, ghosts, shadow, grain, wobble, custom } = this;
    return { style, colour, ghosts, shadow, grain, wobble, ...(custom ? { custom } : {}) };
  }
}

export class LookCard {
  look;
  #rows = {};
  #note;
  #controls;
  #edit;
  #extensionsRow;
  #extensionKeys = [];

  constructor(look, onChange) {
    this.look = look;
    const edit = (change) => {
      const next = Object.assign(new Look(), this.look);
      change(next);
      this.show(next);
      onChange(next);
    };
    this.#edit = edit;
    this.#controls = {
      style: segmented(Styles.map((s) => s.title), { help: "Drawing style", onChange: (i) => edit((l) => l.choose(i)) }),
      colour: segmented(Colours.map((c) => c.title), { help: "What decides each part's colour",
                                                       onChange: (i) => edit((l) => { l.colour = i; }) }),
      ghosts: segmented(Ghosts.map((g) => g.title), { help: "How ghosted parts look",
                                                      onChange: (i) => edit((l) => { l.ghosts = Ghosts[i].value; }) }),
      shadow: segmented(["On", "Off"], { help: "Cast shadow", onChange: (i) => edit((l) => { l.shadow = i === 0; }) }),
      grain: segmented(["On", "Off"], { help: "Paper grain", onChange: (i) => edit((l) => { l.grain = i === 0; }) }),
      wobble: segmented(["Off", "Light", "More", "Most"], { help: "Hand-drawn wobble",
                                                            onChange: (i) => edit((l) => { l.wobble = kWobbleSteps[i]; }) }),
    };
    this.#note = el("p.note");
    const row = (label, control) => {
      const text = el("span.label", { text: label });
      this.#rows[label] = { text, control };
      return el("div.row", {}, [text, control.element]);
    };
    // The person's packages' styles, a row of their own, shown while there are some.
    this.#extensionsRow = el("div.row", { hidden: true });
    this.element = el("section.card.popover.look", { hidden: true, "aria-label": "Look" }, [
      el("h2", { text: "LOOK" }),
      row("Style", this.#controls.style),
      this.#extensionsRow,
      row("Colour", this.#controls.colour),
      this.#note,
      row("Ghosts", this.#controls.ghosts),
      row("Shadow", this.#controls.shadow),
      row("Grain", this.#controls.grain),
      row("Hand-drawn", this.#controls.wobble),
    ]);
    this.show(look);
  }

  /// The styles extensions give changed: their row is made again.
  stylesChanged() {
    this.#extensionKeys = [...extensionStyles.keys()];
    const control = segmented(this.#extensionKeys.map((key) => extensionStyles.get(key).name), {
      selected: -1, help: "Styles from extensions",
      onChange: (i) => this.#edit((l) => l.chooseExtension(this.#extensionKeys[i])),
    });
    this.#controls.extensions = control;
    this.#extensionsRow.replaceChildren(el("span.label", { text: "Extensions" }), control.element);
    this.#extensionsRow.hidden = this.#extensionKeys.length === 0;
    this.show(this.look);
  }

  show(look) {
    this.look = look;
    const c = this.#controls;
    const custom = look.custom && extensionStyles.has(look.custom) ? look.custom : "";
    c.style.selected = custom ? -1 : look.style;
    if (c.extensions) c.extensions.selected = this.#extensionKeys.indexOf(custom);
    c.colour.selected = look.colour;
    c.ghosts.selected = Math.max(0, Ghosts.findIndex((g) => g.value === look.ghosts));
    c.shadow.selected = look.shadow ? 0 : 1;
    c.grain.selected = look.grain ? 0 : 1;
    c.wobble.selected = Math.max(0, kWobbleSteps.indexOf(look.wobble));
    // What the style does not use is dimmed rather than hidden, so nothing moves under the pointer.
    const style = styleRow(look);
    this.#enable("Colour", style.usesColour);
    this.#enable("Grain", style.grain);
    this.#enable("Hand-drawn", style.wobble);
    this.#note.textContent = style.usesColour ? Colours[look.colour].summary
                                              : `${style.title} draws every part alike.`;
  }

  #enable(label, enabled) {
    this.#rows[label].text.classList.toggle("disabled", !enabled);
    this.#rows[label].control.enabled = enabled;
  }
}

// ---- Section ----------------------------------------------------------------------------------

export class SectionCard {
  cuts = [0, 1, 2].map(() => ({ enabled: false, position: 0.5, flip: false }));
  #rows = [];

  constructor(onChange) {
    const edit = (axis, change) => {
      change(this.cuts[axis]);
      this.show();
      onChange(this.cuts);
    };
    const rows = ["X", "Y", "Z"].map((name, axis) => {
      const toggle = segmented(["Off", "Cut"], { help: `Cut across ${name}`,
                                                 onChange: (i) => edit(axis, (c) => { c.enabled = i === 1; }) });
      const position = slider({ help: `Where to cut across ${name}`,
                                onChange: (v) => edit(axis, (c) => { c.position = v; }) });
      const side = segmented(["+", "−"], { help: "Which side to remove",
                                           onChange: (i) => edit(axis, (c) => { c.flip = i === 1; }) });
      this.#rows.push({ toggle, position, side });
      return el("div.row", {}, [el("span.axis", { text: name }), toggle.element, position.element, side.element]);
    });
    this.element = el("section.card.popover.section", { hidden: true, "aria-label": "Section" },
                      [el("h2", { text: "SECTION" }), ...rows]);
    this.show();
  }

  get isCutting() { return this.cuts.some((c) => c.enabled); }

  show() {
    this.cuts.forEach((cut, axis) => {
      const row = this.#rows[axis];
      row.toggle.selected = cut.enabled ? 1 : 0;
      row.position.value = cut.position;
      row.position.enabled = cut.enabled;
      row.side.selected = cut.flip ? 1 : 0;
    });
  }
}

// ---- Selection --------------------------------------------------------------------------------

export class SelectionCard {
  #kind = el("div.kind");
  #name = el("div.name");
  #path = el("div.path");
  #faces = el("div.number");
  #bodies = el("div.number");
  // Triangle mode: the last triangle clicked, corner by corner, and what to do with them.
  #stats;
  #actions;
  #details = el("pre.triangle-details", { hidden: true });
  #triangleActions;
  #triangles = [];

  constructor(onAction) {
    const stat = (number, unit) => el("div.stat", {}, [number, el("div.unit", { text: unit })]);
    const action = (title, help, a) => pill({ title, help, onPress: () => onAction(a) });
    this.#stats = el("div.stats", {}, [stat(this.#faces, "faces"), stat(this.#bodies, "bodies")]);
    this.#actions = el("div.actions", {}, [
      action("Hide", "Hide the selection", Actions.HideSelection),
      action("Ghost", "Ghost the selection", Actions.GhostSelection),
      action("Isolate", "Hide everything else", Actions.Isolate),
    ]);
    this.#triangleActions = el("div.actions.two", { hidden: true }, [
      pill({ title: "Copy", help: "Copy the triangles' corners, tab-separated",
             onPress: () => navigator.clipboard?.writeText(SelectionCard.table(this.#triangles)) }),
      action("Clear", "Clear the selection (Esc)", Actions.ClearSelection),
    ]);
    this.element = el("section.card.selection", { hidden: true, "aria-label": "Selection" }, [
      el("div.head", {}, [this.#kind, this.#name, this.#path]),
      el("hr"),
      this.#stats,
      this.#details,
      this.#actions,
      this.#triangleActions,
      action("Fit to selection", "Frame the selection", Actions.FitSelection),
    ]);
  }

  #setTriangleLayout(on) {
    this.#stats.hidden = on;
    this.#actions.hidden = on;
    this.#details.hidden = !on;
    this.#triangleActions.hidden = !on;
  }

  // In triangle mode, `triangles` are what is selected, in the order clicked.
  show(summary, tree, triangles = null) {
    if (triangles) {
      this.#showTriangles(triangles, tree);
      return;
    }
    this.#setTriangleLayout(false);
    if (summary.occurrences === 0) {
      this.element.hidden = true;
      return;
    }
    const mode = ["FACE", "BODY", "PART"][Math.min(summary.mode, 2)];
    this.#kind.textContent = summary.occurrences > 1 ? `${mode} · ${formatNumber(summary.occurrences)} BODIES` : mode;
    if (summary.node >= 0 && tree.documents[summary.document]?.model) {
      this.#name.textContent = tree.name(summary.document, summary.node);
      this.#path.textContent = tree.path(summary.document, summary.node);
    } else {
      this.#name.textContent = "Selection";
      this.#path.textContent = "";
    }
    this.#faces.textContent = formatNumber(summary.faces);
    this.#bodies.textContent = formatNumber(summary.occurrences);
    this.element.hidden = false;
  }

  #showTriangles(all, tree) {
    this.#triangles = all;
    const last = all.at(-1);
    if (!last) {
      this.element.hidden = true;
      return;
    }
    this.#setTriangleLayout(true);
    this.#kind.textContent = all.length > 1 ? `TRIANGLE · ${formatNumber(all.length)} SELECTED` : "TRIANGLE";
    this.#name.textContent = last.number >= 0 ? `Triangle ${formatNumber(last.number + 1)}` : "Triangle";
    if (tree.documents[last.document]?.model && last.node !== 0xFFFFFFFF) {
      this.#path.textContent = [tree.path(last.document, last.node), tree.name(last.document, last.node)]
        .filter(Boolean).join(" / ");
    } else {
      this.#path.textContent = "";
    }
    this.#details.textContent = SelectionCard.describe(last, all);
    this.element.hidden = false;
  }

  // Corners, normal, sides and area, aligned in columns, as the Mac's card has them.
  static describe(t, all) {
    const number = (v) => formatShort(Math.abs(v) < 1e-12 ? 0 : v);
    const column = (v) => number(v).padEnd(11);
    const point = (p) => column(p[0]) + column(p[1]) + number(p[2]);
    const lines = ["A", "B", "C"].map((label, k) => `${label}  ${point(t.corners[k])}`);
    lines.push(`n  ${point(t.normal)}`);
    const side = (i, j) => number(Math.hypot(...t.corners[i].map((v, k) => v - t.corners[j][k])));
    lines.push(`AB ${side(0, 1)}  BC ${side(1, 2)}  CA ${side(2, 0)}`);
    lines.push(`Area ${number(t.area)}`);
    if (all.length > 1) lines.push(`All ${all.length}: area ${number(all.reduce((sum, x) => sum + x.area, 0))}`);
    if (!t.exact) lines.push("≈ as drawn, to the cache's precision");
    return lines.join("\n");
  }

  // Every selected triangle, a row each, tab-separated, for a spreadsheet.
  static table(all) {
    const rows = ["triangle\tax\tay\taz\tbx\tby\tbz\tcx\tcy\tcz\tnx\tny\tnz\tarea"];
    for (const t of all) {
      rows.push([t.number >= 0 ? String(t.number + 1) : "", ...t.corners.flat(), ...t.normal, t.area]
        .map(String).join("\t"));
    }
    return `${rows.join("\n")}\n`;
  }
}

// A number to six significant digits, as C's %.6g writes it.
function formatShort(v) {
  if (v === 0) return "0";
  const exponent = Math.floor(Math.log10(Math.abs(v)));
  if (exponent < -4 || exponent >= 6) {
    return v.toExponential(5).replace(/\.?0+e/, "e").replace(/e([+-])(\d)$/, "e$10$2");
  }
  return String(Number(v.toPrecision(6)));
}

// ---- The detail card --------------------------------------------------------------------------

// A colour as the display list gives it, red in the low byte, as CSS.
const cssOf = (rgba) => `rgba(${rgba & 255}, ${(rgba >>> 8) & 255}, ${(rgba >>> 16) & 255}, ${(rgba >>> 24) / 255})`;

// The focused annotation item's card, in the selection card's place: what the engine lays out for it
// (annotate/detail.h), painted as the gallery paints its display list, so the Mac and the page set
// the same lines in the same places. As tall as its content, unless the room is shorter: then it
// scrolls.
const kTargetProgram = 7; // engine.h's GeoTargetProgram
const kTargetDetail = 8;  // engine.h's GeoTargetDetail: the card's Copy (0) and its fold (1)
const kFoldTarget = 1;

export class DetailCard {
  static contentWidth = 258; // the card's 286 less its border and padding
  #content = el("div.detail-content");
  #ascents = new Map();
  #folded = false;

  // `onCopy`: the facts' Copy (GeoTargetDetail 0), pressed; `onFold`: the fold control or the
  // card's head (GeoTargetDetail 1), pressed, to fold the card or open it; `onProgram`: a control
  // of a card a program answered (GeoTargetProgram), with its target.
  constructor({ onCopy, onFold, onProgram } = {}) {
    this.element = el("section.card.detail", { hidden: true, "aria-label": "Detail" }, [this.#content]);
    this.#content.addEventListener("click", (e) => {
      const control = e.target.closest?.("[data-target]");
      if (!control) return;
      if (control.dataset.kind === String(kTargetProgram)) onProgram?.(Number(control.dataset.target));
      else if (control.dataset.kind !== String(kTargetDetail)) return;
      else if (control.dataset.target === String(kFoldTarget)) onFold?.();
      else onCopy?.();
    });
    // The fold control is a button to the keyboard and to a screen reader.
    this.#content.addEventListener("keydown", (e) => {
      if ((e.key === "Enter" || e.key === " ") && e.target.dataset?.fold !== undefined) {
        e.preventDefault();
        onFold?.();
      }
    });
  }

  /** Whether the card is folded to its head, as the engine was last told. */
  get folded() { return this.#folded; }
  set folded(folded) { this.#folded = folded; }

  /** The panel to show, from its top, or none: the card hides. */
  show(panel) {
    this.element.hidden = !panel;
    this.element.classList.toggle("folded", this.#folded);
    if (!panel) return;
    const focused = this.#content.contains(document.activeElement) &&
                    document.activeElement.dataset.fold !== undefined;
    paintPanel(this.#content, this.#ascents, panel);
    // The pill: the fold control's round one, after the head it shares the target with.
    const pill = [...this.#content.querySelectorAll(`[data-kind="${kTargetDetail}"][data-target="${kFoldTarget}"]`)]
      .find((node) => node.style.borderRadius !== "0px");
    if (pill) {
      const help = this.#folded ? "Open the card" : "Fold the card";
      Object.assign(pill, { tabIndex: 0, title: help });
      pill.dataset.fold = "";
      pill.setAttribute("role", "button");
      pill.setAttribute("aria-label", help);
      pill.setAttribute("aria-expanded", String(!this.#folded));
      if (focused) pill.focus({ preventScroll: true });
    }
    this.element.scrollTop = 0;
  }
}

/**
 * Paints a panel the core laid out (a display list's rectangles and text) into `content`, from its
 * top, as the Mac's DisplayPanel does. A control's items carry its target in `data-target`, for a
 * click to hand back to the engine. `ascents` caches the type's measured ascents.
 */
export function paintPanel(content, ascents, panel) {
  const nodes = [];
  for (const item of panel.items) {
    const node = document.createElement("div");
    if (item.kind === 0) {
      setBox(node, item.x, item.y, item.width, item.height);
      Object.assign(node.style, {
        background: item.fill ? cssOf(item.fill) : "transparent",
        border: item.stroke ? `${item.lineWidth}px solid ${cssOf(item.stroke)}` : "none",
        borderRadius: `${item.radius}px`,
      });
    } else if (item.kind === 1) {
      node.className = "g-text";
      node.textContent = panel.text(item);
    } else {
      continue; // a panel has no pictures or lines
    }
    if (item.targetKind !== 0) {
      node.dataset.target = String(item.target);
      node.dataset.kind = String(item.targetKind);
    }
    nodes.push([node, item]);
  }
  content.replaceChildren(...nodes.map(([node]) => node));
  // Measured once the panel is in the page, as the gallery measures its own.
  for (const [node, item] of nodes) {
    if (item.kind === 1) placeText(node, item, ascentOf(content, ascents, item.fontSize, item.weight), cssOf(item.fill));
  }
  content.style.height = `${Math.ceil(panel.height)}px`;
}

// ---- The toolbar ------------------------------------------------------------------------------

// A phone's toolbar, as the page marks its body before the toolbar is made.
const onPhoneToolbar = () => document.body.classList.contains("phone");

export class Toolbar {
  #needSelection = [];
  #needModel = [];
  #tools = [];   // { key, element, group }, in order; a program's button also { rank, icon, title, onPress }
  #rules = [];   // the rule after each group but the last
  #viewerRules = 0; // the viewer's own: the programs' group's rule follows
  #programs = ""; // the programs' buttons shown, as a key
  #folded = new Set();
  #handlers;
  #more;
  #triangles;

  // `embedded`, for a viewer framed by a page of its site, offers no files to open and no extensions.
  constructor({ onAction, onMode, onProjection, onShortcuts, onExtensions, onLook, onSection, onTriangles, onOpen, onConnect,
                canConnect, onParts, onCopyPicture, onSavePicture, embedded = false }) {
    this.pick = segmented(["Face", "Body", "Part", "Triangle"], {
      help: "What a click selects (1, 2, 3, or 4 for a mesh's triangles)",
      tips: ["Clicks select single faces (1)", "Clicks select whole bodies (2)", "Clicks select whole parts (3)",
             "Clicks select single triangles of a mesh, as an STL file has them (4)"],
      onChange: onMode,
    });
    this.pick.setShown(3, false);
    this.projection = segmented(["Ortho", "Persp"], { help: "Projection (P)", onChange: (i) => onProjection(i === 1) });
    const act = (a) => () => onAction(a);
    const hide = pill({ icon: icons.eyeSlash, help: "Hide the selection (hold H and click)", onPress: act(Actions.HideSelection) });
    const ghost = pill({ icon: icons.ghost, help: "Ghost the selection (hold G and click)", onPress: act(Actions.GhostSelection) });
    const isolate = pill({ title: "Isolate", help: "Hide everything else (I)", onPress: act(Actions.Isolate) });
    const showAll = pill({ icon: icons.eye, help: "Show everything (⇧H)", onPress: act(Actions.ShowAll) });
    const undo = pill({ icon: icons.undo, help: "Undo (⌘Z)", onPress: act(Actions.Undo) });
    const redo = pill({ icon: icons.redo, help: "Redo (⇧⌘Z)", onPress: act(Actions.Redo) });
    const seeThrough = pill({ icon: icons.seeThrough, help: "See through the housing (T)", onPress: act(Actions.ToggleSeeThrough) });
    // Each triangle's sides: lit while they are shown.
    const triangles = pill({ icon: icons.triangles, help: "Show triangles (W)", onPress: onTriangles });
    this.#triangles = triangles;
    const cut = pill({ icon: icons.scissors, help: "Section (S)", onPress: onSection });
    const look = pill({ icon: icons.palette, help: "Style and colour", onPress: onLook });
    const views = pill({ icon: icons.cube, help: "Standard views", onPress: () => this.#toggleViews(views) });
    const fit = pill({ icon: icons.fit, help: "Fit to view (F)", onPress: act(Actions.Fit) });
    // A picture of the view to share: copied or saved from a menu; shared, on a phone.
    const picture = pill({ icon: icons.camera, help: onPhoneToolbar() ? "Share a picture of the view"
                                                                       : "Copy or save a picture of the view",
                           onPress: () => (onPhoneToolbar() ? onSavePicture() : this.#togglePicture(picture)) });
    // The two ways in, as on the first page and in the Library.
    const open = pill({ icon: icons.plus, help: "Open files (⌘O)", onPress: onOpen });
    const connect = pill({ icon: icons.folderPlus, help: "Connect a folder (⌥⌘O)", onPress: onConnect });
    connect.hidden = !canConnect;
    // On a phone the tree is a sheet over the view, opened from here; on a desktop, the sidebar
    // brought back once it is put away.
    const onPhone = document.body.classList.contains("phone");
    const parts = pill({ icon: onPhone ? icons.parts : icons.sidebar,
                         help: onPhone ? "Parts and library" : "Show the sidebar (⌥S)", onPress: onParts });
    parts.classList.add("pane-pill");
    const shortcuts = pill({ title: "?", style: "ghostly", help: "Shortcuts (?)", onPress: onShortcuts });
    const extensions = pill({ icon: icons.extensions, style: "ghostly", help: "Extensions", onPress: onExtensions });
    if (embedded) for (const button of [open, connect, extensions]) button.hidden = true;
    // A phone has the selection card's own buttons for these, and no keyboard.
    for (const button of [hide, ghost, isolate, shortcuts]) button.classList.add("desktop-only");
    this.#needSelection = [hide, ghost, isolate];
    this.#needModel = [showAll, fit, views, undo, redo, seeThrough, triangles, picture];
    this.viewsMenu = el("div.menu.views", { hidden: true, role: "menu" }, [
      ["Front", Actions.ViewFront], ["Back", Actions.ViewBack], ["Left", Actions.ViewLeft],
      ["Right", Actions.ViewRight], ["Top", Actions.ViewTop], ["Bottom", Actions.ViewBottom],
      ["Isometric", Actions.ViewIso],
    ].map(([title, a]) => el("button", { type: "button", role: "menuitem", text: title,
                                          onclick: () => { this.viewsMenu.hidden = true; onAction(a); } })));
    this.pictureMenu = el("div.menu.views", { hidden: true, role: "menu" }, [
      ["Copy picture (⌘C)", onCopyPicture], ["Save picture (⌘S)", onSavePicture],
    ].map(([title, press]) => el("button", { type: "button", role: "menuitem", text: title,
                                              onclick: () => { this.pictureMenu.hidden = true; press(); } })));
    this.#handlers = { onAction, onProjection, onShortcuts, onExtensions, onLook, onSection, onTriangles, onOpen, onConnect,
                       onCopyPicture, onSavePicture };
    this.#more = pill({ icon: icons.more, help: "More tools", onPress: () => this.#toggleMore() });
    this.#more.classList.add("folded");
    this.#more.dataset.tool = "more";
    this.moreMenu = el("div.menu.more", { hidden: true, role: "menu" });
    const groups = [
      [["parts", parts], ["open", open], ["connect", connect]],
      [["pick", this.pick.element]],
      [["hide", hide], ["ghost", ghost], ["isolate", isolate], ["showAll", showAll]],
      [["undo", undo], ["redo", redo]],
      [["seeThrough", seeThrough], ["triangles", triangles], ["section", cut], ["look", look],
       ["projection", this.projection.element], ["views", views], ["fit", fit], ["picture", picture],
       ["shortcuts", shortcuts], ["extensions", extensions]],
    ];
    const children = [];
    groups.forEach((tools, group) => {
      if (group > 0) {
        const rule = el("span.rule");
        this.#rules.push(rule);
        children.push(rule);
      }
      for (const [key, element] of tools) {
        element.dataset.tool = key;
        this.#tools.push({ key, element, group });
        children.push(element);
      }
    });
    children.push(this.#more);
    this.#viewerRules = this.#rules.length;
    this.element = el("nav.card.toolbar", { "aria-label": "Tools" }, children);
    this.update({ hasSelection: false, hasModel: false });
  }

  // Programs' buttons (api/2's toolbar buttons): { key, icon, title, onPress } each, in a group of
  // their own before More, folding before any of the viewer's tools. Returns whether they changed,
  // so the toolbar is fitted again.
  setPrograms(buttons) {
    const key = JSON.stringify(buttons.map((b) => [b.key, b.icon, b.title]));
    if (key === this.#programs) return false;
    this.#programs = key;
    for (const tool of this.#tools) if (tool.rank !== undefined) tool.element.remove();
    this.#tools = this.#tools.filter((tool) => tool.rank === undefined);
    for (const rule of this.#rules.splice(this.#viewerRules)) rule.remove();
    if (buttons.length === 0) return true;
    const group = this.#viewerRules + 1;
    const rule = el("span.rule");
    this.#rules.push(rule);
    this.element.insertBefore(rule, this.#more);
    for (const { key: tool, icon, title, onPress } of buttons) {
      const element = pill({ icon: icons[icon], help: title, onPress });
      element.dataset.tool = tool;
      element.classList.add("program");
      this.#tools.push({ key: tool, element, group, rank: kProgramRank, icon, title, onPress });
      this.element.insertBefore(element, this.#more);
    }
    return true;
  }

  // Folds the least used tools into More until the toolbar fits `available` pixels, by the rule in
  // toolbar-fold.js. Measures each tool as shown, so it runs only when the space changes.
  fit(available) {
    for (const tool of this.#tools) tool.element.classList.remove("folded");
    const items = this.#tools.map(({ key, element, group, rank }) => ({ key, group, rank, width: element.offsetWidth }));
    this.#folded = foldPlan(items, available);
    for (const tool of this.#tools) tool.element.classList.toggle("folded", this.#folded.has(tool.key));
    this.#rules.forEach((rule, group) => rule.classList.toggle("folded", !ruleShows(items, this.#folded, group)));
    this.#more.classList.toggle("folded", this.#folded.size === 0);
    if (this.#folded.size === 0) this.moreMenu.hidden = true;
  }

  // The folded tools, as rows in toolbar order: the views under a heading of their own.
  #toggleMore() {
    const menu = this.moreMenu;
    if (!menu.hidden) {
      menu.hidden = true;
      return;
    }
    const h = this.#handlers;
    const tool = (key) => this.#tools.find((t) => t.key === key).element;
    const row = (icon, title, press, { disabled = false, checked = false } = {}) => {
      const button = el("button", { type: "button", role: "menuitem", disabled },
                        [el("span.icon", {}, icon ? [iconNode(icon, 15)] : []), el("span", { text: title }),
                         el("span.check", {}, checked ? [iconNode("check", 13)] : [])]);
      button.addEventListener("click", () => { menu.hidden = true; press(); });
      return button;
    };
    const action = (key, icon, title, a) => row(icon, title, () => h.onAction(a), { disabled: tool(key).disabled });
    const rows = {
      open: () => [row("plus", "Open files", h.onOpen)],
      connect: () => [row("folderPlus", "Connect a folder", h.onConnect)],
      hide: () => [action("hide", "eyeSlash", "Hide the selection", Actions.HideSelection)],
      ghost: () => [action("ghost", "ghost", "Ghost the selection", Actions.GhostSelection)],
      isolate: () => [action("isolate", "scope", "Isolate", Actions.Isolate)],
      showAll: () => [action("showAll", "eye", "Show everything", Actions.ShowAll)],
      undo: () => [action("undo", "undo", "Undo", Actions.Undo)],
      redo: () => [action("redo", "redo", "Redo", Actions.Redo)],
      seeThrough: () => [action("seeThrough", "seeThrough", "See through", Actions.ToggleSeeThrough)],
      triangles: () => [row("triangles", "Triangles", h.onTriangles,
                            { disabled: tool("triangles").disabled, checked: this.trianglesShown })],
      section: () => [row("scissors", "Section", h.onSection)],
      look: () => [row("palette", "Look", h.onLook)],
      projection: () => ["Orthographic", "Perspective"].map((title, i) => row(null, title, () => {
        this.projection.selected = i;
        h.onProjection(i === 1);
      }, { checked: this.projection.selected === i })),
      views: () => [el("div.heading", { text: "Views" }),
                    ...[["Front", Actions.ViewFront], ["Back", Actions.ViewBack], ["Left", Actions.ViewLeft],
                        ["Right", Actions.ViewRight], ["Top", Actions.ViewTop], ["Bottom", Actions.ViewBottom],
                        ["Isometric", Actions.ViewIso]]
                      .map(([title, a]) => row(null, title, () => h.onAction(a), { disabled: tool("views").disabled }))],
      fit: () => [action("fit", "fit", "Fit to view", Actions.Fit)],
      picture: () => [row("camera", "Copy picture", h.onCopyPicture, { disabled: tool("picture").disabled }),
                      row(null, "Save picture", h.onSavePicture, { disabled: tool("picture").disabled })],
      shortcuts: () => [row(null, "Shortcuts", h.onShortcuts)],
      extensions: () => [row("extensions", "Extensions", h.onExtensions)],
    };
    // A tool this viewer doesn't offer, hidden, isn't offered folded either.
    const items = this.#tools.filter((t) => this.#folded.has(t.key) && !t.element.hidden)
      .flatMap((t) => (t.rank !== undefined ? [row(t.icon, t.title, t.onPress)] : rows[t.key]?.() ?? []));
    menu.replaceChildren(...items);
    menu.hidden = false;
    this.#place(menu, this.#more);
  }

  // A menu above its button, kept 8 pixels inside the window.
  #place(menu, button) {
    const rect = button.getBoundingClientRect();
    menu.style.left = `${Math.max(8, Math.min(rect.left, innerWidth - menu.offsetWidth - 8))}px`;
    menu.style.top = `${rect.top - menu.offsetHeight - 10}px`;
  }

  // Copy picture and Save picture, in a menu above their button, as the views' menu is.
  #togglePicture(button) {
    const menu = this.pictureMenu;
    menu.hidden = !menu.hidden;
    if (menu.hidden) return;
    this.#place(menu, button);
  }

  // The standard views, in a menu above their button, outside the toolbar so nothing clips it.
  #toggleViews(button) {
    const menu = this.viewsMenu;
    menu.hidden = !menu.hidden;
    if (menu.hidden) return;
    this.#place(menu, button);
  }

  // What the engine can do now. Triangles are picked to be looked at: they are not hidden,
  // ghosted or isolated.
  update({ hasSelection, hasModel, triangles = false }) {
    for (const b of this.#needSelection) b.disabled = !hasSelection || triangles;
    for (const b of this.#needModel) b.disabled = !hasModel;
  }

  // Whether a mesh file is open, which offers triangle picking. Returns whether that changed, so
  // the toolbar is fitted again.
  #meshes = false;
  get meshes() { return this.#meshes; }
  setMeshes(shown) {
    if (shown === this.#meshes) return false;
    this.#meshes = shown;
    this.pick.setShown(3, shown);
    return true;
  }

  // Whether each triangle's sides are shown: the button is lit while they are.
  get trianglesShown() { return this.#triangles.classList.contains("on"); }
  set trianglesShown(shown) {
    this.#triangles.classList.toggle("on", shown);
    this.#triangles.setAttribute("aria-pressed", String(shown));
  }
}

// ---- The masthead -----------------------------------------------------------------------------

// What is open, with a button that closes it, a line about it, and import progress.
export class Masthead {
  #title = el("div.title");
  #close = pill({ icon: icons.close, help: "Close", style: "ghostly", onPress: () => this.onClose?.() });
  #back = pill({ icon: icons.back, help: kAppleKeys ? "Back (⌘[)" : "Back (Alt+←)", style: "ghostly",
                 onPress: () => this.onBack?.() });
  #forward = pill({ icon: icons.forward, help: kAppleKeys ? "Forward (⌘])" : "Forward (Alt+→)", style: "ghostly",
                    onPress: () => this.onForward?.() });
  #arrows = el("div.arrows", { hidden: true }, [this.#back, this.#forward]);
  #subtitle = el("div.subtitle");
  #bar = el("div.progress", { hidden: true }, [el("div.fill")]);
  // Embedded in a page of its site, the viewer offers itself on a page of its own in place of ×.
  #own = pill({ icon: icons.external, help: "Open on a page of its own", style: "ghostly" });
  #text = el("div.text", {}, [el("div.title-row", {}, [this.#title, this.#close, this.#own]), this.#subtitle, this.#bar]);
  // Programs that drive the viewer through the launcher, each with a way to disconnect it: beside
  // the title, as tall as its row, so the cards below keep their place; shown with no file open too.
  #programs = el("div.programs", { hidden: true });
  #hasText = false;
  // Back and Forward stand before the title, once there is somewhere to go.
  element = el("header.masthead", { hidden: true }, [this.#arrows, this.#text, this.#programs]);
  onClose = null;
  onBack = null;
  onForward = null;

  constructor() {
    this.#own.hidden = true;
  }

  /**
   * Embedded: nothing to close, and, where a page frames it, `ownPage`, the address that shows the
   * same on a page of its own, opened in another tab.
   */
  embed(ownPage) {
    this.#close.hidden = true;
    this.#own.hidden = !ownPage;
    this.#own.addEventListener("click", () => window.open(ownPage, "_blank", "noopener"));
  }

  show(title, subtitle) {
    this.#title.textContent = title;
    this.#subtitle.textContent = subtitle;
    this.#hasText = true;
    this.#text.hidden = false;
    this.element.hidden = false;
  }

  /** Back and Forward: shown once there has been somewhere to go, each dimmed with nowhere its way. */
  setNavigation({ shown, back, forward }) {
    this.#arrows.hidden = !shown;
    this.#back.disabled = !back;
    this.#forward.disabled = !forward;
  }

  /** Nothing shows, but Back and Forward still lead somewhere: the arrows alone. */
  showArrowsOnly() {
    this.#hasText = false;
    this.#text.hidden = true;
    this.element.hidden = this.#arrows.hidden && this.#programs.hidden;
  }

  hide() { this.element.hidden = true; }

  setProgress(fraction) {
    this.#bar.hidden = fraction === null;
    if (fraction !== null) this.#bar.firstChild.style.transform = `translateX(${(fraction - 1) * 100}%)`;
  }

  setOnDark(dark) { this.element.classList.toggle("on-dark", dark); }

  /** The programs connected, [{ id, name, version }], and what Disconnect does with one's id. */
  setPrograms(programs, onDisconnect) {
    this.#programs.replaceChildren(...programs.map((program) => el("div.program", {}, [
      el("span.name", { text: `${program.name}${program.version ? ` ${program.version}` : ""} is connected` }),
      pill({ title: "Disconnect", help: `Disconnect ${program.name}`, style: "ghostly",
             onPress: () => onDisconnect(program.id) }),
    ])));
    this.#programs.hidden = programs.length === 0;
    if (!this.#hasText) {
      this.#text.hidden = true;
      this.element.hidden = this.#arrows.hidden && this.#programs.hidden;
    }
  }
}

// ---- The status card --------------------------------------------------------------------------

// A size as people read it: 57 KB, 8.1 MB, 25 MB.
function formatBytes(bytes) {
  const [value, unit] = bytes >= 1e6 ? [bytes / 1e6, "MB"] : [Math.max(1, bytes / 1e3), "KB"];
  return `${value < 10 ? value.toFixed(1).replace(/\.0$/, "") : Math.round(value)} ${unit}`;
}

export class StatusCard {
  #heading = el("h2");
  #body = el("p");
  #buttons;
  #samples = el("div.samples", { hidden: true });
  #offering = false;
  #invitation;
  element;

  // The two ways in: opening files and, where this browser can reach folders, connecting one.
  // Embedded in a page of its site, the viewer offers neither: it shows what its link names.
  #embedded = false;
  constructor({ onOpen, onConnect, canConnect, phone, embedded = false }) {
    this.#embedded = embedded;
    const open = pill({ icon: icons.plus, title: "Open files", help: "Open STEP, STL or cache files (⌘O)", onPress: onOpen });
    const connect = pill({ icon: icons.folderPlus, title: "Connect a folder", help: "Connect a folder (⌥⌘O)",
                           onPress: onConnect });
    connect.hidden = !canConnect;
    this.#buttons = el("div.buttons", {}, [open, connect]);
    this.#invitation = phone ? (canConnect ? "Open STEP or STL files, or connect a folder." : "Open STEP or STL files.")
                             : (canConnect ? "Drop STEP or STL files to open them, or a folder to connect it."
                                           : "Drop STEP or STL files here to open them.");
    this.element = el("section.card.status", { hidden: true, role: "status" },
                      [this.#heading, this.#body, this.#buttons, this.#samples]);
  }

  // Models to try, offered beside the two ways in: [{ name, size, about }], and what picking one does.
  setSamples(samples, onPick) {
    this.#samples.replaceChildren(el("p.heading", { text: "Or try a sample" }), ...samples.map((sample) =>
      el("button.sample", { type: "button", title: sample.about, onclick: () => onPick(sample) },
         [el("span.name", { text: sample.name }), el("span.size", { text: formatBytes(sample.size) })])));
    this.#samples.dataset.count = samples.length;
    this.#samples.hidden = !this.#offering || samples.length === 0;
  }

  showInvitation() {
    if (this.#embedded) this.#show("Nothing open yet", "The link to this view names no model.");
    else this.#show("Nothing open yet", this.#invitation, true);
  }
  showLoading(name) { this.#show(`Opening ${name}`, "This only takes a moment."); }
  showDownloading(name, done, total) {
    this.#show(`Downloading ${name}`, `${formatBytes(done)} of ${formatBytes(total)}.`);
  }
  showImporting(name, done, total) {
    this.#show(`Importing ${name}`, total > 0 ? `${done} of ${total} pieces meshed.`
                                              : "Reading its structure…");
  }
  showFailure(message) { this.#show("That did not open", message, !this.#embedded); }
  // An annotation layer that did not show, over a model that did.
  showLayerFailure(message) { this.#show("That layer did not show", message); }
  showExtensionStopped(name, why) { this.#show(`${name} was stopped`, why); }
  hide() { this.element.hidden = true; }

  #show(heading, body, offerOpen = false) {
    this.#heading.textContent = heading;
    this.#body.textContent = body;
    this.#buttons.hidden = !offerOpen;
    this.#offering = offerOpen;
    this.#samples.hidden = !offerOpen || !Number(this.#samples.dataset.count);
    this.element.hidden = false;
  }
}

// ---- Small overlays ---------------------------------------------------------------------------

export class HoldHint {
  element = el("div.chip.hint", { hidden: true, "aria-live": "polite" });
  #shown = 0; // what the hint has shown, so a notice hides only if nothing came after it

  /** A word of what just happened, such as "Picture copied", for a moment. */
  notice(text, ms = 1400) {
    const mine = ++this.#shown;
    this.element.classList.remove("hiding");
    this.element.replaceChildren(el("span", { text }));
    this.element.hidden = false;
    setTimeout(() => { if (this.#shown === mine) this.element.hidden = true; }, ms);
  }

  show(tool) {
    ++this.#shown;
    const hints = {
      [Tools.Hide]: ["H", "Click to hide. Click again to peel the next layer."],
      [Tools.Ghost]: ["G", "Click to ghost. Click a ghost to bring it back."],
    };
    const hint = hints[tool];
    this.element.hidden = !hint;
    this.element.classList.toggle("hiding", tool === Tools.Hide);
    if (hint) this.element.replaceChildren(keyCap(hint[0]), el("span", { text: hint[1] }));
  }
}

// A label naming what is under the pointer, beside it.
export class HoverChip {
  element = el("div.chip.hover", { hidden: true });

  // `what` is the face's number, or in triangle mode the words to show, as "triangle 12".
  show(name, what, x, y) {
    if (name === null || x === null) {
      this.element.hidden = true;
      return;
    }
    const text = typeof what === "number" ? `face ${what + 1}` : what;
    this.element.replaceChildren(el("span.name", { text: name }), el("span.face", { text }));
    this.element.hidden = false;
    const width = this.element.offsetWidth;
    this.element.style.left = `${Math.min(x + 16, innerWidth - width - 8)}px`;
    this.element.style.top = `${Math.max(y + 14, 8)}px`;
  }
}

export class DropZone {
  element = el("div.dropzone", { hidden: true }, [
    el("div.words", { text: "Drop files to open them, or a folder to connect it. Hold ⌘ to add to what is shown." }),
  ]);
}

// Whether the keyboard is an Apple one, where Back is ⌘[ rather than Alt+←.
export const kAppleKeys = typeof navigator !== "undefined" &&
  /Mac|iPhone|iPad|iPod/.test(navigator.platform || navigator.userAgent || "");

export class ShortcutsSheet {
  element;

  // `onCite(format)` copies how to cite GeometryView, "bibtex" or "text", from the press itself.
  constructor({ onCite } = {}) {
    const entries = [
      [["Click"], "Select. Shift or ⌘ adds"],
      [["1", "2", "3"], "Clicks select faces, bodies or parts"],
      [["4"], "Clicks select a mesh's triangles"],
      [["H", "Click"], "Hide what you click"],
      [["G", "Click"], "Ghost, or bring back a ghost"],
      [["⇧H"], "Show everything, ghosts included"],
      [["⇧G"], "Unghost everything"],
      [["I"], "Isolate the selection"],
      [["⌘", "Z"], "Undo, with ⇧ to redo"],
      [["F"], "Fit to view"],
      [["P"], "Orthographic or perspective"],
      [["T"], "See through the housing"],
      [["W"], "Show the triangles, or hide them"],
      [["S"], "Section across X"],
      [["Esc"], "Close a card, leave a focus, or clear the selection"],
      [["]"], "Focus the next annotation item, with [ the one before"],
      [["}"], "Frame the next place the item names, with { back"],
      [["⌘O"], "Open a file"],
      kAppleKeys ? [["⌘", "["], "Back, with ] to go forward"] : [["Alt", "←"], "Back, with → to go forward"],
      [["⌘C"], "Copy a picture of the view"],
      [["⌘S"], "Save a picture of the view"],
      [["⌥S"], "Hide or show the sidebar"],
      [["?"], "This sheet"],
    ];
    const grid = el("div.grid", {}, entries.flatMap(([keys, meaning]) => [
      el("div.keys", {}, keys.map(keyCap)), el("div", { text: meaning }),
    ]));
    this.#grid = grid;
    // How to cite it in research, the same as the repository's CITATION.cff.
    const cite = el("div.cite", {}, [
      el("h2", { text: "Cite GeometryView" }),
      el("p", { text: "If you use GeometryView in your research, please cite it." }),
      el("div.buttons", {}, [
        el("button.pill", { type: "button", text: "Copy BibTeX", onclick: () => onCite?.("bibtex") }),
        el("button.pill", { type: "button", text: "Copy text", onclick: () => onCite?.("text") }),
      ]),
    ]);
    this.element = el("div.sheet", { hidden: true, onclick: () => { this.element.hidden = true; } }, [
      el("section.card", { onclick: (e) => e.stopPropagation() }, [el("h2", { text: "Shortcuts" }), grid, cite]),
    ]);
  }

  #grid;
  #programRows = [];

  /**
   * The keys programs' commands have, [{ name, commands: [{ key, title }] }] in their order: in
   * the same grid as GeometryView's, under each program's name.
   */
  setPrograms(programs) {
    for (const node of this.#programRows) node.remove();
    this.#programRows = programs.filter((program) => program.commands.length > 0).flatMap((program) => [
      el("h3.program", { text: program.name }),
      ...program.commands.flatMap(({ key, title }) => [
        el("div.keys", {}, [keyCap(key.startsWith("shift+") ? `⇧${key.slice(6).toUpperCase()}` : key.toUpperCase())]),
        el("div", { text: title }),
      ]),
    ]);
    this.#grid.append(...this.#programRows);
  }
}

// ---- Programs' HTML panels --------------------------------------------------------------------

// What a program or an extension shows in its own HTML (ADR 0023, decision 5; panels.js): a card
// each in a column on the right, above the selection card, or a sheet over the view. The viewer
// draws each card, its title and the program's name, so a page can't pass for the viewer's own;
// the page in it is the program's. Nothing is loaded until the first shows.
const kPanelMessageBytes = 1 << 20;

export class HtmlPanels {
  column = el("div.html-panels", { hidden: true, "aria-label": "Programs' panels" });
  #shown = new Map(); // "owner id" to { element, panel }
  #fonts = null;
  #onMessage;
  #onClosed;
  #onLayout;

  // `onMessage(owner, id, message)`: a page posted its program; `onClosed(owner, id)`: the person
  // closed a panel; `onLayout()`: the column changed height.
  constructor({ onMessage, onClosed, onLayout }) {
    this.#onMessage = onMessage;
    this.#onClosed = onClosed;
    this.#onLayout = onLayout;
    new ResizeObserver(() => this.#onLayout?.()).observe(this.column);
  }

  /** The column's height, while it shows. */
  get height() {
    return this.column.hidden ? 0 : this.column.getBoundingClientRect().height;
  }

  /** Shows `owner`'s panel `id`, in place of one shown before. */
  async show({ owner, id, title = "", html, where = "side", height = 240, width = 560, program = "" }) {
    const { HtmlPanel, panelFonts } = await import("./panels.js");
    this.#fonts ??= panelFonts(new URL("./", import.meta.url));
    const fonts = await this.#fonts;
    this.#remove(owner, id);
    const panel = new HtmlPanel({
      html, title, fonts,
      onmessage: (message) => {
        // A message too large for its program's socket is not sent.
        if ((JSON.stringify(message) ?? "").length <= kPanelMessageBytes) this.#onMessage(owner, id, message);
      },
      onfailed: (why) => console.warn(`${program}'s panel ${id}: ${why}`),
    });
    panel.element.style.height = `${height}px`;
    const close = pill({ icon: icons.close, help: `Close ${title || "the panel"}`, style: "ghostly", onPress: () => {
      this.#remove(owner, id);
      this.#onClosed(owner, id);
    } });
    const head = el("div.html-panel-head", {}, [
      el("div.titles", {}, [el("div.title", { text: title || program }), el("div.program", { text: program })]),
      close,
    ]);
    const card = el(`section.card.html-panel.${where}`, { "aria-label": title || program, "data-owner": owner, "data-id": id },
                    [head, panel.element]);
    let element = card;
    if (where === "sheet") {
      card.style.width = `min(${width}px, calc(100vw - 48px))`;
      panel.element.style.height = `min(${height}px, calc(100vh - 140px))`;
      element = el("div.sheet.html-sheet", {}, [card]);
      document.body.append(element);
    } else {
      this.column.append(card);
      this.column.hidden = false;
    }
    this.#shown.set(`${owner} ${id}`, { element, panel });
  }

  /** Hides `owner`'s panel `id`, or all of its panels without one. */
  hide({ owner, id }) {
    for (const key of [...this.#shown.keys()]) {
      const [shownOwner, shownId] = [key.slice(0, key.indexOf(" ")), key.slice(key.indexOf(" ") + 1)];
      if (shownOwner === owner && (id === undefined || id === "" || shownId === id)) this.#remove(shownOwner, shownId);
    }
  }

  /** Sends `owner`'s panel `id` a message, if it shows. */
  post({ owner, id, message }) {
    this.#shown.get(`${owner} ${id}`)?.panel.post(message);
  }

  /** Every panel goes, as their programs did. */
  clear() {
    for (const key of [...this.#shown.keys()]) {
      const at = key.indexOf(" ");
      this.#remove(key.slice(0, at), key.slice(at + 1));
    }
  }

  #remove(owner, id) {
    const shown = this.#shown.get(`${owner} ${id}`);
    if (!shown) return;
    this.#shown.delete(`${owner} ${id}`);
    shown.panel.remove();
    shown.element.remove();
    this.column.hidden = this.column.childElementCount === 0;
  }
}
