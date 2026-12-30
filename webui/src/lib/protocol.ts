import type { EventParams } from "./events";
import type { MeasureHeader } from "./measure";
import type { Method, ServerEvent } from "./protocol_keys";

export type { Method, ServerEvent };

export interface HelloResult {
  server: string;
  protocol: number;
  run: string; // differs after every start of the server
}

interface ErrorBody {
  code: string;
  message: string;
  target?: string;
}

/** The call was not carried out. */
export class ProtocolError extends Error {
  readonly code: string;
  readonly target: string | undefined;

  /** `target` is the parameter id the error names, when it has one. */
  constructor(code: string, message: string, target?: string) {
    super(message);
    this.name = "ProtocolError";
    this.code = code;
    this.target = target;
  }
}

export interface Axis {
  start?: number;
  stop?: number;
  count?: number;
  points?: number[];
  unit?: string;
}

export interface ChannelSpec {
  id: string;
  unit: string;
  complex: boolean;
}

export interface InputWarning {
  state: "near" | "over";
  level: number; // the frame's highest level, dBm
  max: number; // the device's maximum safe input, dBm
}

export interface FrameHeader {
  device: string;
  stream: string;
  sequence: number;
  settings_sequence: number;
  time_start: string;
  time: string;
  device_sweep_count: number | null;
  x: Axis;
  y: Axis | null;
  channels: ChannelSpec[];
  provenance: Record<string, unknown>;
  info: Record<string, unknown>;
  complete: boolean;
  swept?: number; // the points a running sweep has measured
  gap: boolean;
  uncalibrated: boolean;
  overload: boolean;
  input_warning?: InputWarning | null;
  measure?: MeasureHeader;
}

/** A complex channel holds re and im back to back. */
export interface DecodedChannel {
  id: string;
  unit: string;
  complex: boolean;
  values: Float32Array;
}

export interface DecodedFrame {
  header: FrameHeader;
  channels: DecodedChannel[];
}

function axisCount(axis: Axis | undefined): number {
  if (axis === undefined) {
    throw new Error("a frame header has an x axis");
  }
  return axis.count ?? axis.points?.length ?? 0;
}

/** A little-endian uint32 header length, the JSON header, 0–3 zero bytes, then the channels as float32 little endian. */
export function decodeFrame(buffer: ArrayBuffer): DecodedFrame {
  if (buffer.byteLength < 4) {
    throw new Error("a frame message starts with a 4-byte little-endian header length");
  }
  const view = new DataView(buffer);
  const length = view.getUint32(0, true);
  if (4 + length > buffer.byteLength) {
    throw new Error("a frame message holds fewer bytes than its header length names");
  }
  let header: FrameHeader;
  try {
    header = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 4, length)));
  } catch {
    throw new Error("a frame header is a JSON object");
  }
  if (!Array.isArray(header.channels) || header.x === undefined) {
    throw new Error("a frame header has channels and an x axis");
  }
  // The padding aligns the data to 4 bytes and is not counted in the header length.
  const pad = (4 - (length % 4)) % 4;
  const xCount = axisCount(header.x);
  const yCount = header.y === null ? 1 : axisCount(header.y);
  let offset = 4 + length + pad;
  const channels: DecodedChannel[] = [];
  for (const spec of header.channels) {
    const count = xCount * yCount;
    const stride = spec.complex ? 8 : 4;
    if (offset + count * stride > buffer.byteLength) {
      throw new Error("a frame holds fewer data bytes than its channels name");
    }
    const values = new Float32Array(count * (spec.complex ? 2 : 1));
    for (let i = 0; i < values.length; ++i) {
      values[i] = view.getFloat32(offset, true);
      offset += 4;
    }
    channels.push({ id: spec.id, unit: spec.unit, complex: spec.complex, values });
  }
  return { header, channels };
}

export interface ProtocolSocket {
  binaryType: string;
  send(data: string): void;
  close(): void;
  onopen: (() => void) | null;
  onmessage: ((event: { data: unknown }) => void) | null;
  onerror: ((event: unknown) => void) | null;
  onclose: ((event: unknown) => void) | null;
}

/** Measured behind `window.__rfb_perf`, null while that is off. */
export function perf(name: string): { count: number; total: number; max: number } | null {
  const store = globalThis as { __rfb_perf?: Record<string, { count: number; total: number; max: number }> };
  if (store.__rfb_perf === undefined) {
    return null;
  }
  return (store.__rfb_perf[name] ??= { count: 0, total: 0, max: 0 });
}

/** `begin` is `performance.now()` when the measured work began. */
export function perfDone(counter: { count: number; total: number; max: number } | null, begin: number): void {
  if (counter === null) {
    return;
  }
  const ms = performance.now() - begin;
  counter.count += 1;
  counter.total += ms;
  counter.max = Math.max(counter.max, ms);
}

/** The browser reports no pulled cable, so after this silence the page asks for a sign of life. */
export const silence_ms = 5000;
/** The connection counts as lost after this much more. */
export const patience_ms = 15000;

function defaultUrl(): string {
  const scheme = window.location.protocol === "https:" ? "wss:" : "ws:";
  return `${scheme}//${window.location.host}/ws`;
}

