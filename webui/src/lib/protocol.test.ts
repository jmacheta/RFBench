import { afterEach, describe, expect, it, vi } from "vitest";
import { decodeFrame, patience_ms, perf, perfDone, ProtocolClient, silence_ms, ProtocolError, type DecodedFrame, type ProtocolSocket } from "./protocol";

/**
 * Builds one frame message exactly as the server lays it out: a little-endian uint32 header length, the header JSON,
 * zero padding to 4 bytes and the channels back to back as float32 little endian.
 *
 * @param header the header object of the frame
 * @param channelData the float32 values of each channel, in header order
 *
 * @return the bytes of one binary WebSocket message
 */
function buildFrame(header: Record<string, unknown>, channelData: Float32Array[]): ArrayBuffer {
  const headerBytes = new TextEncoder().encode(JSON.stringify(header));
  const pad = (4 - (headerBytes.length % 4)) % 4;
  const dataBytes = channelData.reduce((total, values) => total + values.length * 4, 0);
  const buffer = new ArrayBuffer(4 + headerBytes.length + pad + dataBytes);
  const view = new DataView(buffer);
  view.setUint32(0, headerBytes.length, true);
  new Uint8Array(buffer, 4, headerBytes.length).set(headerBytes);
  let offset = 4 + headerBytes.length + pad;
  for (const values of channelData) {
    for (const value of values) {
      view.setFloat32(offset, value, true);
      offset += 4;
    }
  }
  return buffer;
}

/**
 * The header of a test frame: one real and one complex channel over three points, as the sim plugin sends them.
 *
 * @param pad the header padding the frame should end up with
 *
 * @return the header object, its note field tuned so `(4 - n % 4) % 4 == pad`
 */
function testHeader(pad: number): Record<string, unknown> {
  const header: Record<string, unknown> = {
    device: "d1",
    stream: "spectrum",
    sequence: 42,
    settings_sequence: 7,
    time_start: "2026-12-08T19:10:00.123456Z",
    time: "2026-12-08T19:10:01.234567Z",
    device_sweep_count: 41,
    x: { start: 88e6, stop: 108e6, count: 3, unit: "Hz" },
    y: null,
    channels: [
      { id: "trace[1]", unit: "dBm", complex: false },
      { id: "rx[1]", unit: "dBFS", complex: true },
    ],
    provenance: { rbw: 1000 },
    info: { note: "" },
    complete: true,
    gap: false,
    uncalibrated: false,
    overload: false,
  };
  // Every added character of the note adds one byte to the header; the filler picks the padding.
  const empty = new TextEncoder().encode(JSON.stringify(header)).length;
  const filler = (((4 - pad) - empty) % 4 + 4) % 4;
  (header.info as { note: string }).note = "x".repeat(filler);
  return header;
}

/** A socket the tests drive by hand; it records what the client sends. */
class FakeSocket implements ProtocolSocket {
  binaryType = "blob";
  sent: string[] = [];
  onopen: (() => void) | null = null;
  onmessage: ((event: { data: unknown }) => void) | null = null;
  onerror: ((event: unknown) => void) | null = null;
  onclose: ((event: unknown) => void) | null = null;

  send(data: string): void {
    this.sent.push(data);
  }

  close(): void {
    this.onclose?.({});
  }

  /** The connection ends from the other side. */
  drop(): void {
    this.onclose?.({});
  }

  /** Lets the client think the socket opened. */
  open(): void {
    this.onopen?.();
  }

  /** Sends one response message. */
  answer(id: number, result: unknown): void {
    this.onmessage?.({ data: JSON.stringify({ id, result }) });
  }

  /** Sends one error response message. */
  fail(id: number, error: Record<string, unknown>): void {
    this.onmessage?.({ data: JSON.stringify({ id, error }) });
  }

  /** Sends one event message. */
  emit(event: string, params: unknown): void {
    this.onmessage?.({ data: JSON.stringify({ event, params }) });
  }

  /** Sends one binary frame message. */
  frame(buffer: ArrayBuffer): void {
    this.onmessage?.({ data: buffer });
  }
}

/**
 * Connects a client to a fake socket and answers the `hello`, so the tests start from a connected client.
 *
 * @return the client and its socket
 */
