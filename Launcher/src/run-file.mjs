// What a running launcher tells programs on this computer, in a folder only the person can read
// (Docs/api/protocol-1.md, "Who may connect"): ~/.geometryview, or GEOMETRYVIEW_HOME.
//
//   run.json     { port, token, pid, version }: where clients connect, and the token they present.
//                Made anew by each launcher that holds the preferred port; taken away when it stops.
//   page-token   the token the viewer's page presents to the bridge, kept from one run to the next
//                so a page left open joins the launcher again once it restarts.

import { randomBytes } from "node:crypto";
import { chmodSync, mkdirSync, readFileSync, renameSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";

/// The folder: GEOMETRYVIEW_HOME, else ~/.geometryview.
export function runHome() {
  return process.env.GEOMETRYVIEW_HOME ?? join(homedir(), ".geometryview");
}

// The folder, made if need be, readable by its owner alone. Refuses one anyone else can write to or
// that is someone else's, as a token kept there would not be the person's alone.
function ownFolder(home) {
  mkdirSync(home, { recursive: true, mode: 0o700 });
  const info = statSync(home);
  if (process.getuid && info.uid !== process.getuid()) {
    throw new Error(`${home} belongs to someone else.`);
  }
  if ((info.mode & 0o077) !== 0) chmodSync(home, 0o700);
  return home;
}

// Writes a file only its owner can read, whole or not at all.
function writePrivate(path, text) {
  const partial = `${path}.${process.pid}.partial`;
  writeFileSync(partial, text, { mode: 0o600 });
  chmodSync(partial, 0o600);
  renameSync(partial, path);
}

/// Writes run.json. Returns a function that takes it away again, if it is still this launcher's.
export function writeRunFile(home, { port, token, version }) {
  const path = join(ownFolder(home), "run.json");
  writePrivate(path, `${JSON.stringify({ port, token, pid: process.pid, version })}\n`);
  return () => {
    try {
      if (JSON.parse(readFileSync(path, "utf8")).pid === process.pid) rmSync(path);
    } catch {
      // gone already, or another launcher's now
    }
  };
}

/// Reads run.json: null if there is none.
export function readRunFile(home = runHome()) {
  try {
    return JSON.parse(readFileSync(join(home, "run.json"), "utf8"));
  } catch {
    return null;
  }
}

/// The page's token: the one kept, or a new one, kept from now on.
export function pageToken(home) {
  const path = join(ownFolder(home), "page-token");
  try {
    const kept = readFileSync(path, "utf8").trim();
    if (/^[0-9a-f]{32}$/.test(kept)) return kept;
  } catch {
    // none yet
  }
  const token = randomBytes(16).toString("hex");
  writePrivate(path, `${token}\n`);
  return token;
}
