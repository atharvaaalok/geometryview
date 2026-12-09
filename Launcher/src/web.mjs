// The viewer, served to this machine only: the page and its engine with cross-origin isolation, the
// model files the AI app asked to show, and the bridge to the page.
//
// Every request must name this server by its loopback address, which shuts out DNS rebinding;
// model files and the bridge need the page's token, and the bridge the page's own origin, so
// another site in the same browser can neither read a file nor drive the viewer. Programs that
// drive the viewer connect to /client, which refuses any request with an Origin, as every
// browser's carries one, and present the token run.json holds (clients.mjs). The Mac app joins as a
// viewer at /viewer, through its network service, with the same token and no Origin either.

import { randomBytes } from "node:crypto";
import { createReadStream, existsSync, readFileSync, watch } from "node:fs";
import { stat } from "node:fs/promises";
import { createServer } from "node:http";
import { basename, dirname, extname, join, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import { Bridge } from "./bridge.mjs";
import { Catalogues, extensionCalls } from "./catalogues.mjs";
import { Clients } from "./clients.mjs";
import { Packages } from "./packages.mjs";
import { pageToken, writeRunFile } from "./run-file.mjs";
import { Runner } from "./runner.mjs";
import { shared } from "./shared.mjs";
import { acceptWebSocket } from "./websocket.mjs";

const { kDefaultCatalogue } = await import(shared("api/catalogue.js"));
const { outsideFor, platformKey } = await import(shared("api/manifest.js"));

const here = dirname(fileURLToPath(import.meta.url));

const kTypes = {
  ".html": "text/html; charset=utf-8", ".js": "text/javascript", ".mjs": "text/javascript",
  ".css": "text/css", ".wasm": "application/wasm", ".json": "application/json",
  ".ttf": "font/ttf", ".svg": "image/svg+xml", ".png": "image/png", ".ico": "image/x-icon",
  ".webmanifest": "application/manifest+json",
};

/// The port the viewer prefers: always the same, so the page's origin, and with it the library
/// and look the browser keeps for it, are the same from one run to the next.
export const kDefaultPort = 47700;

/// What the identity route answers, so a second launcher can tell this one holds the port.
const kIdentity = JSON.stringify({ name: "geometryview" });

/// Whether a GeometryView viewer already answers on `port`.
export async function viewerAt(port) {
  try {
    const answer = await fetch(`http://127.0.0.1:${port}/geometryview.json`,
                               { signal: AbortSignal.timeout(1000) });
    return answer.ok && (await answer.json()).name === "geometryview";
  } catch {
    return false;
  }
}

/// Where the viewer's files are, as URL prefixes and folders: GEOMETRYVIEW_WEB_DIR; else, in the
/// repository, its sources and builds, so an edit shows at once; else the copy packed beside this
/// package.
export function viewerMounts() {
  const root = join(here, "../..");
  const packed = [process.env.GEOMETRYVIEW_WEB_DIR,
                  existsSync(join(root, "Web/viewer/index.html")) ? null : join(here, "../web")];
  for (const directory of packed.filter(Boolean)) {
    if (existsSync(join(directory, "index.html"))) return [["/", directory]];
  }
  return [
    ["/build/", join(root, "build/wasm-webgpu/Engine")],
    ["/fonts/", join(root, "ThirdParty/ibm-plex-mono")],
    ["/occt/", join(root, "build/wasm-release/Import")],
    ["/occt-threads/", join(root, "build/wasm-threads/Import")],
    ["/", join(root, "Web/viewer")],
  ];
}

// The viewer's pages run on their own, never in another page's frame, unless the address asks for
// the viewer embedded (embed=1): then pages of its own origin alone may frame it. The frames
// extensions run and show panels in are the viewer's own to frame, and a panel's asks for no names
// to be looked up ahead of it.
const kFramed = new Set(["extension-frame.html", "extension-panel.html"]);
function pageHeaders(file, url) {
  if (extname(file) !== ".html") return {};
  if (!kFramed.has(basename(file))) {
    const embed = url.searchParams.get("embed") === "1";
    return { "Content-Security-Policy": embed ? "frame-ancestors 'self'" : "frame-ancestors 'none'",
             "X-Frame-Options": embed ? "SAMEORIGIN" : "DENY" };
  }
  return basename(file) === "extension-panel.html" ? { "X-DNS-Prefetch-Control": "off" } : {};
}

/// This package's version.
export const kVersion = JSON.parse(readFileSync(join(here, "../package.json"), "utf8")).version;

/// Starts the server on 127.0.0.1. Returns { url, port, token, bridge, clients, grant(path),
/// close() }. With `home` (run-file.mjs), the page's token is the one kept there, and, if
/// `runFile`, run.json tells programs where to connect. `launch(url)` opens a page for a client
/// when none is connected; `opened(path, add)` hears of each file a client opened.
/// `extensionsOff`, for a viewer that runs no extensions, is why, and what to do: what a page's
/// calls for its Extensions page answer, and a page is told as it connects.
export async function startViewer({ port = 0, home = null, runFile = false, launch, launchApp = null,
                                     renderNative = null, opened, extensionsOff = null,
                                     defaultCatalogue = process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE ?? kDefaultCatalogue }
                                   = {}) {
  const token = home ? pageToken(home) : randomBytes(16).toString("hex");
  const clientToken = randomBytes(16).toString("hex");
  let removeRunFile = () => {};
  const mounts = viewerMounts();
  const grants = new Map(); // id to an absolute path the AI app asked to show
  const bridge = new Bridge();
  const headers = {
    "Cross-Origin-Opener-Policy": "same-origin",
    "Cross-Origin-Embedder-Policy": "require-corp",
    "Cross-Origin-Resource-Policy": "same-origin",
    "X-Content-Type-Options": "nosniff",
    "Cache-Control": "no-cache",
  };
  let address = "";
  // Bodies go chunked, with their size apart. Safari, like any WebKit, holds back a body whose
  // length it knows and hands it to the page some 80 ms at a time, so a cache file meant to stream
  // into GPU buffers arrived in pieces of up to its whole size, late. A HEAD answer has no body to
  // hold back.
  const sized = (request, size) =>
    request.method === "HEAD" ? { "Content-Length": size } : { "GeometryView-Size": size };
  // Sends a file, or the one range of it a request asks for, as the page reads a triangle's number
  // from a cache file or its corners from an STL file.
  const send = (request, response, path, size, fields) => {
    const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
    const start = range ? Number(range[1]) : 0;
    const end = range ? Math.min(size - 1, range[2] === "" ? size - 1 : Number(range[2])) : size - 1;
    if (range && start <= end) {
      response.writeHead(206, { ...headers, ...fields, "Content-Length": end - start + 1,
                                "Content-Range": `bytes ${start}-${end}/${size}` });
      if (request.method === "HEAD") response.end();
      else createReadStream(path, { start, end }).pipe(response);
      return;
    }
    if (range) {
      response.writeHead(416, { ...headers, "Content-Range": `bytes */${size}` }).end();
      return;
    }
    response.writeHead(200, { ...headers, ...sized(request, size), ...fields });
    if (request.method === "HEAD") response.end();
    else createReadStream(path).pipe(response);
  };
  const ours = (request) => {
    const host = request.headers.host ?? "";
    return host === `127.0.0.1:${server.address().port}` || host === `localhost:${server.address().port}`;
  };

  // What goes wrong in answering is that request's alone: answered 400, and the launcher runs on.
  const server = createServer((request, response) => answer(request, response).catch(() => {
    if (!response.headersSent) response.writeHead(400, headers).end();
    else response.destroy();
  }));
  const answer = async (request, response) => {
    if (!ours(request)) {
      response.writeHead(421).end();
      return;
    }
    const url = new URL(request.url, address);
    if (request.method !== "GET" && request.method !== "HEAD") {
      response.writeHead(405, headers).end();
      return;
    }
    if (url.pathname === "/geometryview.json") {
      response.writeHead(200, { ...headers, "Content-Type": "application/json" }).end(kIdentity);
      return;
    }
    // A model file the AI app asked to show.
    if (url.pathname.startsWith("/file/")) {
      const path = grants.get(url.pathname.slice("/file/".length));
      if (url.searchParams.get("token") !== token || !path) {
        response.writeHead(403, headers).end();
        return;
      }
      try {
        const info = await stat(path);
        send(request, response, path, info.size, { "Content-Type": "application/octet-stream",
                                                   "Last-Modified": info.mtime.toUTCString() });
      } catch {
        response.writeHead(404, headers).end();
      }
      return;
    }
    const path = url.pathname === "/" ? "/index.html" : url.pathname;
    const [prefix, directory] = mounts.find(([p]) => path.startsWith(p));
    let file = null;
    try {
      file = resolve(directory, decodeURIComponent(path.slice(prefix.length)));
    } catch {
      // a path that isn't percent-encoded text
    }
    if (!file || !file.startsWith(resolve(directory) + sep)) {
      response.writeHead(400, headers).end();
      return;
    }
    try {
      const info = await stat(file);
      if (!info.isFile()) throw new Error("not a file");
      send(request, response, file, info.size,
           { "Content-Type": kTypes[extname(file)] ?? "application/octet-stream", ...pageHeaders(file, url) });
    } catch {
      response.writeHead(404, headers).end();
    }
  };

  server.on("upgrade", (request, socket) => {
    const url = new URL(request.url, address || "http://127.0.0.1");
    // A program: no browser's request, which always carries an Origin. Its token comes in hello.
    if (ours(request) && url.pathname === "/client" && request.headers.origin === undefined) {
      const connection = acceptWebSocket(request, socket, { maxMessage: 16 << 20 });
      if (connection) clients.attach(connection);
      return;
    }
    // An extension inside a page this launcher opened: the page connects it, from its own origin
    // with its token, as it connects the bridge, and says hello for it.
    if (ours(request) && url.pathname === "/inside" && url.searchParams.get("token") === token &&
        request.headers.origin === address) {
      const connection = acceptWebSocket(request, socket);
      if (connection) clients.attach(connection, { inside: true });
      return;
    }
    // The Mac app, through its network service: no browser's request either, and the same token.
    // Its answers carry pictures, so a message may be larger.
    if (ours(request) && url.pathname === "/viewer" && request.headers.origin === undefined) {
      const connection = acceptWebSocket(request, socket, { maxMessage: 64 << 20 });
      if (connection) clients.attachViewer(connection);
      return;
    }
    if (!ours(request) || url.pathname !== "/bridge" || url.searchParams.get("token") !== token ||
        request.headers.origin !== address) {
      socket.end("HTTP/1.1 403 Forbidden\r\n\r\n");
      return;
    }
    const connection = acceptWebSocket(request, socket);
    if (connection) bridge.attach(connection);
  });

  await new Promise((done, fail) => {
    server.once("error", fail);
    server.listen(port, "127.0.0.1", done);
  });
  address = `http://127.0.0.1:${server.address().port}`;
  const grant = (path) => {
    const id = `${randomBytes(8).toString("hex")}/${encodeURIComponent(basename(path))}`;
    grants.set(id, resolve(path));
    return `/file/${id}?token=${token}`;
  };
  // The person's packages (ADR 0023, decision 7), run by the launcher programs find, the one
  // that writes run.json: their programs started, their extensions run in its viewer.
  const packages = home && runFile ? new Packages(home, { version: kVersion }) : null;
  const runner = packages ? new Runner({ packages, home, port: server.address().port }) : null;
  // Catalogues, and the person's Extensions page in a viewer, which alone installs from them; the
  // person's programs (an AI app's tools) search them, and propose installs the person confirms.
  const platform = platformKey(process.platform, process.arch);
  const catalogues = packages ? new Catalogues({ home, packages, version: kVersion, platform, defaultCatalogue }) : null;
  const calls = catalogues ? extensionCalls({ packages, catalogues, runner, platform }) : {};
  bridge.oncall = (method, params) => {
    // Its packages are another launcher's: every call says why, as the page shows it.
    if (extensionsOff) throw Object.assign(new Error(extensionsOff), { code: -32005 });
    if (!Object.hasOwn(calls, method)) throw Object.assign(new Error(`The launcher does not know ${method}.`), { code: -32601 });
    return calls[method](params);
  };
  // And each page that connects is told so, once.
  if (extensionsOff) {
    const told = new WeakSet();
    bridge.onchange = () => {
      for (const page of bridge.pages.filter((p) => !told.has(p))) {
        told.add(page);
        bridge.tell(page, "notice", { text: extensionsOff, seconds: 30 });
      }
    };
  }
  const methods = catalogues ? {
    "extensions.search": calls["extensions.search"],
    "extensions.list": calls["extensions.list"],
    "extensions.catalogues": calls["extensions.catalogues"],
    // Shows the install sheet in the viewer, which answers once the person chose.
    "extensions.propose": async (params) => {
      if (typeof params.id !== "string" || params.id.length === 0) throw new Error("Which package: its id.");
      // With no viewer open, the person's browser opens one to ask in.
      if (bridge.pages.length === 0) await launch?.(`${address}/?token=${token}`);
      return bridge.request("extensions.propose", { id: params.id, ...(typeof params.catalogue === "string"
        ? { catalogue: params.catalogue } : {}) }, { timeoutMs: 10 * 60_000 });
    },
    // An AI app asks to start a program. One the person starts themselves (`start: "asked"`),
    // or stopped, or that ended or failed, starts only once they say so in the viewer; another,
    // waiting for a model or starting again, starts as it would anyway.
    "programs.propose": async (params) => {
      const id = String(params.id ?? "");
      const program = runner?.list().find((p) => p.id === id);
      if (!program) throw new Error(`There is no package ${id} installed that runs a program here.`);
      if (program.state !== "running" &&
          (program.start === "asked" || ["stopped", "exited", "failed"].includes(program.state))) {
        const outside = outsideFor(packages.get(id).manifest, platform);
        if (bridge.pages.length === 0) await launch?.(`${address}/?token=${token}`);
        const answer = await bridge.request("programs.propose", {
          id, name: program.name, command: [outside.command, ...(outside.args ?? [])].join(" "),
        }, { timeoutMs: 10 * 60_000 });
        if (answer?.started !== true) return { started: false, programs: runner.list() };
      }
      if (program.state !== "running") await runner.start(id);
      return { started: true, programs: runner.list() };
    },
  } : {};
  const clients = new Clients({ bridge, token: clientToken, version: kVersion, grant,
                                launch: async () => launch?.(`${address}/?token=${token}`), launchApp, renderNative,
                                opened: (source, add) => {
                                  opened?.(source, add);
                                  runner?.modelOpened();
                                },
                                home, packages, runner, methods });
  // What the viewer shows of each program, its state, follows it.
  if (runner) runner.onchange = () => clients.programsChanged();
  // Taken back as the launcher exits, as programs would otherwise find a launcher gone.
  const onExit = () => {
    removeRunFile();
    runner?.close();
  };
  process.once("exit", onExit);
  if (home && runFile) {
    removeRunFile = writeRunFile(home, { port: server.address().port, token: clientToken, version: kVersion });
  }
  // Extensions inside run in one viewer, the one requests go to: told which, it starts and stops
  // them to match, and one no longer it is told to stop them all.
  let runs = null;
  const insidePackages = () => packages.list().filter((entry) => entry.enabled && entry.manifest?.inside).flatMap((entry) => {
    try {
      // One the person added from a folder of their own, not from a catalogue, may reach an address
      // on this computer or its network, as it develops.
      return [{ id: entry.id, name: entry.manifest.name, version: entry.version,
                module: packages.read(entry.id, entry.manifest.inside.module, 8 << 20).toString("utf8"),
                permissions: { network: entry.manifest.permissions.network }, own: !entry.catalogue }];
    } catch {
      return []; // its module went since: it runs once it is back
    }
  });
  // Their styles, data alone, for the look card: `<id>/<file>` and the file's text.
  const packageStyles = () => packages.list().filter((entry) => entry.enabled && entry.manifest).flatMap((entry) =>
    entry.manifest.contributes.styles.flatMap((path) => {
      try {
        return [{ key: `${entry.id}/${path}`, json: packages.read(entry.id, path, 64 << 10).toString("utf8") }];
      } catch {
        return [];
      }
    }));
  // Styles are data, which every viewer lists; code runs in the newest alone, and the others none.
  const tellViewer = () => {
    runs = bridge.newest;
    const styles = packageStyles();
    const inside = runs ? insidePackages() : [];
    for (const page of bridge.pages) {
      bridge.tell(page, "extensions.run", { packages: page === runs ? inside : [], styles });
    }
  };
  let watcher = null;
  let changing = null;
  if (packages) {
    bridge.onchange = () => {
      if (bridge.newest !== runs) tellViewer();
    };
    // The person added, enabled or took a package away, with the CLI or by hand.
    try {
      watcher = watch(home, (event, name) => {
        if (name !== "extensions.json") return;
        clearTimeout(changing);
        changing = setTimeout(() => {
          runner.reconcile();
          clients.watchChanged();
          clients.programsChanged();
          if (runs) tellViewer();
        }, 150);
      });
    } catch {
      // no watching here: packages added while it runs wait for the next
    }
    runner.reconcile();
  }
  return {
    url: `${address}/?token=${token}`,
    address,
    port: server.address().port,
    token,
    clientToken,
    bridge,
    clients,
    packages,
    runner,
    catalogues,
    extensionsOff,
    /// Lets the page fetch `path`, and returns where: a URL on this server.
    grant,
    close() {
      process.off("exit", onExit);
      removeRunFile();
      clearTimeout(changing);
      watcher?.close();
      runner?.close();
      catalogues?.close();
      clients.close();
      bridge.close();
      return new Promise((done) => server.close(done));
    },
  };
}