async function connectedClient(): Promise<{ client: ProtocolClient; socket: FakeSocket }> {
  const socket = new FakeSocket();
  const client = new ProtocolClient("ws://test/ws", () => socket);
  const hello = client.connect();
  socket.open();
  socket.answer(1, { server: "rfbench 0.0.1", protocol: 1, client: "c1", plugins: ["sim"] });
  await hello;
  return { client, socket };
}

describe("decodeFrame", () => {
  it.each([1, 2, 3])("decodes a frame with %i bytes of header padding", (pad) => {
    const header = testHeader(pad);
    const headerLength = new TextEncoder().encode(JSON.stringify(header)).length;
    expect((4 - (headerLength % 4)) % 4).toBe(pad);
    const buffer = buildFrame(header, [
      Float32Array.from([1.5, -2.25, 3.125]),
      Float32Array.from([1, 2, -3, 4, 0.5, -0.25]),
    ]);
    const frame: DecodedFrame = decodeFrame(buffer);
    expect(frame.header.device).toBe("d1");
    expect(frame.header.stream).toBe("spectrum");
    expect(frame.header.sequence).toBe(42);
    expect(frame.header.settings_sequence).toBe(7);
    expect(frame.header.time_start).toBe("2026-12-08T19:10:00.123456Z");
    expect(frame.header.x).toEqual({ start: 88e6, stop: 108e6, count: 3, unit: "Hz" });
    expect(frame.header.y).toBeNull();
    expect(frame.header.device_sweep_count).toBe(41);
    expect(frame.header.complete).toBe(true);
    expect(frame.header.gap).toBe(false);
    expect(frame.channels).toHaveLength(2);
    expect(frame.channels[0]).toEqual({
      id: "trace[1]",
      unit: "dBm",
      complex: false,
      values: Float32Array.from([1.5, -2.25, 3.125]),
    });
    expect(frame.channels[1]).toEqual({
      id: "rx[1]",
      unit: "dBFS",
      complex: true,
      values: Float32Array.from([1, 2, -3, 4, 0.5, -0.25]),
    });
  });

  it("decodes an x axis given as a list of points", () => {
    const header = testHeader(0);
    header.x = { points: [1e6, 2e6, 3e6], unit: "Hz" };
    header.channels = [{ id: "trace[1]", unit: "dBm", complex: false }];
    const buffer = buildFrame(header, [Float32Array.from([7, 8, 9])]);
    const frame = decodeFrame(buffer);
    expect(frame.channels[0].values).toEqual(Float32Array.from([7, 8, 9]));
  });
});

