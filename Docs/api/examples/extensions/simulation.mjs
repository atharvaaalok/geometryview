// A simulation viewer, as an extension inside GeometryView (ADR 0023, milestone X6). Built only on
// api/2, it proves what a simulation needs: a mesh of its own, coloured by a field through a
// colour map, with a legend; time steps, sending only the values once the mesh is set; and its
// controls in an HTML panel of its own.
//
// Its simulation is a demonstration, solved here as it plays: heat from a torch that wanders over
// a plate under the model, spreading and cooling. A viewer of real results would read them instead,
// from an origin its manifest lists, and draw its own mesh as this draws the plate.
//
// Until packages come (X7), run it from the page's console:
//   geometryViewExtensions.start({ id: "dev.geometryview.simulation", name: "Simulation", version: "1.0",
//     module: await (await fetch(".../simulation.mjs")).text() })

// The panel: its page, in the viewer's look (the --gv- variables), posting what the person does.
const kPanel = `<style>
  body { padding: 2px 0 2px; }
  .label { margin: 0 0 4px; font-size: var(--gv-text-xs); font-weight: 500; color: var(--gv-muted); letter-spacing: 0.04em; }
  .row { display: flex; align-items: center; gap: 6px; margin: 0 0 10px; }
  button { font: inherit; font-size: var(--gv-text-s); font-weight: 500; height: 26px; min-width: 26px; padding: 0 10px;
           border: var(--gv-line) solid var(--gv-ink); border-radius: 13px; background: var(--gv-sheet);
           color: var(--gv-ink); cursor: pointer; }
  button:hover { background: var(--gv-highlight); }
  button:active { transform: translate(1px, 1px); }
  button.on { background: var(--gv-ink); color: var(--gv-paper); }
  #play { min-width: 64px; }
  .readout { font-size: var(--gv-text-s); font-variant-numeric: tabular-nums; }
  input[type=range] { flex: 1; min-width: 0; margin: 0; accent-color: var(--gv-accent); }
  .maps { display: grid; grid-template-columns: 1fr 1fr; gap: 6px; }
  .maps button { display: flex; align-items: center; gap: 6px; height: 24px; padding: 0 8px; font-size: var(--gv-text-xs); }
  .swatch { flex: 1; height: 8px; border-radius: 4px; border: 1px solid var(--gv-ink); }
  label { display: flex; align-items: center; gap: 5px; font-size: var(--gv-text-s); white-space: nowrap; }
  input[type=checkbox] { margin: 0; accent-color: var(--gv-ink); }
</style>
<div class="label">TIME</div>
<div class="row">
  <button id="play">Play</button><button id="back" title="A step back">&lsaquo;</button><button id="on" title="A step on">&rsaquo;</button>
  <span class="readout" id="time">0.00 s</span>
</div>
<div class="row"><input id="step" type="range" min="0" max="0" value="0" aria-label="Step"></div>
<div class="label">COLOUR MAP</div>
<div class="row maps" id="maps"></div>
<div class="label">SHAPE</div>
<div class="row"><label><input type="checkbox" id="deform"> Deformed</label>
  <input id="scale" type="range" min="1" max="10" value="5" aria-label="How much"></div>
<div class="readout" id="peak"></div>
<script>
  const swatches = {
    inferno: "#000004, #420a68, #932667, #dd513a, #fca50a, #fcffa4",
    viridis: "#440154, #3b528b, #21918c, #5ec962, #fde725",
    coolwarm: "#3b4cc0, #8db0fe, #dddddd, #f49a7b, #b40426",
    grey: "#111111, #eeeeee",
  };
  const $ = (id) => document.getElementById(id);
  let state = null;
  for (const [map, colours] of Object.entries(swatches)) {
    const button = document.createElement("button");
    button.dataset.map = map;
    button.innerHTML = '<span></span><span class="swatch"></span>';
    button.firstChild.textContent = map;
    button.lastChild.style.background = "linear-gradient(90deg, " + colours + ")";
    button.onclick = () => geometryView.post({ map });
    $("maps").append(button);
  }
  $("play").onclick = () => geometryView.post({ playing: !state?.playing });
  $("back").onclick = () => geometryView.post({ step: Math.max(0, (state?.step ?? 0) - 1) });
  $("on").onclick = () => geometryView.post({ step: (state?.step ?? 0) + 1 });
  $("step").oninput = () => geometryView.post({ step: Number($("step").value) });
  $("deform").onchange = () => geometryView.post({ deform: $("deform").checked });
  $("scale").oninput = () => geometryView.post({ scale: Number($("scale").value) });
  geometryView.onmessage = (message) => {
    state = message;
    $("play").textContent = state.playing ? "Pause" : "Play";
    $("play").classList.toggle("on", state.playing);
    $("step").max = String(state.steps - 1);
    $("step").value = String(state.step);
    $("time").textContent = state.time.toFixed(2) + " s";
    $("deform").checked = state.deform;
    $("peak").textContent = "Hottest " + Math.round(state.peak) + " °C, at step " + (state.step + 1) + " of " + state.steps;
    for (const button of $("maps").children) button.classList.toggle("on", button.dataset.map === state.map);
  };
  geometryView.post({ ready: true });
</script>`;

