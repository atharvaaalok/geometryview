// A simulation viewer, as an extension inside GeometryView (ADR 0023, milestones X6 and X7): a
// package, this folder, with its manifest (geometryview-extension.json). Built only on api/2, it
// proves what a simulation needs: a mesh of its own, coloured by a field through a colour map, with
// a legend; time steps, sending only the values once the mesh is set; and its controls in an HTML
// panel its manifest lists (panel.html).
//
// Its simulation is a demonstration, solved here as it plays: heat from a torch that wanders over
// a plate under the model, spreading and cooling. A viewer of real results would read them instead,
// from an origin its manifest lists, or from its package with package.read, and draw its own mesh
// as this draws the plate.
//
// Add it with: geometryview extensions add Docs/api/examples/extensions/simulation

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
  const show = () => viewer.request("html.show", { id: "controls", height: 232 });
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