describe("ProtocolClient", () => {
  it("sends hello as the first request and resolves its promise with the result", async () => {
    const socket = new FakeSocket();
    const client = new ProtocolClient("ws://test/ws", () => socket);
    const hello = client.connect();
    socket.open();
    expect(socket.sent).toHaveLength(1);
    expect(JSON.parse(socket.sent[0])).toEqual({ id: 1, method: "hello", params: { client: "webui", protocol: 1 } });
    socket.answer(1, { server: "rfbench 0.0.1", protocol: 1, client: "c1", plugins: ["sim"] });
    expect(await hello).toEqual({ server: "rfbench 0.0.1", protocol: 1, client: "c1", plugins: ["sim"] });
    client.close();
  });

  it("matches each response with the request that asked for it", async () => {
    const { client, socket } = await connectedClient();
    const first = client.request("devices.discover", {});
    const second = client.request("device.read", { device: "d1", ids: [], refresh: false });
    expect(socket.sent).toHaveLength(3);
    expect(JSON.parse(socket.sent[1])).toEqual({ id: 2, method: "devices.discover", params: {} });
    expect(JSON.parse(socket.sent[2])).toEqual({
      id: 3,
      method: "device.read",
      params: { device: "d1", ids: [], refresh: false },
    });
    // The answers come back in the opposite order; each promise still gets its own result.
    socket.answer(3, { values: { "sweep.center": 98e6 } });
    socket.answer(2, { devices: [{ address: "sim:analyzer", label: "Simulated analyzer" }] });
    expect(await second).toEqual({ values: { "sweep.center": 98e6 } });
    expect(await first).toEqual({ devices: [{ address: "sim:analyzer", label: "Simulated analyzer" }] });
    client.close();
  });

  it("rejects the promise of a request whose response is an error", async () => {
    const { client, socket } = await connectedClient();
    const failed = client.request("device.take_control", { device: "d1" });
    socket.fail(2, { code: "busy", message: "held by c1", target: "d1" });
    const error = await failed.catch((reason: unknown) => reason);
    expect(error).toBeInstanceOf(ProtocolError);
    expect(error).toMatchObject({ code: "busy", message: "held by c1", target: "d1" });
    client.close();
  });

  it("sends events to the subscribers of their name", async () => {
    const { client, socket } = await connectedClient();
    const seen: unknown[] = [];
    const unsubscribe = client.on("device.values", (params) => seen.push(params));
    socket.emit("device.values", { device: "d1", values: { rbw: 1000 }, settings_sequence: 8 });
    socket.emit("device.busy", { device: "d1", busy: true });
    unsubscribe();
    socket.emit("device.values", { device: "d1", values: {} });
    expect(seen).toEqual([{ device: "d1", values: { rbw: 1000 }, settings_sequence: 8 }]);
    client.close();
  });

  it("keeps sending events to the other subscribers when one handler throws", async () => {
    const { client, socket } = await connectedClient();
    const seen: unknown[] = [];
    client.on("device.values", () => {
      throw new Error("a broken handler");
    });
    client.on("device.values", (params) => seen.push(params));
    socket.emit("device.values", { device: "d1", values: { rbw: 1000 } });
    expect(seen).toEqual([{ device: "d1", values: { rbw: 1000 } }]);
    client.close();
  });

  it("decodes a binary frame message and sends it to the frame subscribers", async () => {
    const { client, socket } = await connectedClient();
    const frames: DecodedFrame[] = [];
    client.on("frame", (frame) => frames.push(frame as DecodedFrame));
    socket.frame(
      buildFrame(testHeader(2), [
        Float32Array.from([1.5, -2.25, 3.125]),
        Float32Array.from([1, 2, -3, 4, 0.5, -0.25]),
      ]),
    );
    expect(frames).toHaveLength(1);
    expect(frames[0].header.device).toBe("d1");
    expect(frames[0].channels[0].values).toEqual(Float32Array.from([1.5, -2.25, 3.125]));
    expect(frames[0].channels[1].values).toEqual(Float32Array.from([1, 2, -3, 4, 0.5, -0.25]));
    client.close();
  });
});

describe("a connection that ends", () => {
  it("is reported once after hello, and late messages change nothing", async () => {
    const { client, socket } = await connectedClient();
    const seen: string[] = [];
    client.on("connection.lost", () => seen.push("lost"));
    client.on("device.values", () => seen.push("values"));
    client.on("frame", () => seen.push("frame"));
    const waiting = client.request("devices.list");
    socket.drop();
    socket.drop();
    socket.emit("device.values", { device: "d1", values: {} });
    socket.frame(buildFrame(testHeader(0), [new Float32Array(3), new Float32Array(6)]));
    await expect(waiting).rejects.toThrow("the connection closed");
    await expect(client.request("devices.list")).rejects.toThrow("not connected");
    expect(seen).toEqual(["lost"]);
  });

  it("is not reported for the client's own close", async () => {
    const { client, socket } = await connectedClient();
    const seen: string[] = [];
    client.on("connection.lost", () => seen.push("lost"));
    client.close();
    socket.drop();
    expect(seen).toEqual([]);
  });

  it("is not reported before hello answered; connect rejects", async () => {
    const socket = new FakeSocket();
    const client = new ProtocolClient("ws://test/ws", () => socket);
    const seen: string[] = [];
    client.on("connection.lost", () => seen.push("lost"));
    const hello = client.connect();
    socket.open();
    socket.drop();
    await expect(hello).rejects.toThrow("the connection closed");
    expect(seen).toEqual([]);
  });

  it("gives up a connection that went silent, after asking for a sign of life", async () => {
    vi.useFakeTimers();
    try {
      const { client, socket } = await connectedClient();
      let lost = 0;
      client.on("connection.lost", () => ++lost);
      vi.advanceTimersByTime(silence_ms + 1000);
      expect(JSON.parse(socket.sent.at(-1) ?? "")).toMatchObject({ id: 2, method: "devices.list" });
      socket.answer(2, { devices: [] });
      // An answer starts over; any message counts.
      vi.advanceTimersByTime(patience_ms - 1000);
      socket.emit("device.busy", {});
      vi.advanceTimersByTime(patience_ms);
      expect(lost).toBe(0);
      vi.advanceTimersByTime(silence_ms + 2000);
      expect(lost).toBe(1);
      await expect(client.request("devices.list")).rejects.toThrow("not connected");
      vi.advanceTimersByTime(60_000);
      expect(lost).toBe(1);
    } finally {
      vi.useRealTimers();
    }
  });
});

