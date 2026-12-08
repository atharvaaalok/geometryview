# Catalogues and the Extensions page

Where the person finds packages ([packages.md](packages.md)) and installs them from: ADR 0023,
decision 8. A catalogue is a list of packages at an address, kept by whoever publishes it. The
Extensions page, in every viewer, searches the person's catalogues and installs from them, on a
sheet that says what the package does before anything is installed. AI apps may find packages,
and propose one, which the person installs or doesn't.

**Status: preview,** as [protocol-2.md](protocol-2.md) is.

## A catalogue

One JSON file ([catalogue-1.schema.json](catalogue-1.schema.json)) at an https URL, usually a GitHub
repository's raw file:

```json
{
  "schema": "geometryview.catalogue/1",
  "name": "Example's extensions",
  "owner": "Example",
  "extensions": [
    {
      "id": "com.example.heat",
      "name": "Heat viewer",
      "publisher": "Example",
      "description": "Shows a solver's temperatures on the model, step by step.",
      "keywords": ["simulation", "temperature"],
      "homepage": "https://example.com/heat",
      "versions": [
        {
          "version": "1.2.0",
          "engines": { "geometryview": ">=0.11.0" },
          "permissions": { "network": [] },
          "packages": {
            "any": {
              "url": "https://raw.githubusercontent.com/example/heat/v1.2.0/dist/heat-1.2.0.zip",
              "sha256": "9f2c…",
              "size": 48213,
              "signature": { "url": "https://raw.githubusercontent.com/example/heat/v1.2.0/dist/heat-1.2.0.zip.sig",
                             "publisherKey": "KP5cDdzfT44lLBTe7kcnMSOECclBO8OnhWv3/BOvPD4=" }
            }
          }
        }
      ]
    }
  ]
}
```

- **An entry is its package's summary,** with each version's zip: `any` for one that runs
  everywhere (inside the viewer, styles, or a portable program), or one per platform
  (`darwin-arm64`, `darwin-x64`, `linux-x64`, `linux-arm64`, `win32-x64`).
- **The version installed** is the newest whose `engines.geometryview` range holds the viewer's
  version, with a zip for its platform or `any`.
- **Read strictly, and in part:** an entry with any problem is left out, and the Extensions page
  and `geometryview extensions catalogues` say which and why; a file whose top level is wrong (not
  `geometryview.catalogue/1`, no `name`, no `extensions` list) is refused whole. 4 MB, 10,000
  entries and 64 versions each at most.
- **https alone,** for the catalogue and each zip; http only from this computer (`localhost`,
  `127.0.0.1`, `[::1]`), to develop one.
- **Readable from any page,** for the hosted site and the iPhone, which download in the browser:
  the catalogue, each zip and its signature served with `Access-Control-Allow-Origin: *`.
  `raw.githubusercontent.com` and GitHub Pages are; GitHub's release downloads aren't, so a package
  there installs only where a launcher is.
- **A package's zip** holds the package folder's files, its manifest at the root or inside one top
  folder, as GitHub's archives have it. A program in it keeps the Unix permissions the zip records
  (`zip` on a Mac or Linux does): mark it runnable (`chmod +x`) before packing.

### Signing a package

A signature says who made the zip. It is optional; once a package is installed signed, each update
must be signed by the same key, or it isn't installed. Where a package came from, and its key, are
kept after it is uninstalled: installed again from another catalogue or by another key, it starts
again, what it kept cleared, and its install sheet says so.

```sh
openssl genpkey -algorithm ed25519 -out publisher.pem          # once; keep it private
openssl pkey -in publisher.pem -pubout -outform DER | tail -c 32 | base64     # publisherKey
openssl pkeyutl -sign -inkey publisher.pem -rawin -in heat-1.2.0.zip | base64 > heat-1.2.0.zip.sig
```

