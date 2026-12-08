// The hosted site's gallery of extensions: every one GeometryView's catalogue lists, read as the
// viewers read it (../api/catalogue.js), each with a link that opens it on the viewer's Extensions
// page (`?extension=<id>`), where the person installs it or doesn't. What the catalogue says is set
// as text, never as markup, and only https addresses become links.

import { checkCatalogue, kDefaultCatalogue, keyFingerprint, kListedWhy, kOwnPublisher,
         searchCatalogues } from "../api/catalogue.js";

const kPlatforms = {
  any: "Every platform", "darwin-arm64": "macOS, Apple silicon", "darwin-x64": "macOS, Intel",
  "linux-x64": "Linux, x64", "linux-arm64": "Linux, Arm", "win32-x64": "Windows, x64",
};
// As on the viewer's Extensions page, a catalogue of one's own may stand in for GeometryView's, to
// develop one (Docs/api/catalogues.md).
const address = localStorage.getItem("geometryview.extensions.defaultCatalogue") || kDefaultCatalogue;

const list = document.querySelector(".cards");
const status = document.querySelector(".status");
const search = document.querySelector(".search");

function el(tag, { text, ...attributes } = {}, children = []) {
  const [name, ...classes] = tag.split(".");
  const node = document.createElement(name);
  if (classes.length > 0) node.className = classes.join(" ");
  for (const [key, value] of Object.entries(attributes)) node.setAttribute(key, value);
  if (text !== undefined) node.textContent = text;
  node.append(...children.filter(Boolean));
  return node;
}

const linkable = (url) => typeof url === "string" && /^https:\/\/[^\s]+$/.test(url);

// "Works with": an npm range, said plainly where it is a plain "at least".
function worksWith(range) {
  const least = /^>=\s*(\d+\.\d+\.\d+)$/.exec(range.trim());
  return least ? `GeometryView ${least[1]} or later` : `GeometryView ${range}`;
}

function card(entry) {
  const newest = entry.versions[0];
  const facts = [];
  const fact = (key, value) => facts.push(el("dt", { text: key }), el("dd", {}, [].concat(value)));
  fact("Works with", worksWith(newest.engines.geometryview));
  fact("Packages", Object.keys(newest.packages).map((p) => kPlatforms[p] ?? p).join("; "));
  const network = newest.permissions.network;
  fact("Reaches", network.length > 0 ? network.join(", ") : "No network");
  const signed = Object.values(newest.packages).find((zip) => zip.signature);
  const key = el("span", { text: signed ? "Signed" : "Not signed" });
  fact("Signature", key);
  if (signed) {
    keyFingerprint(signed.signature.publisherKey).then((print) => { key.textContent = `Signed by key ${print}`; },
                                                       () => {});
  }
  const install = `npx geometryview extensions install ${entry.id}`;
  return el("li.card", { id: entry.id }, [
    el("div.head", {}, [el("h2", { text: entry.name }), el("span.version", { text: newest.version })]),
    el("p.publisher", { text: `by ${entry.publisher} · ${entry.id}` }),
    // Another publisher's: GeometryView lists it, but vouches for no more than its files.
    entry.publisher !== kOwnPublisher ? el("p.listed", { text: `${kListedWhy}.` }) : null,
    el("p.description", { text: entry.description }),
    entry.keywords.length > 0 ? el("ul.keywords", {}, entry.keywords.map((k) => el("li", { text: k }))) : null,
    el("dl.facts", {}, facts),
    el("div.actions", {}, [
      el("a.pill", { href: `../?extension=${encodeURIComponent(entry.id)}`, text: "Open in GeometryView" }),
      linkable(entry.homepage) ? el("a.pill.ghostly", { href: entry.homepage, rel: "noopener", text: "Homepage" }) : null,
    ]),
    el("code.install", { text: install, title: "Installs it from the command line" }),
  ]);
}

let catalogue = null;

function show() {
  const query = search.value.trim();
  const entries = query
    ? searchCatalogues([{ url: address, name: catalogue.name, checked: true, catalogue }], query).map((f) => f.entry)
    : catalogue.extensions;
  list.replaceChildren(...entries.map(card));
  const count = catalogue.extensions.length;
  status.textContent = query
    ? (entries.length > 0 ? `${entries.length} of ${count} match “${query}”.` : `Nothing matches “${query}”.`)
    : `${count} ${count === 1 ? "extension" : "extensions"}.`;
}

try {
  const response = await fetch(address, { cache: "no-cache" });
  if (!response.ok) throw new Error(`it answered ${response.status}`);
  const read = checkCatalogue(await response.json());
  if (!read.catalogue) throw new Error(read.problems.join(" "));
  catalogue = read.catalogue;
  show();
  search.addEventListener("input", show);
  // A link to one card shows it.
  if (location.hash) document.getElementById(decodeURIComponent(location.hash.slice(1)))?.scrollIntoView();
} catch (error) {
  status.textContent = `The catalogue can't be read now: ${error.message}.`;
  status.classList.add("error");
}
