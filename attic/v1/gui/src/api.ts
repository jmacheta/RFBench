// The engine's client API: JSON-RPC 2.0 in WebSocket text frames, traces in binary frames.
import type { MarkerValue } from "./markers.ts";
import type { LimitValue, MeasurementValue } from "./measure.ts";

export type Settings = Record<string, number | boolean | string>;

export interface Range {
  min: number;
  max: number;
}

export interface Limits {
  unit?: string;
  frequency_hz?: Range;
  span_hz?: Range;
  points?: Range;
  points_values?: number[];
  rbw_hz?: Range;
  rbw_values?: number[];
  attenuation_db?: Range;
  attenuation_step_db?: number;
  detectors?: string[];
  trace_modes?: string[];
  settable: string[];
}

export interface TraceHeader {
  type: "trace";
  subscription: string;
  sequence: number;
  points: number;
  start_hz: number;
  stop_hz: number;
  unit: string;
  calibration: string;
  level_accuracy_db?: number;
  enbw_hz?: number;
  flags: string[];
  start_ns: string;
  end_ns: string;
  sweep_time_s?: number;
  applied: Settings;
  negative_levels?: boolean;
  markers?: MarkerValue[];
  measurements?: MeasurementValue[];
  limits?: LimitValue[];
  math?: { offset_db: number; reference?: string };
}

export interface Trace {
  header: TraceHeader;
  levels: Float32Array;
  negativeLevels?: Float32Array; // the negative peaks, with the auto peak detector
}

export class RpcError extends Error {
  readonly code: number;
  readonly data: unknown;

  constructor(code: number, message: string, data: unknown) {
    super(message);
    this.code = code;
    this.data = data;
  }
}

// Decodes a binary frame: a little-endian uint32 header length, the JSON header, spaces up to a multiple of 4, float32 levels.
export function decodeFrame(frame: ArrayBuffer): Trace {
  const length = new DataView(frame).getUint32(0, true);
  const header = JSON.parse(new TextDecoder().decode(new Uint8Array(frame, 4, length))) as TraceHeader;
  const data = Math.ceil((4 + length) / 4) * 4;
  if (header.type !== "trace" || frame.byteLength < data + header.points * 4) {
    throw new Error(`a binary frame of ${frame.byteLength} bytes is no trace of ${header.points} points`);
  }
  // ponytail: Float32Array reads in the machine's byte order, little-endian on every machine a browser runs on today
  const levels = new Float32Array(frame, data, header.points);
  if (header.negative_levels === true && frame.byteLength >= data + header.points * 8) {
    return { header, levels, negativeLevels: new Float32Array(frame, data + header.points * 4, header.points) };
  }
  return { header, levels };
}

interface Pending {
  resolve: (result: unknown) => void;
  reject: (error: Error) => void;
}

export class Engine {
  onNotification: (method: string, params: Record<string, unknown>) => void = () => {};
  onTrace: (trace: Trace) => void = () => {};
  onClose: () => void = () => {};
  session = "";

  private readonly socket: WebSocket;
  private readonly pending = new Map<number, Pending>();
  private lastId = 0;

  private constructor(socket: WebSocket) {
    this.socket = socket;
    socket.binaryType = "arraybuffer";
    socket.onmessage = (event: MessageEvent) => this.receive(event.data as string | ArrayBuffer);
    socket.onclose = () => {
      for (const { reject } of this.pending.values()) {
        reject(new Error("the connection to the engine closed"));
      }
      this.pending.clear();
      this.onClose();
    };
  }

  // Opens the WebSocket and the session.
  static async connect(url: string, token: string): Promise<Engine> {
    const socket = new WebSocket(url);
    await new Promise<void>((resolve, reject) => {
      socket.onopen = () => resolve();
      socket.onerror = () => reject(new Error(`cannot connect to ${url}`));
    });
    const engine = new Engine(socket);
    const hello = await engine.call<{ session: string }>("session.hello", { api: 1, token, client: "gui" });
    engine.session = hello.session;
    return engine;
  }

  call<T>(method: string, params: object = {}): Promise<T> {
    const id = ++this.lastId;
    this.socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, { resolve: resolve as (result: unknown) => void, reject });
    });
  }

  private receive(data: string | ArrayBuffer): void {
    if (typeof data !== "string") {
      this.onTrace(decodeFrame(data));
      return;
    }
    const message = JSON.parse(data) as {
      id?: number;
      method?: string;
      params?: Record<string, unknown>;
      result?: unknown;
      error?: { code: number; message: string; data?: unknown };
    };
    if (message.method !== undefined) {
      this.onNotification(message.method, message.params ?? {});
      return;
    }
    const pending = message.id === undefined ? undefined : this.pending.get(message.id);
    if (pending === undefined) {
      return;
    }
    this.pending.delete(message.id as number);
    if (message.error !== undefined) {
      pending.reject(new RpcError(message.error.code, message.error.message, message.error.data));
    } else {
      pending.resolve(message.result);
    }
  }
}
