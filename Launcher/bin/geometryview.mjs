#!/usr/bin/env node
// geometryview [file]      serves the viewer on this machine and opens it in the browser, with the
//                          file if one is given
// geometryview --no-open [file]
//                          serves it and prints its address, to open in any browser, such as an
//                          AI app's own; the file opens in the first page to load it
// geometryview --mcp       runs the tool server that AI apps start (Claude, Codex, ChatGPT)
// geometryview annotate-check <layer.json> <model> [--golden DIR [--approve]] [flags]
//                          holds an annotation layer to what GeometryView holds its own to, in
//                          every picture its users might see it in (Docs/EXTENDING.md)
// geometryview extensions add <folder> [--link] | list | enable | disable | remove <id>
// geometryview extensions search [words] | install <id> [--catalogue <url>] [--yes] | update [<id>]
// geometryview extensions catalogues | catalogue add <url> | catalogue remove <url>
//                          find and install from catalogues (Docs/api/catalogues.md)
// geometryview programs add <description.json> | list | start | stop | remove <id>
//                          the person's packages and programs (Docs/api/packages.md)
// geometryview service on | off | status
//                          keeps a launcher running from when the person logs in
// geometryview --service   the launcher the service runs: it waits while another holds the port
//
// geometryview --version  its version; --help, and <group> --help, what it takes
//
// The viewer is at http://127.0.0.1:47700, so the browser keeps its library from one run to the
// next. If GeometryView is already running there, the browser is opened at it. --port N, or
// GEOMETRYVIEW_PORT, chooses another port. An argument it doesn't take is an error, and nothing
// starts.

import { parseArguments } from "../src/cli.mjs";
import { command, usage } from "../src/commands.mjs";
import { serve } from "../src/mcp.mjs";
import { annotateCheck } from "../src/native.mjs";
import { linkToPage, openBrowser, openInPage, preferredPort, viewerServer } from "../src/page.mjs";
import { instructions, tools } from "../src/tools.mjs";
import { kVersion, viewerAt } from "../src/web.mjs";

// Stopped by a signal, the launcher still exits as a program does, so it takes back run.json,
// which tells programs where it was.
for (const [signal, code] of [["SIGINT", 130], ["SIGTERM", 143], ["SIGHUP", 129]]) {
  process.once(signal, () => process.exit(code));
}

const asked = parseArguments(process.argv.slice(2));
if (asked.port !== null && asked.port !== undefined) process.env.GEOMETRYVIEW_PORT = asked.port;

if (asked.error) {
  process.stderr.write(`${asked.error}\n`);
  process.exitCode = 2;
} else if (asked.mode === "group-help") {
  (asked.asked ? process.stdout : process.stderr).write(`${usage[asked.group]}\n`);
  process.exitCode = asked.asked ? 0 : 1;
} else if (asked.mode === "group") {
  process.exitCode = await command(asked.group, asked.args);
} else if (asked.mode === "version") {
  process.stdout.write(`geometryview ${kVersion}\n`);
} else if (asked.mode === "service") {
  // Kept running by the login item: it serves once the port is free, as another launcher may hold
  // it for now, and runs until stopped.
  const port = preferredPort();
  while (await viewerAt(port)) await new Promise((done) => setTimeout(done, 10_000));
  const viewer = await viewerServer();
  process.stdout.write(`${new Date().toISOString()} GeometryView is at ${viewer.address}/\n`);
} else if (asked.mode === "annotate-check") {
  try {
    process.exitCode = await annotateCheck(asked.args);
  } catch (error) {
    process.stderr.write(`${error.message}\n`);
    process.exitCode = 1;
  }
} else if (asked.mode === "mcp") {
  serve(tools, instructions);
} else if (asked.mode === "help") {
  process.stdout.write("usage: geometryview [--port N] [--no-open] [file] | --mcp | --version | " +
                       "annotate-check <layer.json> <model> [--golden DIR [--approve]] |\n" +
                       "       extensions add <folder> [--link] | list | enable | disable | remove <id> |\n" +
                       "       extensions search [words] | install <id> [--catalogue <url>] [--yes] | update [<id>] |\n" +
                       "       extensions catalogues | catalogue add <url> | catalogue remove <url> |\n" +
                       "       programs add <description.json> | list | start | stop | remove <id> |\n" +
                       "       service on | off | status\n");
} else {
  const { file, open: launch } = asked;
  const port = preferredPort();
  if (port !== 0 && (await viewerAt(port))) {
    const address = `http://127.0.0.1:${port}/`;
    process.stdout.write(`GeometryView is already running at ${address}\n`);
    if (file) {
      process.stdout.write("Open the file there, by dragging it onto the page or with ⌘O, or stop " +
                           "that viewer and run this again.\n");
    }
    if (launch) await openBrowser(address);
  } else if (!launch) {
    const viewer = await viewerServer();
    process.stdout.write(`GeometryView is at ${viewer.url}\nOpen that address in a browser. ` +
                         "Press Ctrl-C to stop.\n");
    if (file) {
      try {
        await linkToPage(file);
      } catch (error) {
        process.stderr.write(`${error.message}\n`);
      }
    }
  } else {
    const viewer = await viewerServer();
    process.stdout.write(`GeometryView is at ${viewer.address}/\nPress Ctrl-C to stop.\n`);
    if (file) {
      try {
        await openInPage(file);
      } catch (error) {
        process.stderr.write(`${error.message}\n`);
      }
    } else {
      await openBrowser(viewer.url);
    }
  }
}
