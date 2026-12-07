// What `geometryview` is asked, from its arguments: a group's command (extensions, programs,
// service), annotate-check, the tool server, the service's launcher, help, its version, or the
// viewer, with a file. An argument it doesn't know is an error, said before anything starts.

import { existsSync } from "node:fs";

export const kGroups = ["extensions", "programs", "service"];

// Each group's flags, and whether one takes a value after it.
const kGroupFlags = {
  extensions: { "--link": false, "--catalogue": true, "--yes": false },
  programs: { "--link": false },
  service: {},
};

const kViewerFlags = ["--mcp", "--service", "--no-open", "--serve"];

/// `{ mode, … }`, or `{ error }`: "group" with `group` and `args`; "annotate-check" with `args`;
/// "mcp"; "service"; "help"; "version"; "viewer" with `file` (or null) and `open`. `port` where
/// --port gave one.
export function parseArguments(given) {
  const args = [...given];
  let port = null;
  const at = args.indexOf("--port");
  if (at >= 0) {
    port = args[at + 1];
    if (!/^\d{1,5}$/.test(port ?? "") || Number(port) > 65535) {
      return { error: "--port takes a port's number, 0 to 65535." };
    }
    args.splice(at, 2);
  }
  const [first] = args;
  if (kGroups.includes(first)) return groupArguments(first, args.slice(1), port);
  if (first === "annotate-check") return { mode: "annotate-check", args: args.slice(1), port };
  if (args.includes("--help") || args.includes("-h") || first === "help") return { mode: "help" };
  if (args.includes("--version") || args.includes("-v")) return { mode: "version" };
  const unknown = args.find((arg) => arg.startsWith("-") && !kViewerFlags.includes(arg));
  if (unknown) return { error: `geometryview takes no ${unknown}: geometryview --help says what it takes.` };
  if (args.includes("--service")) return { mode: "service", port };
  if (args.includes("--mcp")) return { mode: "mcp", port };
  const files = args.filter((arg) => !arg.startsWith("-"));
  const missing = files.find((file) => !existsSync(file));
  if (missing !== undefined) {
    return { error: `There is no file ${missing}, and no command of that name: geometryview --help lists them.` };
  }
  if (files.length > 1) return { error: "geometryview opens one file at a time: open more from the viewer." };
  return { mode: "viewer", file: files[0] ?? null, open: !args.includes("--no-open") && !args.includes("--serve"), port };
}

// A group's arguments: its help, or its verb and the rest, every flag one it takes.
function groupArguments(group, args, port) {
  if (args.length === 0 || ["--help", "-h", "help"].includes(args[0]) ||
      args.slice(1).some((arg) => arg === "--help" || arg === "-h")) {
    return { mode: "group-help", group, asked: args.length > 0 };
  }
  const flags = kGroupFlags[group];
  for (let i = 0; i < args.length; ++i) {
    const arg = args[i];
    if (!arg.startsWith("-")) continue;
    if (!(arg in flags)) {
      return { error: `geometryview ${group} takes no ${arg}: geometryview ${group} --help says what it takes.` };
    }
    if (flags[arg]) {
      if (args[i + 1] === undefined || args[i + 1].startsWith("-")) return { error: `${arg} takes a value after it.` };
      i += 1;
    }
  }
  return { mode: "group", group, args, port };
}
