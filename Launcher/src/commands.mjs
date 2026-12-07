// The commands that look after the person's packages, programs and the login item (ADR 0023,
// decision 7):
//
//   geometryview extensions add <folder> [--link] | list | enable <id> | disable <id> | remove <id>
//   geometryview programs add <description.json> | list | start <id> | stop <id> | remove <id>
//   geometryview service on | off | status
//
// They change ~/.geometryview (or GEOMETRYVIEW_HOME); a launcher running sees the change at once.
// start, stop and a program's state are the running launcher's, asked through its /client socket.

import { connect } from "../client/index.mjs";
import { Packages } from "./packages.mjs";
import { readRunFile, runHome } from "./run-file.mjs";
import { serviceOff, serviceOn, serviceStatus } from "./service.mjs";
import { shared } from "./shared.mjs";
import { kVersion } from "./web.mjs";

const { outsideFor, platformKey } = await import(shared("api/manifest.js"));

const kHere = platformKey(process.platform, process.arch);

// What a package does and may do, as the person reads it when adding it.
function described(entry, home) {
  const { manifest } = entry;
  const lines = [`${manifest.name} ${manifest.version} (${manifest.id}), by ${manifest.publisher}` +
                 `${entry.linked ? `, linked from ${Packages.shown(entry.folder, home)}` : ""}`];
  if (manifest.description) lines.push(`  ${manifest.description}`);
  if (manifest.inside) lines.push(`  Runs inside the viewer, sandboxed: ${manifest.inside.module}`);
  const outside = outsideFor(manifest, kHere);
  if (outside) {
    const when = { enabled: "while it is enabled", model: "once a model is open", asked: "when asked" }[outside.start];
    lines.push(`  Runs a program on this computer, ${when}: ${[outside.command, ...outside.args].join(" ")}`);
  } else if (manifest.outside) {
    lines.push(`  Its program has no build for ${kHere}.`);
  }
  const network = manifest.permissions.network;
  lines.push(`  Its code in the viewer may reach: ${network.length > 0 ? network.join(", ") : "nothing on the network"}`);
  if (manifest.contributes.hooks.length > 0) lines.push(`  May answer, in place of the viewer: ${manifest.contributes.hooks.join(", ")}`);
  if (manifest.contributes.styles.length > 0) lines.push(`  Adds styles: ${manifest.contributes.styles.length}`);
  return lines.join("\n");
}

// The running launcher's programs, or null with none running.
async function running(home) {
  if (!readRunFile(home)) return null;
  let viewer;
  try {
    viewer = await connect({ home, protocols: [2], client: { name: "geometryview command" } });
    return viewer;
  } catch {
    viewer?.close();
    return null;
  }
}

const usage = {
  extensions: "usage: geometryview extensions add <folder> [--link] | list | enable <id> | disable <id> | remove <id>",
  programs: "usage: geometryview programs add <description.json> | list | start <id> | stop <id> | remove <id>",
  service: "usage: geometryview service on | off | status",
};

/// Runs `geometryview <group> …`; writes to `out` and `err`. Returns the exit code.
export async function command(group, args, { out = process.stdout, err = process.stderr, home = runHome() } = {}) {
  const say = (text) => out.write(`${text}\n`);
  const fail = (text) => {
    err.write(`${text}\n`);
    return 1;
  };
  const packages = new Packages(home, { version: kVersion });
  const [verb, ...rest] = args;
  const id = rest.find((arg) => !arg.startsWith("-"));
  const noLauncher = "No launcher is running: start one with geometryview, or keep one running with geometryview service on.";

  if (group === "service") {
    try {
      if (verb === "on") say(await serviceOn({ launcherHome: process.env.GEOMETRYVIEW_HOME }));
      else if (verb === "off") say(await serviceOff());
      else if (verb === "status") {
        const status = await serviceStatus();
        say(status.on ? `The service is on${status.running ? ", and the launcher runs" : ", but the launcher isn't running"}: ` +
            `${status.where}` : "The service is off: geometryview service on keeps a launcher running.");
      } else return fail(usage.service);
      return 0;
    } catch (error) {
      return fail(error.message);
    }
  }

  if (verb === "add") {
    if (!id) return fail(usage[group]);
    try {
      const entry = packages.add(id, { link: rest.includes("--link"), outsideOnly: group === "programs" });
      say(`Added ${described(entry, home)}`);
      say(readRunFile(home) ? "The launcher starts it now." : `It runs once GeometryView's launcher does. ${noLauncher}`);
      return 0;
    } catch (error) {
      return fail(error.code === "ENOENT" ? `There is nothing at ${id}.` : error.message);
    }
  }

  if (verb === "list") {
    const entries = packages.list().filter((entry) => group === "extensions" || entry.problems.length > 0 ||
                                                     outsideFor(entry.manifest, kHere) || entry.manifest?.outside);
    if (entries.length === 0) {
      say(group === "programs" ? "No programs are added: geometryview programs add <description.json>."
        : "No extensions are added: geometryview extensions add <folder>.");
      return 0;
    }
    let states = new Map();
    const viewer = await running(home);
    if (viewer) {
      try {
        states = new Map((await viewer.request("programs.list")).programs.map((p) => [p.id, p]));
      } catch {
        // an older launcher: no states
      } finally {
        viewer.close();
      }
    }
    for (const entry of entries) {
      const state = states.get(entry.id);
      const kinds = [entry.manifest?.inside ? "inside" : null, outsideFor(entry.manifest, kHere) ? "program" : null]
        .filter(Boolean).join(" and ");
      say(`${entry.id}  ${entry.version}  ${entry.enabled ? "enabled" : "disabled"}${kinds ? `  ${kinds}` : ""}` +
          `${state ? `  ${state.state}${state.why ? `: ${state.why}` : ""}` : ""}` +
          `${entry.linked ? `  linked from ${Packages.shown(entry.folder, home)}` : ""}`);
      for (const problem of entry.problems) say(`  ${problem}`);
    }
    if (!viewer && group === "programs") say(noLauncher);
    return 0;
  }

  if (verb === "enable" || verb === "disable") {
    if (!id) return fail(usage[group]);
    if (!packages.enable(id, verb === "enable")) return fail(`There is no ${id} added: geometryview ${group} list.`);
    say(`${id} is ${verb}d.`);
    return 0;
  }

  if (verb === "remove") {
    if (!id) return fail(usage[group]);
    if (!packages.remove(id)) return fail(`There is no ${id} added: geometryview ${group} list.`);
    say(`${id} is removed. What it kept stays, in ${Packages.shown(`${home}/storage/${id}.json`, home)}.`);
    return 0;
  }

  if (group === "programs" && (verb === "start" || verb === "stop")) {
    if (!id) return fail(usage.programs);
    const viewer = await running(home);
    if (!viewer) return fail(noLauncher);
    try {
      const { programs } = await viewer.request(`programs.${verb}`, { id });
      const program = programs.find((p) => p.id === id);
      say(`${program?.name ?? id}: ${program?.state ?? "not found"}${program?.why ? `: ${program.why}` : ""}`);
      return 0;
    } catch (error) {
      return fail(error.message);
    } finally {
      viewer.close();
    }
  }
  return fail(usage[group]);
}