export class ProtocolClient {
  /** once `hello` answered */
  server = "";
  #socket: ProtocolSocket | null = null;
  #nextId = 1;
  #pending = new Map<number, { resolve: (value: unknown) => void; reject: (error: Error) => void }>();
  #handlers = new Map<string, Set<(params: unknown) => void>>();
  #heard = 0; // Date.now() of the last message
  #asked: number | null = null; // when a sign of life was asked for; null once a message arrived
  #watchdog: ReturnType<typeof setInterval> | undefined;
  #url: string;
  #factory: (url: string) => ProtocolSocket;

  constructor(
    url?: string,
    factory: (url: string) => ProtocolSocket = (socketUrl) => {
      const socket = new WebSocket(socketUrl);
      return socket as unknown as ProtocolSocket;
    },
  ) {
    this.#url = url ?? defaultUrl();
    this.#factory = factory;
  }

  connect(): Promise<HelloResult> {
    if (this.#socket !== null) {
      return Promise.reject(new Error("the client is already connected"));
    }
    const socket = this.#factory(this.#url);
    socket.binaryType = "arraybuffer";
    this.#socket = socket;
    let greeted = false;
    return new Promise<HelloResult>((resolve, reject) => {
      const id = this.#nextId++;
      const answered = (value: unknown): void => {
        greeted = true;
        this.#watchdog = setInterval(() => this.#checkLife(ended), 1000);
        this.server = (value as HelloResult).server;
        resolve(value as HelloResult);
      };
      this.#pending.set(id, { resolve: answered, reject });
      socket.onopen = () => {
        socket.send(JSON.stringify({ id, method: "hello", params: { protocol: 2 } }));
      };
      // A message still queued on a socket the client has let go of changes nothing.
      socket.onmessage = (event) => {
        if (this.#socket === socket) {
          this.#heard = Date.now();
          this.#asked = null;
          this.#onMessage(event);
        }
      };
      socket.onerror = () => reject(new Error("the WebSocket could not open"));
      const ended = (): void => {
        if (this.#socket !== socket) {
          return; // `close` let go of it, or its end is known already
        }
        this.#socket = null;
        clearInterval(this.#watchdog);
        this.#failPending(new Error("the connection closed"));
        if (greeted) {
          this.#dispatch("connection.lost", undefined);
        }
      };
      socket.onclose = ended;
    });
  }

  request<T = unknown>(method: Method, params: Record<string, unknown> = {}): Promise<T> {
    const socket = this.#socket;
    if (socket === null) {
      return Promise.reject(new Error("the client is not connected"));
    }
    const id = this.#nextId++;
    return new Promise<T>((resolve, reject) => {
      this.#pending.set(id, { resolve: resolve as (value: unknown) => void, reject });
      socket.send(JSON.stringify({ id, method, params }));
    });
  }

  /** Also `"frame"` for the decoded binary frames and `"connection.lost"`. */
  on<Name extends ServerEvent | "frame" | "connection.lost">(event: Name, handler: (params: EventParams[Name]) => void): () => void {
    let handlers = this.#handlers.get(event);
    if (handlers === undefined) {
      handlers = new Set();
      this.#handlers.set(event, handlers);
    }
    handlers.add(handler as (params: unknown) => void);
    return () => {
      handlers.delete(handler as (params: unknown) => void);
    };
  }

  close(): void {
    const socket = this.#socket;
    this.#socket = null;
    clearInterval(this.#watchdog);
    this.#failPending(new Error("the client closed"));
    socket?.close();
  }

  #checkLife(ended: () => void): void {
    const now = Date.now();
    if (this.#asked !== null) {
      // The time since the question, not since the last message: a page that slept asks first.
      if (now - this.#asked >= patience_ms) {
        const socket = this.#socket;
        ended();
        socket?.close();
      }
    } else if (now - this.#heard >= silence_ms) {
      this.#asked = now;
      this.request("devices.list").catch(() => undefined);
    }
  }

  #failPending(error: Error): void {
    for (const pending of this.#pending.values()) {
      pending.reject(error);
    }
    this.#pending.clear();
  }

  /** One handler throwing must not stop the others. */
  #dispatch(event: string, params: unknown): void {
    for (const handler of [...(this.#handlers.get(event) ?? [])]) {
      try {
        handler(params);
      } catch (error) {
        console.error(`the handler of "${event}" threw`, error);
      }
    }
  }

  #onMessage(event: { data: unknown }): void {
    if (typeof event.data === "string") {
      let message: unknown;
      try {
        message = JSON.parse(event.data);
      } catch {
        return;
      }
      if (typeof message !== "object" || message === null) {
        return;
      }
      const record = message as Record<string, unknown>;
      if (typeof record.id === "number") {
        const pending = this.#pending.get(record.id);
        if (pending === undefined) {
          return;
        }
        this.#pending.delete(record.id);
        if (typeof record.error === "object" && record.error !== null) {
          const error = record.error as ErrorBody;
          pending.reject(new ProtocolError(error.code ?? "unknown", error.message ?? "", error.target));
        } else {
          pending.resolve(record.result);
        }
      } else if (typeof record.event === "string") {
        this.#dispatch(record.event, record.params);
      }
      return;
    }
    if (event.data instanceof ArrayBuffer) {
      const counter = perf("decode");
      const begin = counter === null ? 0 : performance.now();
      try {
        this.#dispatch("frame", decodeFrame(event.data));
      } catch {
        // A frame this client cannot decode is dropped; the text messages carry the state.
      }
      perfDone(counter, begin);
    }
  }
}
