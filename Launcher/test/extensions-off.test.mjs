// A launcher that finds its port held serves its viewer on a spare one, which runs no extensions: it
// says so, why, and what to do, wherever the person or an AI app would look for them. The Extensions
// page's calls, a page that connects, and the AI app's tools for extensions and programs.

import { mkdtempSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import assert from "node:assert/strict";

// Never the person's own ~/.geometryview, and nothing fetched from off this computer.
const home = mkdtempSync(join(tmpdir(), "geometryview-off-"));
process.env.GEOMETRYVIEW_HOME = home;
process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE = "http://127.0.0.1:9/geometryview-catalogue.json";
const { viewerServer } = await import("../src/page.mjs");
const { tools } = await import("../src/tools.mjs");

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
const until = async (check, ms = 2000) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (check()) return true;
    await sleep(5);
  }
  return check();
};

// Something that isn't GeometryView, on a port of its own: it answers everything 404.
async function holdPort() {
  const server = createServer((request, response) => response.writeHead(404).end());
  server.on("upgrade", (request, socket) => socket.end("HTTP/1.1 404 Not Found\r\n\r\n"));
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  return server;
}

// A page as the bridge sees one: what the launcher tells it, and the answers to its calls.
function fakePage(bridge) {
  const told = [];
  const replies = new Map();
  let next = 1;
  const connection = {
    send(text) {
      const message = JSON.parse(text);
      if (message.reply !== undefined) replies.set(message.reply, message);
      else told.push(message);
    },
    close() {
      connection.onclose?.();
    },
  };
  bridge.attach(connection);
  const call = async (method, params = {}) => {
    const id = next++;
    connection.onmessage(JSON.stringify({ call: id, method, params }));
    await until(() => replies.has(id));
    return replies.get(id);
  };
  return { connection, told, call };
}

// What a tool answers, as text, or what it threw.
async function said(name, args = {}) {
  try {
    return (await tools.find((tool) => tool.name === name).call(args)).map((part) => part.text).join("\n");
  } catch (error) {
    return `threw: ${error.message}`;
  }
}

// Everything that would show extensions or programs says `reason`.
async function sayWhy(viewer, reason) {
  const page = fakePage(viewer.bridge);
  for (const method of ["extensions.list", "extensions.search", "extensions.catalogues", "extensions.start"]) {
    const answer = await page.call(method, { query: "" });
    assert.equal(answer.code, -32005, `${method}: ${answer.error}`);
    assert.match(answer.error, reason, method);
  }
  // Said once, as the page connects.
  assert.ok(await until(() => page.told.some((m) => m.method === "notice")));
  const notices = page.told.filter((m) => m.method === "notice");
  assert.equal(notices.length, 1);
  assert.match(notices[0].params.text, reason);
  for (const [name, args] of [["list_programs"], ["run_command"], ["search_extensions"], ["install_extension", { id: "com.example.check" }],
                              ["start_program", { id: "com.example.check" }]]) {
    assert.match(await said(name, args), reason, name);
  }
  page.connection.close();
}

test("another program on the port: extensions are off here, and everything says so", async () => {
  const held = await holdPort();
  const port = held.address().port;
  process.env.GEOMETRYVIEW_PORT = String(port);
  try {
    const viewer = await viewerServer();
    assert.notEqual(viewer.port, port);
    await sayWhy(viewer, new RegExp(`^Extensions are off in this viewer: another program holds port ${port}\\b.*Quit`));
    await viewer.close();
  } finally {
    held.close();
    delete process.env.GEOMETRYVIEW_PORT;
  }
});

test("another GeometryView on the port: it is named, with its address to use instead", async () => {
  const held = await holdPort();
  const port = held.address().port;
  process.env.GEOMETRYVIEW_PORT = String(port);
  // run.json names the port, and a process that runs.
  writeFileSync(join(home, "run.json"), JSON.stringify({ port, token: "0".repeat(32), pid: process.pid, version: "0.14.0" }));
  try {
    const viewer = await viewerServer();
    assert.notEqual(viewer.port, port);
    const address = `http://127.0.0.1:${port}/`.replace(/[.]/g, "\\.");
    await sayWhy(viewer, new RegExp(`^Extensions are off in this viewer: another GeometryView \\(process ${process.pid}\\) ` +
                                    `holds port ${port}.*Quit that GeometryView, or the AI app running it.*open ${address}`));
    await viewer.close();
  } finally {
    held.close();
    delete process.env.GEOMETRYVIEW_PORT;
  }
});
