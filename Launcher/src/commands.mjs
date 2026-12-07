// The commands that look after the person's packages, programs and the login item (ADR 0023,
// decision 7):
//
//   geometryview extensions add <folder> [--link] | list | enable <id> | disable <id> | remove <id>
//   geometryview extensions search [words] | install <id> [--catalogue <url>] [--yes] | update [<id>]
//   geometryview extensions catalogues | catalogue add <url> | catalogue remove <url>
//   geometryview programs add <description.json> | list | start <id> | stop <id> | remove <id>
//   geometryview service on | off | status
//
// They change ~/.geometryview (or GEOMETRYVIEW_HOME); a launcher running sees the change at once.
// start, stop and a program's state are the running launcher's, asked through its /client socket.

import { createInterface } from "node:readline/promises";
import { connect } from "../client/index.mjs";
import { Catalogues } from "./catalogues.mjs";
import { Packages } from "./packages.mjs";
import { readRunFile, runHome } from "./run-file.mjs";
import { serviceOff, serviceOn, serviceStatus } from "./service.mjs";
import { shared } from "./shared.mjs";
import { kVersion } from "./web.mjs";

const { outsideFor, platformKey } = await import(shared("api/manifest.js"));
const { kDefaultCatalogue } = await import(shared("api/catalogue.js"));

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

// The install sheet, as the person reads it in a terminal.
function sheet(prepared) {
  const lines = [`${prepared.name} ${prepared.version} (${prepared.id}), by ${prepared.publisher}`];
  if (prepared.description) lines.push(`  ${prepared.description}`);
  lines.push(`  From ${prepared.catalogue.name}${prepared.catalogue.checked ? "" : ": Not checked by GeometryView"}`);
  lines.push(prepared.signed ? `  Signed by ${prepared.signed.publisher}, key ${prepared.signed.key}` : "  Not signed");
  if (prepared.runs.inside) lines.push("  Runs inside the viewer, sandboxed");
  if (prepared.runs.outside) lines.push("  Runs a program on this computer, as your own programs run");
  const network = prepared.permissions.network;
  lines.push(`  Its code in the viewer may reach: ${network.length > 0 ? network.join(", ") : "nothing on the network"}`);
  if (prepared.contributes.hooks.length > 0) lines.push(`  May answer, in place of the viewer: ${prepared.contributes.hooks.join(", ")}`);
  if (prepared.contributes.styles > 0) lines.push(`  Adds styles: ${prepared.contributes.styles}`);
  if (prepared.installed) lines.push(`  Replaces ${prepared.installed}, installed now`);
  return lines.join("\n");
}

// Asks the person in the terminal; no without one to ask.
async function askInTerminal(question) {
  if (!process.stdin.isTTY) return false;
  const terminal = createInterface({ input: process.stdin, output: process.stdout });
  try {
    return /^y(es)?$/i.test((await terminal.question(`${question} [y/N] `)).trim());
  } finally {
    terminal.close();
  }
}

const usage = {
  extensions: "usage: geometryview extensions add <folder> [--link] | list | enable <id> | disable <id> | remove <id>\n" +
              "       geometryview extensions search [words] | install <id> [--catalogue <url>] [--yes] | update [<id>]\n" +
              "       geometryview extensions catalogues | catalogue add <url> | catalogue remove <url>",
  programs: "usage: geometryview programs add <description.json> | list | start <id> | stop <id> | remove <id>",
  service: "usage: geometryview service on | off | status",
};

/// Runs `geometryview <group> …`; writes to `out` and `err`. Returns the exit code.
export async function command(group, args, { out = process.stdout, err = process.stderr, home = runHome(),
                                             ask = askInTerminal,
                                             defaultCatalogue = process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE ?? kDefaultCatalogue,
                                             platform = kHere } = {}) {
  const say = (text) => out.write(`${text}\n`);
  const fail = (text) => {
    err.write(`${text}\n`);
    return 1;
  };
  const packages = new Packages(home, { version: kVersion });
  const [verb, ...rest] = args;
  const id = rest.find((arg, i) => !arg.startsWith("-") && rest[i - 1] !== "--catalogue");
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

  if (group === "extensions" && ["search", "install", "update", "catalogues", "catalogue"].includes(verb)) {
    const catalogues = new Catalogues({ home, packages, version: kVersion, platform, defaultCatalogue });
    const option = (name) => {
      const at = rest.indexOf(name);
      return at >= 0 ? rest[at + 1] : null;
    };
    const install = async (packageId, wanted = null, from = option("--catalogue")) => {
      const prepared = await catalogues.prepare({ id: packageId, catalogue: from, version: wanted });
      say(sheet(prepared));
      if (!rest.includes("--yes") && !(await ask(`Install ${prepared.name} ${prepared.version}?`))) {
        catalogues.cancel(prepared.ticket);
        say("Not installed.");
        return false;
      }
      catalogues.install(prepared.ticket);
      say(`Installed ${prepared.name} ${prepared.version}.`);
      return true;
    };
    try {
      if (verb === "catalogues" || (verb === "catalogue" && !rest[0])) {
        for (const c of await catalogues.list({ fresh: true })) {
          say(`${c.name}  ${c.url}${c.checked ? "" : "  Not checked by GeometryView"}` +
              `${c.error ? `\n  ${c.error}` : `  ${c.count} extensions${c.left ? `, ${c.left} left out` : ""}`}`);
          for (const problem of c.problems.slice(0, 5)) say(`  ${problem}`);
        }
        return 0;
      }
      if (verb === "catalogue") {
        const [action, url] = rest;
        if (action === "add" && url) {
          const added = await catalogues.add(url);
          say(`Added ${added.name}: ${added.count} extensions. Not checked by GeometryView: what it lists is its owner's to answer for.`);
          return 0;
        }
        if (action === "remove" && url) {
          if (!catalogues.remove(url)) return fail(`${url} isn't one of your catalogues.`);
          say(`${url} is removed. What you installed from it stays.`);
          return 0;
        }
        return fail(usage.extensions);
      }
      if (verb === "search") {
        const results = await catalogues.search(rest.filter((word) => !word.startsWith("--")).join(" "));
        if (results.length === 0) say("Nothing found.");
        for (const r of results) {
          say(`${r.id}  ${r.version}  ${r.name}, by ${r.publisher}${r.catalogue.checked ? "" : `  (${r.catalogue.name}: Not checked by GeometryView)`}` +
              `${r.installed ? `  installed ${r.installed}${r.update ? ", update" : ""}` : ""}${r.runs ? "" : `  ${r.why}`}`);
          say(`  ${r.description}`);
        }
        return 0;
      }
      if (verb === "install") {
        if (!id) return fail(usage.extensions);
        return (await install(id)) ? 0 : 1;
      }
      // update
      const updates = (await catalogues.updates()).filter((u) => !id || u.id === id);
      if (updates.length === 0) say(id ? `${id} is up to date.` : "Everything installed from a catalogue is up to date.");
      for (const update of updates) await install(update.id, update.version, update.catalogue);
      return 0;
    } catch (error) {
      return fail(error.message);
    } finally {
      catalogues.close();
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