const kSide = 81; // points along each edge of the plate
const kAmbient = 20; // °C
const kRange = [20, 360]; // the same each step, so a colour is the same temperature throughout
const kSteps = 600; // kept, to step back through
const kSecondsPerStep = 0.05;
const kTitle = "Temperature (°C)";

export async function activate(viewer) {
  const model = await viewer.request("describe").catch(() => ({ min: [-50, -50, -50], max: [50, 50, 50] }));
  const plate = makePlate(model.min, model.max);
  const heat = new Heat();
  const steps = [heat.step()];
  const state = { step: 0, playing: true, map: "inferno", deform: false, scale: 5 };
  let shape = ""; // the shape last drawn: flat, or deformed at a step and scale
  let drawing = false;
  let again = false;

  const told = () => viewer.request("html.post", { id: "controls", message: {
    ...state, steps: steps.length, time: state.step * kSecondsPerStep, peak: Math.max(...steps[state.step]) } })
    .catch(() => {});

  // Draws the step shown: its values alone while the plate keeps its shape, all of it once it
  // changes. One drawing at a time: a change while one is drawn is drawn after it.
  async function draw() {
    if (drawing) {
      again = true;
      return;
    }
    drawing = true;
    do {
      again = false;
      const values = steps[state.step];
      const wanted = state.deform ? `${state.step} ${state.scale}` : "flat";
      const mesh = { kind: "mesh", id: "plate",
                     field: { values: Array.from(values, (v) => Math.round(v * 10) / 10), map: state.map, range: kRange } };
      if (wanted !== shape) {
        mesh.positions = state.deform ? plate.deformed(values, state.scale) : plate.positions;
        mesh.triangles = plate.triangles;
      }
      await viewer.request("draw.set", { id: "simulation", items: [mesh,
        { kind: "legend", at: [340, 84], map: state.map, range: kRange, title: kTitle }] });
      shape = wanted;
      await told();
    } while (again);
    drawing = false;
  }

  viewer.on("html.message", ({ id, message }) => {
    if (id !== "controls") return;
    if (message.ready) told();
    if (typeof message.playing === "boolean") state.playing = message.playing;
    if (typeof message.map === "string") state.map = message.map;
    if (typeof message.deform === "boolean") state.deform = message.deform;
    if (Number.isFinite(message.scale)) state.scale = Math.min(10, Math.max(1, message.scale));
    if (Number.isFinite(message.step)) {
      state.playing = false;
      while (steps.length <= Math.min(message.step, kSteps - 1)) steps.push(heat.step());
      state.step = Math.min(steps.length - 1, Math.max(0, Math.round(message.step)));
    }
    draw();
  });
  // Closed, it comes back from its command; the toolbar's button runs it too.
  const show = () => viewer.request("html.show", { id: "controls", title: "Heat in the base plate", html: kPanel,
                                                    height: 232 });
  viewer.on("command", ({ command }) => { if (command === "panel") show(); });
  await viewer.request("commands.set", { commands: [{ id: "panel", title: "Show the simulation's controls",
                                                       toolbar: "palette" }] });
  await show();
  await draw();
  await viewer.request("camera.frame", { box: { min: plate.min, max: model.max } }).catch(() => {});

  // Plays at most a step a frame, and no faster than each is drawn; activate returns meanwhile.
  setInterval(() => {
    if (!state.playing || drawing) return;
    if (state.step + 1 >= steps.length && steps.length < kSteps) steps.push(heat.step());
    state.step = (state.step + 1) % steps.length;
    draw();
  }, 1000 / 30);
}

