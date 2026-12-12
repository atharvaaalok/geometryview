// The server side of WebSocket (RFC 6455), for the bridge between the launcher and the viewer's
// page and for programs that drive the viewer: the handshake, text frames in both directions, ping
// and close. No dependencies; frames from the other side are masked, as the protocol requires, and
// frames to it are not.

import { createHash } from "node:crypto";

const kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
const kMaxMessage = 64 << 20; // a rendered picture, base64, with room to spare

// Bytes as whole megabytes, rounded up, as a limit is said.
const megabytes = (bytes) => Math.ceil(bytes / (1 << 20));

/// Completes an upgrade request and returns the connection: { send(text), close(), onmessage,
/// onclose, ondrain, buffered }. Answers 400 and returns null if the request is not a WebSocket
/// handshake. A message longer than `maxMessage` bytes closes the connection (1009), the close
/// frame saying why; so does `closedFor`, for the hub to tell the person.
export function acceptWebSocket(request, socket, { maxMessage = kMaxMessage } = {}) {
  const key = request.headers["sec-websocket-key"];
  if (request.headers.upgrade?.toLowerCase() !== "websocket" || !key) {
    socket.end("HTTP/1.1 400 Bad Request\r\n\r\n");
    return null;
  }
  const accept = createHash("sha1").update(key + kGuid).digest("base64");
  socket.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
               `Sec-WebSocket-Accept: ${accept}\r\n\r\n`);
  socket.setNoDelay(true);

  const connection = { onmessage: null, onclose: null, ondrain: null, open: true };
  /// Bytes written but not yet sent: what a slow reader leaves waiting.
  Object.defineProperty(connection, "buffered", { get: () => socket.writableLength });
  socket.on("drain", () => connection.ondrain?.());
  let buffered = Buffer.alloc(0);
  let fragments = [];

  const frame = (opcode, payload) => {
    const length = payload.length;
    const header = length < 126 ? Buffer.from([0x80 | opcode, length])
                 : length < 65536 ? Buffer.from([0x80 | opcode, 126, length >> 8, length & 255])
                 : (() => {
                     const h = Buffer.alloc(10);
                     h[0] = 0x80 | opcode;
                     h[1] = 127;
                     h.writeBigUInt64BE(BigInt(length), 2);
                     return h;
                   })();
    socket.write(Buffer.concat([header, payload]));
  };

  const finish = () => {
    if (!connection.open) return;
    connection.open = false;
    connection.onclose?.();
  };

  connection.send = (text) => {
    if (connection.open) frame(0x1, Buffer.from(text, "utf8"));
  };
  // A close frame's reason is at most 123 bytes.
  connection.close = (code, reason = "") => {
    if (connection.open) {
      const why = Buffer.from(reason, "utf8").subarray(0, 123);
      frame(0x8, code ? Buffer.concat([Buffer.from([code >> 8, code & 255]), why]) : Buffer.alloc(0));
    }
    socket.end();
    finish();
  };

  // Chunks gather until the next step can be taken, so a long message is joined once, not once a
  // chunk.
  let arrived = [];
  let arrivedBytes = 0;
  let needed = 2; // bytes `buffered` must hold for the next step
  socket.on("data", (chunk) => {
    if (!connection.open) return;
    arrived.push(chunk);
    arrivedBytes += chunk.length;
    if (buffered.length + arrivedBytes < needed) return;
    buffered = Buffer.concat([buffered, ...arrived]);
    arrived = [];
    arrivedBytes = 0;
    for (;;) {
      needed = 2;
      if (buffered.length < 2) return;
      const fin = (buffered[0] & 0x80) !== 0;
      const opcode = buffered[0] & 0x0f;
      const masked = (buffered[1] & 0x80) !== 0;
      let length = buffered[1] & 0x7f;
      let at = 2;
      if (length === 126) {
        needed = 4;
        if (buffered.length < 4) return;
        length = buffered.readUInt16BE(2);
        at = 4;
      } else if (length === 127) {
        needed = 10;
        if (buffered.length < 10) return;
        length = Number(buffered.readBigUInt64BE(2));
        at = 10;
      }
      if (!masked) {
        connection.close(1002); // a client must mask
        return;
      }
      const total = fragments.reduce((n, f) => n + f.length, 0) + length;
      if (total > maxMessage) {
        // Nothing this large is expected: the sender hears why, and so does the hub.
        connection.closedFor = `it sent ${megabytes(total)} MB at once, and a message can be ` +
                               `${megabytes(maxMessage)} MB at most`;
        connection.close(1009, connection.closedFor);
        buffered = Buffer.alloc(0);
        return;
      }
      needed = at + 4 + length;
      if (buffered.length < needed) return;
      const mask = buffered.subarray(at, at + 4);
      const payload = Buffer.from(buffered.subarray(at + 4, at + 4 + length));
      for (let i = 0; i < payload.length; ++i) payload[i] ^= mask[i & 3];
      buffered = buffered.subarray(at + 4 + length);
      if (opcode === 0x8) {
        connection.close();
        return;
      }
      if (opcode === 0x9) {
        frame(0xA, payload);
        continue;
      }
      if (opcode === 0x1 || opcode === 0x0) {
        fragments.push(payload);
        if (fin) {
          const text = Buffer.concat(fragments).toString("utf8");
          fragments = [];
          connection.onmessage?.(text);
          if (!connection.open) return;
        }
      }
    }
  });
  socket.on("close", finish);
  socket.on("error", finish);
  // The HTTP server keeps sockets half open: a peer that went without a close frame, as a program
  // that was stopped does, ends its side, and this one ends too.
  socket.on("end", () => {
    socket.end();
    finish();
  });
  return connection;
}