That is OpenSSL 3 (on a Mac, Homebrew's `openssl@3`: the system's LibreSSL can't). The signature is
Ed25519's, over the zip's bytes, in base64; `publisherKey` is the raw 32-byte public key, in
base64. The install sheet shows the key's fingerprint, the first 32 hex digits (128 bits) of its
SHA-256.

## GeometryView's catalogue, and others

- **GeometryView's own,**
  `https://raw.githubusercontent.com/atharvaaalok/geometryview/main/geometryview-catalogue.json`
  until 0.13.1 and `https://raw.githubusercontent.com/geometryview/catalogue/main/catalogue.json`
  since, is every person's, and the only one GeometryView checks: its examples, and packages it
  has looked at. Everything in it is shown at
  [geometryview.github.io/extensions](https://geometryview.github.io/extensions/), each with a
  link, `?extension=<id>`, that opens the viewer's Extensions page on it.
- **Another publisher's entry in it** (any whose `publisher` isn't `GeometryView`) is marked
  **Listed by GeometryView, code not reviewed**: GeometryView lists it and checks its files as an
  install does, but hasn't reviewed what its code does. The mark is in Find and on the Installed
  list, on the entry's page, on the install sheet ("Listed by GeometryView: its files are checked,
  its code isn't reviewed"), in `search_extensions`'s results and the CLI's, and on its card in
  the gallery. Each shows the entry's publisher, which must be its manifest's.
- **It has a repository of its own,** [geometryview/catalogue](https://github.com/geometryview/catalogue):
  one file for each extension, `entries/<id>.json`, made into `catalogue.json` there on every merge.
  To be listed, a publisher adds its entry in a pull request: a catalogue entry, its package hosted
  by its publisher at an https URL, with its size, SHA-256 and signature. Every package of another
  publisher is signed, all by one key, which its later versions keep: a viewer that installed it
  signed takes its updates only from that key (a new key takes a new id). The publisher
  `GeometryView`, and ids beginning `com.aalok.geometryview.`, are GeometryView's own. Each pull
  request's entry is read as viewers read it, and each package new to the catalogue is downloaded
  and checked as an install would check it: its size and SHA-256, its signature, and its
  manifest, whose id, version and publisher must be the entry's, and whose program must be a file
  it holds, executable, or `node`, never a name on the `PATH`. A new version is a new entry in
  `versions`, newest first; one already listed never changes. Every week, every package listed is
  checked again.
- **Its address before 0.13.1** is kept a copy of it, by `.github/workflows/catalogue-mirror.yml`,
  for the viewers that read it there. What was installed from it is GeometryView's own catalogue's
  at either address: updated from it, and kept as it was, not started again.
- **GeometryView's examples** are packed by `node Tools/catalogue.mjs`, each zip in `catalogue/`,
  stored uncompressed so the same files make the same bytes; a version once packed is never packed
  again, so an example that changes takes a new version. `--into <a copy of the catalogue's
  repository>` writes their entries there, and `--check`, which CI runs, says whether each is
  packed and listed.
- **The person adds others** by their URL, on the Extensions page or with the CLI, 32 at most.
  Each is marked **Not checked by GeometryView**, and so is each of its entries, in the list, on
  the entry's page and on the install sheet: what it lists is its owner's to answer for.
- **Read again** after 10 minutes, or when the Catalogues tab opens. One that can't be read is
  shown with why; what was read of it last is searched meanwhile.

To develop a catalogue, put yours in GeometryView's own's place, where it is checked:
`GEOMETRYVIEW_DEFAULT_CATALOGUE=http://localhost:8000/catalogue.json` for the launcher, and on a
page with no launcher, in its console,
`localStorage.setItem("geometryview.extensions.defaultCatalogue", url)`.

## Installing

Nothing is installed without the person's click on the install sheet, and nothing runs before.
1. **Downloaded and checked:** the zip, its size against the catalogue's (the download stops past
   it), its SHA-256, and its signature where it has one.
2. **Unpacked safely,** into a folder of its own: links, `..`, absolute paths, `\` and `:` in
   names, two names that differ only in case, encrypted or damaged entries, ZIP64 and archives in
   parts are refused, as are more than 20,000 files or 512 MB.
3. **Its manifest is checked** ([packages.md](packages.md)), and must be the entry's id, version
   and publisher.
   Each file it names must be in the package, and the program it runs here a file it holds, marked
   runnable. Its `network` may name no address on this computer or its network: loopback,
   private, link-local, multicast, broadcast, reserved and benchmarking addresses, IPv4 and IPv6
   (`localhost`, `127.0.0.1`, `192.168.…`, `[fd00::1]`), names of one label (`router`), and names
   under `.local`, `.localhost`, `.internal`, `.home.arpa`, `.lan` and the like, a trailing dot or
   not. Only a package the person adds from a folder of their own may, to develop one. Its code in
   the viewer is held to this again each time it fetches, in the page and in the Mac app's network
   service.
4. **The sheet:** the package's name, publisher and id; its catalogue, marked if not GeometryView's,
   or, for another publisher's entry in GeometryView's, marked as listed, its code not reviewed;
   its signature's key; what it runs: nothing, code inside the viewer, or a program on this
   computer, with its command, said to read and change the person's files and reach the network as
   their own programs can; that its code in the viewer sees the models the person opens (their
   shapes, names and pictures) and none of their other files; where that code may reach, and so
   send what it sees to and load code from; what it adds (commands, panels, styles, hooks). Cancel
   has the focus. **Install** unpacks and keeps it; **Cancel** leaves nothing behind.

An update is installed the same way, in the place of the version before, enabled or disabled as
that was. Only a newer version is an update: an older one is installed only when asked for by
name (`geometryview extensions install <id> <version>`). `~/.geometryview/extensions.json`
records the catalogue each came from and its key, and keeps them, under `pins`, after it is
uninstalled.

## The Extensions page

In every viewer: the page's toolbar (its Extensions button, or More when the window is narrow),
and the Mac app's GeometryView menu, **Extensions…** (⇧⌘X), or its toolbar.
- **Installed:** each package, disabled, linked, can't run, an update; an entry's page enables,
  disables, updates or uninstalls it. Uninstalling leaves what it kept.
- **Find:** search across the person's catalogues, by name first, then id and keywords, publisher
  and description; every word must be found.
- **Catalogues:** each, with how many it lists and what was left out; add one by its URL, remove one.

**Where the packages are kept:**
- **Where a launcher is,** it keeps them, in `~/.geometryview`, as the CLI does: a page it opened,
  and the Mac app, which joins the running launcher as the page opens.
- **Where none is,** the hosted site, the iPhone, a page opened without one, and the Mac app with
  no launcher running: the page keeps them in the browser's IndexedDB (the Mac app in its own web
  store), apart from the person's models and library, with each extension's storage. Only packages
  that run inside the viewer, or styles, install there; one with a program alone isn't installed,
  saying it needs a launcher, and one with a program besides says its program runs only where a
  launcher keeps the package. The Mac app's page says how to have one: `npx geometryview`, or
  `geometryview service on` to keep one running. A page with none installed opens nothing.

## The CLI

```sh
geometryview extensions search heat
geometryview extensions install com.example.heat              # shows the sheet, and asks
geometryview extensions install com.example.heat --catalogue https://example.com/catalogue.json
geometryview extensions update                                # all, or one by id
geometryview extensions catalogues
geometryview extensions catalogue add https://example.com/catalogue.json
geometryview extensions catalogue remove https://example.com/catalogue.json
```

`--yes` installs without asking, for scripts the person runs.

## AI apps

AI apps find packages, and propose them, never install: the person installs, in the viewer.

**MCP tools:**
- `search_extensions {query}`: the person's catalogues' entries, each marked as the page marks it.
- `install_extension {id, catalogue?}`: shows the install sheet in the viewer, opening one if none
  is, and answers once the person chose, within 10 minutes.
- `list_programs`, `start_program {id}`: the programs the person's packages run, and their state.
  One the person starts themselves (`start: "asked"`) starts only once they agree, on a sheet in
  the viewer that names its command, Cancel with the focus.

**Over the protocol** ([protocol-2.md](protocol-2.md)), to the person's programs (the launcher's
token), not to programs a package runs:

| Method | Params | Result |
|---|---|---|
| `extensions.search` | `query` | `{results: [{id, name, publisher, description, version, catalogue: {url, name, checked}, runs, why, permissions, installed, update}]}` |
| `extensions.list` | | `{installed: [{id, name, version, enabled, catalogue, signed, problems, …}], updates: [{id, installed, version, catalogue}]}` |
| `extensions.catalogues` | `fresh?` | `{catalogues: [{url, name, checked, count, left, problems, error}]}` |
| `extensions.propose` | `id`, `catalogue?` | `{installed, version?, name?}`, once the person chose |
| `programs.list` | | `{programs: [{id, name, version, start, enabled, state, why, pid?, log}]}` |
| `programs.start`, `programs.stop` | `id` | as `programs.list`, once it has started or ended; `programs.start` an error saying why it can't |
| `programs.propose` | `id` | `{started, programs}`: an `asked` program, or one stopped, ended or failed, once the person chose; another, started |

## The viewer's calls on the launcher

The Extensions page, in a viewer the launcher serves, calls on it over the viewer's bridge, as
`{call, method, params}`, answered `{reply, result}` or `{reply, error, code}`. Besides the four
above, they are the page's own, which no program is offered: `extensions.addCatalogue {url}`,
`extensions.removeCatalogue {url}`, `extensions.prepare {id, catalogue?, version?}` (downloads and
checks, and answers the sheet's facts and a ticket), `extensions.install {ticket}`,
`extensions.cancel {ticket}`, `extensions.enable {id, enabled}`, `extensions.remove {id}`, and
`extensions.start {id}` and `extensions.stop {id}` (0.12), which start or stop its program and
answer `{installed}` once it has. A ticket waits 15 minutes. The page with no launcher answers the
same calls itself (`Web/viewer/extensions-store.js`), all but the last two: there no program runs.