// The plate: a square grid under the model, half again as wide, in the model's units.
function makePlate(min, max) {
  const size = [0, 1, 2].map((a) => max[a] - min[a]);
  const span = Math.max(size[0], size[1], 1) * 1.5;
  const centre = [(min[0] + max[0]) / 2, (min[1] + max[1]) / 2];
  const height = Math.max(size[2], span * 0.25);
  const z = min[2] - height * 0.25;
  const bulge = height * 0.04; // per unit of scale, at the hottest
  const positions = [];
  for (let j = 0; j < kSide; ++j) {
    for (let i = 0; i < kSide; ++i) {
      positions.push(centre[0] + (i / (kSide - 1) - 0.5) * span, centre[1] + (j / (kSide - 1) - 0.5) * span, z);
    }
  }
  const triangles = [];
  for (let j = 0; j + 1 < kSide; ++j) {
    for (let i = 0; i + 1 < kSide; ++i) {
      const a = j * kSide + i;
      triangles.push(a, a + 1, a + kSide + 1, a, a + kSide + 1, a + kSide);
    }
  }
  return {
    positions, triangles,
    min: [centre[0] - span / 2, centre[1] - span / 2, z - bulge * 10],
    // Swollen where it is hot, as metal is: up, and more as `scale` is.
    deformed(values, scale) {
      const moved = positions.slice();
      for (let k = 0; k < values.length; ++k) {
        moved[k * 3 + 2] += bulge * scale * (values[k] - kAmbient) / (kRange[1] - kAmbient);
      }
      return moved;
    },
  };
}

// Heat on the plate, by finite differences: a torch wandering over it, the plate conducting and
// cooling to the air. A step is twelve small ones.
class Heat {
  #t = 0;
  #now = new Float32Array(kSide * kSide).fill(kAmbient);
  #next = new Float32Array(kSide * kSide);

  step() {
    const n = kSide;
    for (let s = 0; s < 12; ++s) {
      this.#t += 1;
      const a = this.#t * 0.0021;
      const cx = (n - 1) / 2 + Math.cos(a) * n * 0.28;
      const cy = (n - 1) / 2 + Math.sin(a * 1.7) * n * 0.22;
      const T = this.#now;
      for (let j = 0; j < n; ++j) {
        for (let i = 0; i < n; ++i) {
          const k = j * n + i;
          const around = T[j * n + Math.max(0, i - 1)] + T[j * n + Math.min(n - 1, i + 1)] +
                         T[Math.max(0, j - 1) * n + i] + T[Math.min(n - 1, j + 1) * n + i];
          const dx = i - cx;
          const dy = j - cy;
          this.#next[k] = T[k] + 0.22 * (around - 4 * T[k]) + 8 * Math.exp(-(dx * dx + dy * dy) / 13.5) -
                          0.0025 * (T[k] - kAmbient);
        }
      }
      [this.#now, this.#next] = [this.#next, this.#now];
    }
    return this.#now.slice();
  }
}
