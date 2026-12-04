# The GeometryView protocol, version 1

`geometryview.api/1`: how a program on this computer drives a viewer. ADR 0020 gives the reasons.

**Status: draft.** E5 builds it, and settles the details below. Version 1 stays a preview until the
first outside extension has been built on it. The capability report (`welcome-1.schema.json`) is
fixed first, so clients can be written against it.

## Who may connect

A client is a program the person runs. It is trusted as the person is: it could read the model's
file itself.

**The gate is a token that only the person's own programs can read:**
- The launcher writes `~/.geometryview/run.json` when it starts: the folder 0700, the file 0600.
- The file holds `{port, token, pid, version}`.
- The token is random, made anew each run, and separate from the page's token (ADR 0016).

**The connection:**
- A client connects to `ws://127.0.0.1:<port>/client` and presents the token in its first message.
- A request with an `Origin` header is refused. Every browser sends one, so no web page can connect,
  whatever it knows.
- The `Host` must name the loopback address, as for every request the launcher answers.
- Nothing listens on any address but 127.0.0.1.

**Where clients can't run:** the iPhone shell and the hosted site run no launcher, so they have no
clients. They take layers as files.

**On the Mac:** the Mac app joins through its network service, the only GeometryView process on the
Mac that may make network connections (ADR 0020, decision 11). It works as a viewer behind the
launcher, as the page does.

## Messages

**JSON-RPC 2.0:**
- one message per WebSocket text frame, UTF-8, 16 MB at most;
- requests carry `id`, `method` and `params`;
- answers carry `result` or `error`;
- events are notifications, with no `id`.

### The handshake

The client's first message:

```json
{ "jsonrpc": "2.0", "id": 1, "method": "hello",
  "params": { "token": "…", "protocols": [1], "client": { "name": "glint", "version": "0.4.0" } } }
```

The answer is the capability report (`welcome-1.schema.json`; `examples/welcome.json`):
- the protocol version chosen, and the viewer's version and surface;
- the schemas it reads;
- the shape kinds, target forms, tones and contexts it knows;
- the events it can send;
- its limits.

A client uses only what the report lists. A viewer that speaks none of the versions offered answers
with an error, which names the versions it speaks.

### Methods

| Method | Params | Result |
|---|---|---|
| `open` | `{path, add}` | The model's description |
| `describe` | `{}` | The description: names, counts, bounds, `hash` |
| `structure` | `{filter, max}` | Rows of the tree, each with its path of source ids |
| `layers.set` | A whole layer document | The resolution report |
| `layers.patch` | `{id, items: {set, remove}}` | The resolution report for what changed |
| `layers.clear` | `{id}` | |
| `layers.list` | `{}` | This session's layers, with whether each is shown |
| `focus` | `{layer, item}`, or `{}` to leave | |
| `camera.get` | `{}` | Eye, target, up, projection, and the clear area in points |
| `camera.set` | The same, any subset, and `fly` | |
| `camera.frame` | `{box, from, fly}` | |
| `section` | `{planes}` (up to six, in mm), or `{}` to clear | |
| `picture` | `{width, height, style, layer, focus}` | A PNG of exactly what the person sees, or of the view asked for |
| `pick` | `{x, y}` in points | What lies there: a part, a face and a point, or a mark of a layer |
| `subscribe` | `{events}` | |
| `panels.set` | Declared panels and commands (E6) | Keys refused, if any |

**A session can change only the layers it made.**
- Layer ids are this session's own; two clients' `review` layers are two layers.
- When a session closes, its layers stay until the person closes them, marked as no longer
  followed.

### Events

| Event | Params | When |
|---|---|---|
| `model` | `{opened, closed}` | A file was opened or closed |
| `selection` | The selected parts and faces, with paths | The selection changed |
| `hover` | The part, face, or mark under the pointer | It changed; at most once a frame |
| `pick` | As `pick`'s result | The person clicked |
| `camera` | As `camera.get`'s result | It moved; at most once a frame, the newest winning |
| `style` | `{style, colour, dark}` | The look changed |
| `focus` | `{layer, item}`, or `{}` | The focus changed |
| `command` | `{command, value}` | The person used one of this client's commands or panel rows (E6) |

**What events cost:**
- They are sent only to clients that subscribed to them.
- Nothing is sent while the view is still.
- With no subscriber, no event is even made.

### Errors

The JSON-RPC codes, plus GeometryView's own:

| Code | Meaning |
|---|---|
| `-32001` | Not authorised (no token, or a wrong one) |
| `-32002` | Over a limit (the message names it) |
| `-32003` | Not this session's layer |
| `-32004` | No model open |
| `-32005` | Not offered by this viewer (see the capability report) |

## Versions

- **Additions raise the minor version,** which the capability report gives (`1.0`, `1.1`, …): a new
  method, event, shape kind or field.
- **A breaking change needs `api/2` and an ADR.** A viewer may then speak both, and the handshake
  picks.
