# GeometryView

**See inside your CAD models, and a whole folder of them at once.** STEP and STL, in your browser,
on a Mac, on your phone, and from your AI apps.

<img src="https://raw.githubusercontent.com/atharvaaalok/geometryview/v0.17.2/Docs/media/fig1-light.webp" width="680" alt="A turbofan cut along its axis, six stages numbered, in a drafting frame">

## View a model

```sh
npx geometryview part.step     # opens it in your browser
npx geometryview               # the viewer, with your folders and recent files
```

The viewer is served from your computer only (127.0.0.1), and your files never leave it. It needs a
browser with WebGPU: Chrome or Edge, or Safari 26 or later; on Linux it opens a Chrome window of its
own, with Vulkan on. Or use the hosted copy:
[geometryview.github.io](https://geometryview.github.io/).

Connect a folder and every part in it is drawn to scale, five ways: Plates, Sheet, Ladders, Atlas and
Catalogue.

<img src="https://raw.githubusercontent.com/atharvaaalok/geometryview/v0.17.2/Docs/media/plates-light.webp" width="680" alt="A folder of 124 parts as a poster, fifteen families each at its own scale">

## Use it from your AI app

```sh
claude mcp add geometryview -- npx -y geometryview --mcp     # Claude Code
codex mcp add geometryview -- npx -y geometryview --mcp      # Codex
```

Other apps take the same command, `npx -y geometryview --mcp`, in their MCP settings. Claude Desktop
installs it in one click from the `.mcpb` in the
[latest release](https://github.com/atharvaaalok/geometryview/releases/latest).

- `open_model` opens a file and sums it up.
- `get_structure` lists its assemblies and parts.
- `measure_model` measures it as drawn, in millimetres: a part's size, each of its faces (area,
  centre, kind of surface and, where flat, normal), and how far apart two parts are.
- `render_view` returns a picture: any view, any of six styles, sections at any angle, parts alone,
  and the triangles a model is tessellated into. With an
  [annotation layer](https://github.com/atharvaaalok/geometryview/blob/main/Docs/api/annotations-1.md) it tones the parts and faces the layer names,
  and can focus one of its items.
- `open_in_viewer` shows it to you, live. Without a model it opens the viewer empty, for you to
  open a file or connect a folder.
- `view_folder` pictures a whole folder on one contact sheet. It needs the native engine: the Claude
  Desktop extension for Mac, or a build from source.
- `run_command` lists the commands that programs connected to the viewer offer you, and runs one
  as you would.
- `search_extensions` finds extensions in your catalogues, and `install_extension` proposes one:
  the viewer shows you what it does, and you install it, or don't.
- `list_programs` and `start_program` show and start the programs your extensions run.

Your files stay on your computer. The pictures, part names and structure the tools return go to
your AI app, and from it to its provider.

## Add extensions

Extensions add to the viewer: styles, panels, simulation viewers, checkers. Find them on the
viewer's Extensions page, or from a terminal:

```sh
npx geometryview extensions search simulation
npx geometryview extensions install com.aalok.geometryview.simulation   # shows what it asks for, and asks you
npx geometryview extensions list
npx geometryview extensions update
npx geometryview extensions catalogue add https://example.com/catalogue.json
```

Each is checked before it is installed, and the viewer runs its code in a sandbox of its own, with
no network but the addresses it listed and you saw. One that runs a program beside the viewer says
so, and which command, before you install it.

```sh
npx geometryview programs list                 # the programs your extensions run, and their state
npx geometryview programs start com.example.linter
npx geometryview programs add ./linter.json    # a program of your own, from its description
```

To keep a launcher running for programs from when you log in, install GeometryView (npx's copy
may be cleared), then turn the service on: a LaunchAgent on a Mac, a systemd user service on Linux.

```sh
npm install -g geometryview
geometryview service on        # service off takes it away; service status says whether it runs
```

`--help` after any of them says what it takes.

## Put the viewer on your own site

This package's `web/` folder is the whole viewer in a browser, ready for any static host, GitHub
Pages among them: copy it, as it is, into a folder of its own, as `/viewer/`. A link opens a model
from your site with its annotation layers and an item in focus, and your own pages can show it
inside them:

```html
<iframe src="/viewer/?embed=1&import=/examples/bracket.step&layer=/examples/bracket.annotations.json&focus=n1"
        title="bracket.step, in 3D" style="width: 100%; height: 520px; border: 0"></iframe>
```

Models and layers come from your own site alone, and only your own site's pages can frame it. In a
small frame, add `card=folded`: the focused item's card shows its title alone until the person opens
it. See [Docs/api/links.md](https://github.com/atharvaaalok/geometryview/blob/main/Docs/api/links.md).

## Drive it from your own programs

While `npx geometryview` runs, a program on your computer can open models in the viewer, mark parts
and faces with layers of its own, move the camera, and hear what you select and click. Programs
connect over the [GeometryView protocol](https://github.com/atharvaaalok/geometryview/blob/main/Docs/api/protocol-1.md)
(a preview), with a token only your own programs can read. No website can connect, and the viewer
lists each program connected, with Disconnect. On a Mac with the GeometryView app, 0.8 or later,
models open in the app; `where: "browser"` opens them in your browser instead.

```js
import { connect } from "geometryview/client/index.mjs";

const viewer = await connect({ client: { name: "my-tool", version: "1.0.0" } });
await viewer.request("open", { path: "/models/gearbox.step" });
viewer.on("pick", (pick) => console.log(pick.name, pick.point));
await viewer.subscribe(["pick"]);
```

Types for TypeScript come with it (`client/index.d.mts`). A Python client with no dependencies,
and examples, are in
[Launcher/client](https://github.com/atharvaaalok/geometryview/tree/main/Launcher/client): review
pins saved beside the model, and a measuring tool built on clicks.

**To build on GeometryView, start with
[Docs/EXTENDING.md](https://github.com/atharvaaalok/geometryview/blob/main/Docs/EXTENDING.md):**
annotation layers, programs, commands and panels, extensions of your own and the catalogues that
share them, and checking a layer in every view, style and size its users might see it in.

To cite GeometryView in research, use its DOI, 10.5281/zenodo.24295273, with BibTeX in its
[CITATION.cff](https://github.com/atharvaaalok/geometryview/blob/main/CITATION.cff).

More, including the Mac app and the iPhone:
[github.com/atharvaaalok/geometryview](https://github.com/atharvaaalok/geometryview). MIT licensed.