describe("perf", () => {
  /** The global the debug marks read; the tests set it and the afterEach takes it away again. */
  type MarkedGlobal = { __rfb_perf?: Record<string, { count: number; total: number; max: number }> };

  afterEach(() => {
    delete (globalThis as MarkedGlobal).__rfb_perf;
  });

  it("returns null and measures nothing when the flag is not set", () => {
    expect(perf("decode")).toBeNull();
    expect(() => perfDone(null, 0)).not.toThrow();
  });

  it("accumulates the measurements of one counter when the flag is set", () => {
    (globalThis as MarkedGlobal).__rfb_perf = {};
    const counter = perf("decode");
    expect(counter).not.toBeNull();
    expect(perf("decode")).toBe(counter); // the same name holds the same counter
    perfDone(counter, performance.now() - 5);
    perfDone(counter, performance.now() - 2);
    expect(counter?.count).toBe(2);
    expect(counter?.total).toBeGreaterThanOrEqual(7);
    expect(counter?.max).toBeGreaterThanOrEqual(5);
  });

  it("times a decoded binary frame message with the decode counter", async () => {
    (globalThis as MarkedGlobal).__rfb_perf = {};
    const { client, socket } = await connectedClient();
    socket.frame(buildFrame(testHeader(1), [Float32Array.from([1, 2, 3])]));
    const counter = perf("decode");
    expect(counter?.count).toBe(1);
    expect(counter?.total).toBeGreaterThanOrEqual(0);
    client.close();
  });
});

describe("ProtocolError", () => {
  it("says another client instead of a client id", () => {
    expect(new ProtocolError("busy", "the device is controlled by c7").message).toBe("the device is controlled by another client");
    expect(new ProtocolError("not_controller", "the device is controlled by nobody").message).toBe("the device is controlled by nobody");
  });
});

describe("what the client refuses or ignores", () => {
  /** A message whose header is the given text, followed by no data. */
  function headerOnly(header: string): ArrayBuffer {
    const bytes = new TextEncoder().encode(header);
    const buffer = new ArrayBuffer(4 + bytes.length);
    new DataView(buffer).setUint32(0, bytes.length, true);
    new Uint8Array(buffer, 4).set(bytes);
    return buffer;
  }

  it("says what is wrong with a frame message it cannot decode", () => {
    expect(() => decodeFrame(new ArrayBuffer(3))).toThrow("4-byte little-endian header length");
    expect(() => decodeFrame(headerOnly("{}").slice(0, 5))).toThrow("fewer bytes than its header length");
    expect(() => decodeFrame(headerOnly("{nonsense"))).toThrow("a JSON object");
    expect(() => decodeFrame(headerOnly('{"x":{"count":1}}'))).toThrow("channels and an x axis");
    expect(() => decodeFrame(headerOnly('{"channels":[]}'))).toThrow("channels and an x axis");
    const short = buildFrame(testHeader(0), [new Float32Array(3), new Float32Array(6)]);
    expect(() => decodeFrame(short.slice(0, short.byteLength - 4))).toThrow("fewer data bytes");
  });

  it("refuses a second connect, reports a socket that cannot open and fails what waits when it closes", async () => {
    const { client } = await connectedClient();
    await expect(client.connect()).rejects.toThrow("already connected");
    const waiting = client.request("devices.list");
    client.close();
    await expect(waiting).rejects.toThrow("the client closed");

    const socket = new FakeSocket();
    const failing = new ProtocolClient("ws://test/ws", () => socket);
    const hello = failing.connect();
    socket.onerror?.({});
    await expect(hello).rejects.toThrow("could not open");
  });

  it("ignores messages that are no response or event, and names an error that carries no code", async () => {
    const { client, socket } = await connectedClient();
    const waiting = client.request("devices.list");
    for (const data of ["{nonsense", "null", "7", '{"id":99,"result":1}', new Blob([])]) {
      socket.onmessage?.({ data });
    }
    socket.fail(2, {});
    await expect(waiting).rejects.toMatchObject({ name: "ProtocolError", code: "unknown", message: "" });
    expect(new ProtocolError("busy", "controlled by c12").message).toBe("controlled by another client");
    client.close();
  });
});
