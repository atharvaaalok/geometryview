"""A client of the GeometryView protocol (Docs/api/protocol-1.md), for Python 3.9 and later, with
nothing beyond the standard library: a program on this computer that drives the viewer the
launcher serves.

    from geometryview_client import connect

    viewer = connect(client={"name": "my-tool", "version": "1.0.0"})
    viewer.request("open", {"path": "/models/gearbox.step"})
    viewer.subscribe(["pick"])
    for event, params in viewer.events():
        print(event, params)

It finds the launcher through ~/.geometryview/run.json (or GEOMETRYVIEW_HOME), which only the
person's own programs can read, and presents the token it holds. Requests wait for their answers;
events that arrive meanwhile are kept for events().
"""

import base64
import collections
import hashlib
import json
import os
import socket
import struct

_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


class ViewerError(Exception):
    """An error the viewer answered with: its JSON-RPC code, and data where it gives some."""

    def __init__(self, error):
        super().__init__(error.get("message", "The viewer refused."))
        self.code = error.get("code")
        self.data = error.get("data")


def find_launcher(home=None):
    """Where the launcher is, and its token: those the launcher gave a program it started
    (GEOMETRYVIEW_PORT and GEOMETRYVIEW_TOKEN), or else run.json's."""
    port, token = os.environ.get("GEOMETRYVIEW_PORT", ""), os.environ.get("GEOMETRYVIEW_TOKEN", "")
    if port.isdigit() and token:
        return int(port), token
    home = home or os.environ.get("GEOMETRYVIEW_HOME") or os.path.join(os.path.expanduser("~"), ".geometryview")
    try:
        with open(os.path.join(home, "run.json"), encoding="utf-8") as file:
            run = json.load(file)
    except OSError:
        raise RuntimeError("GeometryView is not running: start it with `npx geometryview`.") from None
    return run["port"], run["token"]


class Viewer:
    """A connection to the viewer, once it has said welcome."""

    def __init__(self, port):
        self._socket = socket.create_connection(("127.0.0.1", port))
        self._socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._buffer = b""
        self._next = 1
        self._events = collections.deque()
        self._handlers = {}  # the viewer's questions this program answers, by method
        self.welcome = None
        key = base64.b64encode(os.urandom(16)).decode()
        self._socket.sendall(
            (f"GET /client HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\n"
             f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        while b"\r\n\r\n" not in self._buffer:
            self._fill()
        head, self._buffer = self._buffer.split(b"\r\n\r\n", 1)
        accept = base64.b64encode(hashlib.sha1((key + _GUID).encode()).digest()).decode()
        lines = head.decode("latin-1").split("\r\n")
        if not lines[0].startswith("HTTP/1.1 101") or f"sec-websocket-accept: {accept.lower()}" not in (
                line.lower() for line in lines):
            raise ConnectionError(f"The launcher refused the connection: {lines[0]}")

    def _fill(self):
        chunk = self._socket.recv(1 << 16)
        if not chunk:
            raise ConnectionError("The connection to the viewer closed.")
        self._buffer += chunk

    def _take(self, count):
        while len(self._buffer) < count:
            self._fill()
        taken, self._buffer = self._buffer[:count], self._buffer[count:]
        return taken

    def _send(self, opcode, payload):
        mask = os.urandom(4)
        length = len(payload)
        if length < 126:
            head = struct.pack("!BB", 0x80 | opcode, 0x80 | length)
        elif length < 65536:
            head = struct.pack("!BBH", 0x80 | opcode, 0x80 | 126, length)
        else:
            head = struct.pack("!BBQ", 0x80 | opcode, 0x80 | 127, length)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self._socket.sendall(head + mask + masked)

    def _receive(self):
        """The next message from the viewer, as parsed JSON."""
        fragments = []
        while True:
            first, second = self._take(2)
            length = second & 0x7F
            if length == 126:
                (length,) = struct.unpack("!H", self._take(2))
            elif length == 127:
                (length,) = struct.unpack("!Q", self._take(8))
            payload = self._take(length)
            opcode = first & 0x0F
            if opcode == 0x8:
                # Its code and reason: 1009 and why, for a message larger than the viewer takes.
                why = payload[2:].decode("utf-8", "replace") if len(payload) > 2 else ""
                raise ConnectionError(f"The viewer closed the connection: {why}" if why
                                      else "The viewer closed the connection.")
            if opcode == 0x9:
                self._send(0xA, payload)
            elif opcode in (0x0, 0x1):
                fragments.append(payload)
                if first & 0x80:
                    return json.loads(b"".join(fragments).decode("utf-8"))

    def request(self, method, params=None):
        """Asks the viewer to do `method`, and returns its result; raises ViewerError for its errors."""
        ask = self._next
        self._next += 1
        message = {"jsonrpc": "2.0", "id": ask, "method": method, "params": params or {}}
        self._send(0x1, json.dumps(message).encode("utf-8"))
        while True:
            answer = self._receive()
            if self._asked(answer):
                continue
            if answer.get("id") == ask:
                if "error" in answer:
                    raise ViewerError(answer["error"])
                return answer.get("result")
            if "method" in answer:
                self._events.append((answer["method"], answer.get("params")))

    def subscribe(self, events):
        """Asks for these events, in place of any asked for before."""
        return self.request("subscribe", {"events": list(events)})

    def events(self):
        """Yields (event, params) as they come, those kept while waiting for answers first."""
        while True:
            while self._events:
                yield self._events.popleft()
            message = self._receive()
            if not self._asked(message) and "method" in message:
                yield message["method"], message.get("params")

    def handle(self, method, handler):
        """(api/2) Answers the viewer's `method`, a hook's question such as "hook.hover", with
        handler(params), as each comes while this waits for an answer or reads events; None stops
        answering it. Register the hook point with hooks.set too."""
        if handler is None:
            self._handlers.pop(method, None)
        else:
            self._handlers[method] = handler
        return self

    def _asked(self, message):
        """The viewer asks this program something: answered at once. False for anything else."""
        if "method" not in message or message.get("id") is None:
            return False
        handler = self._handlers.get(message["method"])
        if handler is None:
            error = {"code": -32601, "message": f"This program doesn't answer {message['method']}."}
            reply = {"jsonrpc": "2.0", "id": message["id"], "error": error}
        else:
            try:
                reply = {"jsonrpc": "2.0", "id": message["id"],
                         "result": handler(message.get("params") or {}) or {}}
            except Exception as failure:  # the program's own: told to the viewer, which goes on
                reply = {"jsonrpc": "2.0", "id": message["id"],
                         "error": {"code": -32603, "message": str(failure)}}
        self._send(0x1, json.dumps(reply).encode("utf-8"))
        return True

    def close(self):
        try:
            self._send(0x8, b"")
        finally:
            self._socket.close()


def connect(home=None, port=None, token=None, client=None, protocols=(1,)):
    """Connects to the launcher and says hello. `port` and `token` default to find_launcher's: a
    program the launcher started is known by its package."""
    if port is None or token is None:
        port, token = find_launcher(home)
    viewer = Viewer(port)
    try:
        viewer.welcome = viewer.request(
            "hello", {"token": token, "protocols": list(protocols), "client": client or {"name": "client"}})
    except BaseException:
        viewer.close()
        raise
    return viewer
