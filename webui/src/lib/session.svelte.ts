/** One session a device for the page, so a device is watched once however many panels show it. */

import { tick, untrack } from "svelte";
import { downloadBlob, base64Blob } from "./download";
import { levelOffset, levelView, type LevelPoint, type LevelState } from "./level";
import type { MonitorStatus } from "./monitor";
import type { ResponsePoint, ResponseReference } from "./response";
import { Profiles, RunState } from "./run.svelte";
import { formatQuantity, levelText, display_digits, errorMessage, formatValue, clockText } from "./format";
import { chips, runParameterOf } from "./groups";
import { displayName } from "./name";
import { actionModel, type ActionModel, type Jobs, type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
import type { ManualSession } from "./calibration";
import type { DeviceEvent, EventParams } from "./events";
import type { DecodedFrame, Method, ProtocolClient } from "./protocol";

const run_methods = { start: "run.start", continue: "run.continue", stop: "run.stop", clear: "run.clear" } as const;
const monitor_methods = { start: "monitor.start", stop: "monitor.stop", clear: "monitor.clear", events: "monitor.events" } as const;

export interface RecordingState {
  device: string;
  name: string;
  active: boolean;
  bytes: number;
  seconds: number;
  gaps: number;
  reason: string; // why it ended, "" while it runs
  limit_seconds?: number;
  limit_bytes?: number;
}

/** What `device.autoset` found. */
export interface FoundSignal {
  frequency: number;
  level: number;
  unit: string;
  stream: string;
  channel: string;
}

interface ListEntry {
  address: string;
  label?: string;
  serial?: string;
}

export interface LevelPrompt {
  operation: string;
  frequency_hz: number;
  level_dbm: number;
  output: boolean;
}

/** It lives here so the dialog finds it again after it was closed. */
export interface LevelRun {
  operation: string | null;
  name: string;
  manual: boolean; // the generator is set by hand
  started: number;
  check: boolean; // only whether the tone arrives
  points: LevelPoint[];
  prompt: LevelPrompt | null;
  done: DoneEvent | null;
}

export interface DoneEvent {
  operation: string;
  result?: Record<string, JsonValue>;
  error?: { code: string; message: string; target?: string };
  // Set when the devices could not be put back, whatever the outcome.
  restore_problem?: string;
}

export interface ResponseRun {
  operation: string | null;
  sweep: "frequency" | "level";
  logarithmic: boolean;
  points: ResponsePoint[];
  against: boolean; // shown against the reference it was measured with
  done: DoneEvent | null;
  ended: string; // ISO 8601, "" while it runs
}

interface RunResult {
  operation: string;
}

const log_lines = 20;

/** Undefined leaves the server's error to say it. */
const outcome = (event: DoneEvent): string | undefined => (event.error === undefined ? "done" : undefined);

export interface Running {
  label: string;
  fraction: number | null;
  note: string;
  cancellable: boolean;
  results?: SchemaParameter[]; // the action's, which name its result entries
  done?: (event: DoneEvent) => string | void; // a status text of its own
}

function formatResult(result: Record<string, JsonValue>, declared: SchemaParameter[] = []): string {
  const entries = Object.entries(result).map(([id, value]) => {
    const parameter = declared.find((entry) => entry.id === id);
    if (parameter?.type === "bytes") {
      return `${parameter.label || id}: saved as ${id}`;
    }
    const text = typeof value === "number" ? formatQuantity(value, parameter?.unit ?? "", display_digits) : formatValue(value);
    return `${parameter?.label || id}: ${text}`;
  });
  return entries.length === 0 ? "done" : entries.join(", ");
}

function saveFiles(event: DoneEvent, declared: SchemaParameter[] = []): void {
  for (const [id, value] of Object.entries(event.result ?? {})) {
    if (declared.find((entry) => entry.id === id)?.type === "bytes") {
      downloadBlob(base64Blob((value as { base64: string }).base64), id);
    }
  }
}

function doneText(event: DoneEvent, declared?: SchemaParameter[]): string {
  const outcome = event.error !== undefined ? (event.error.message === "" ? event.error.code : event.error.message) : formatResult(event.result ?? {}, declared);
  return event.restore_problem === undefined ? outcome : `${outcome}; the devices were not put back: ${event.restore_problem}`;
}

/** A shorter write would only make the card jump. */
const pending_after_ms = 300;

let openings = 0;

export class DeviceSession {
  readonly client: ProtocolClient;
  readonly deviceId: string;

  values = $state<Record<string, JsonValue>>({});
  schema = $state<SchemaJson | null>(null);
  jobs = $state<Jobs>({});
  error = $state<string | null>(null);
  refreshing = $state(false);
  listed = $state<ListEntry | null>(null);
  // Older frames are drawn greyed.
  lastWriteSequence = $state(0);
  busy = $state<{ until: string | null; note: string } | null>(null);
  now = $state(Date.now());
  commandError = $state<string | null>(null);
  // In the order they were opened: chip ids, measure, traces, markers.
  openKeys = $state<string[]>([]);
  private readonly openedAt = new Map<string, number>();
  // a frame ends it
  progress = $state<{ fraction: number | null; note: string } | null>(null);
  running = $state<Record<string, Running>>({});
  // null while it answers
  unresponsive = $state<string | null>(null);
  // It can wait for the running sweep to end.
  runPending = $state<boolean | null>(null);
  writing = $state<string[]>([]);
  // oldest first
  log = $state<{ level: string; message: string }[]>([]);
  recording = $state<RecordingState | null>(null);
  operationStatus = $state<{ label: string; text: string; error: boolean } | null>(null);
  level = $state<LevelState | null>(null);
  levelRun = $state<LevelRun | null>(null);
  runStarts = $state(0); // starts and continues from this page: its tiles switch to the result
  runZoom = $state.raw<{ start: number; stop: number } | { stream: string; center: number } | null>(null); // asked by the strip or the monitor, taken by the plot
  monitorStatus = $state.raw<MonitorStatus | null>(null);
  responseRun = $state<ResponseRun | null>(null);
  responseReference = $state.raw<ResponseReference | null>(null);
  readonly levelOffset = $derived(levelOffset(this.level));
  readonly shown = $derived(this.schema === null ? null : levelView(this.schema, this.values, this.levelOffset));
  // It lives here so the dialog finds it again after it was closed.
  calibration = $state<{ operation: string | null; ecal: string; done: DoneEvent | null } | null>(null);
  // Whoever started it.
  manual = $state<ManualSession | null>(null);
  manualEnded = $state<string | null>(null);
  manualStep = $state<{ operation: string | null; step: string; done: DoneEvent | null } | null>(null);
  // Assigned in the constructor, after the ids they read.
  readonly deviceName: string;
  readonly runs: RunState;
  private readonly profiles: Profiles;
  readonly runParameter = $derived(runParameterOf(this.schema));
  readonly singleAction = $derived((this.schema?.actions ?? []).find((candidate) => candidate.tag === "spectrum.single_sweep") ?? null);
  readonly measuresNetwork = $derived((this.schema?.parameters ?? []).some((parameter) => parameter.tag === "vna.parameters"));
  freshStarts = $state(0); // the presets and auto sets that finished here
  // null when the schema has no such parameter or the value is not known yet
  readonly continuous = $derived.by(() => {
    const parameter = (this.schema?.parameters ?? []).find((candidate) => candidate.tag === "spectrum.continuous");
    const value = parameter === undefined ? undefined : this.values[parameter.id];
    return typeof value === "boolean" ? value : null;
  });
  readonly busyText = $derived.by(() => {
    if (this.busy === null) {
      return "";
    }
    if (this.busy.until === null) {
      // The device waits for an external event and the note says which.
      return this.busy.note !== "" ? this.busy.note : "busy";
    }
    const end = Date.parse(this.busy.until);
    const left = Math.max(0, Math.ceil((end - this.now) / 1000));
    const clock = clockText(end);
    return `busy until ${clock} (${left} s)`;
  });
  readonly stripVisible = $derived(this.busy !== null || Object.keys(this.running).length > 0 || this.writing.length > 0 || this.operationStatus !== null);

  // Closed or left: there is nothing left to unwatch.
  private closed = false;
  private readonly reviveListeners: (() => void)[] = [];
  private readonly presetListeners: (() => void)[] = [];
  private readonly autosetListeners: ((found: FoundSignal | null) => void)[] = [];
  private readonly shownComputed = new Map<string, number>(); // computed stream id → tiles showing it
  private readonly lastFrames = new Map<string, DecodedFrame>();
  private readonly frameListeners = new Map<string, Set<(frame: DecodedFrame) => void>>();
  private viewers = 0; // the tiles drawing this device; without one it sends values only
  private ticker: ReturnType<typeof setInterval> | null = null;

  constructor(client: ProtocolClient, deviceId: string, profiles = new Profiles(client)) {
    this.client = client;
    this.deviceId = deviceId;
    this.profiles = profiles;
    this.runs = new RunState(client, deviceId, profiles, () => this.listed?.address);
    this.deviceName = $derived(
      this.listed !== null ? displayName(this.listed.label, this.listed.serial, this.listed.address) : (this.schema?.device_label ?? this.deviceId),
    );
  }

  /** A stopped device sends none, so a new listener starts with the last one there was. */
  onFrame(stream: string, listener: (frame: DecodedFrame) => void): () => void {
    const set = this.frameListeners.get(stream) ?? new Set();
    set.add(listener);
    this.frameListeners.set(stream, set);
    const last = this.lastFrames.get(stream);
    if (last !== undefined && untrack(() => this.continuous) === false) {
      queueMicrotask(() => set.has(listener) && this.lastFrames.get(stream) === last && listener(last));
    }
    return () => {
      set.delete(listener);
    };
  }

  onRevive(listener: () => void): void {
    this.reviveListeners.push(listener);
  }

  onPreset(listener: () => void): void {
    this.presetListeners.push(listener);
  }

  /** `found` is null for a network analyzer: only the page starts over. */
  onAutoset(listener: (found: FoundSignal | null) => void): void {
    this.autosetListeners.push(listener);
  }

  private setUpFor(found: FoundSignal | null): void {
    this.freshStarts += 1;
    for (const listener of this.autosetListeners) {
      listener(found);
    }
  }

  noteWrite = (sequence: number): void => {
    this.lastWriteSequence = Math.max(this.lastWriteSequence, sequence);
  };

  /** Named as pending after `pending_after_ms`, also when its chip is closed. */
  trackWrite = (label: string): ((refused?: string) => void) => {
    let shown = false;
    const timer = setTimeout(() => {
      shown = true;
      this.writing = [...this.writing, label];
    }, pending_after_ms);
    return (refused) => {
      clearTimeout(timer);
      if (refused !== undefined) {
        this.operationStatus = { label, text: refused, error: true };
      }
      if (shown) {
        const at = this.writing.indexOf(label);
        this.writing = this.writing.filter((_label, index) => index !== at);
      }
    };
  };

  /** When the last of the open keys was opened, over every device of the page. */
  get lastOpened(): number {
    return this.openedAt.get(this.openKeys.at(-1) ?? "") ?? 0;
  }

  toggleKey = (key: string): void => {
    this.openedAt.set(key, ++openings);
    this.openKeys = this.openKeys.includes(key) ? this.openKeys.filter((open) => open !== key) : [...this.openKeys, key];
  };

  closeLastKey = (): void => {
    this.openKeys = this.openKeys.slice(0, -1);
  };

  /** A stream computed from IQ only while a tile shows it. */
  private watchStreams(): void {
    // The server would refuse the watch of a closed device.
    if (this.closed || this.schema === null) {
      return;
    }
    const streams: Record<string, string> = {};
    for (const stream of this.schema.streams ?? []) {
      const wanted = this.viewers > 0 && (stream.source === undefined || (this.shownComputed.get(stream.id) ?? 0) > 0);
      streams[stream.id] = stream.kind !== "iq" && wanted ? "latest" : "none";
    }
    this.client.request("device.watch", { device: this.deviceId, streams }).catch((reason: unknown) => {
      console.error("device.watch failed", reason);
    });
  }

  /** The returned function gives the request up. */
  showFrames(): () => void {
    this.viewers += 1;
    if (this.viewers === 1) {
      this.watchStreams();
    }
    return () => {
      this.viewers -= 1;
      if (this.viewers === 0) {
        this.watchStreams();
      }
    };
  }

  /** The returned function gives the request up. */
  showComputed(stream: string): () => void {
    const count = this.shownComputed.get(stream) ?? 0;
    this.shownComputed.set(stream, count + 1);
    if (count === 0) {
      this.watchStreams();
    }
    return () => {
      const left = (this.shownComputed.get(stream) ?? 1) - 1;
      this.shownComputed.set(stream, left);
      if (left === 0) {
        this.watchStreams();
      }
    };
  }

  /** Events of another device pass by. */
  private on<Name extends DeviceEvent>(name: Name, handler: (event: EventParams[Name]) => void): void {
    this.client.on(name, (event) => {
      if ((event as { device: string }).device === this.deviceId) {
        handler(event);
      }
    });
  }

  start(): void {
    const client = this.client;
    // The subscriptions live as long as the page.
    this.on("device.schema", (event) => {
      const plots = (schema: SchemaJson | null): boolean => schema === null || (schema.streams ?? []).length > 0;
      if (plots(this.schema) !== plots(event.schema)) {
        this.openKeys = plots(event.schema) ? [] : chips(event.schema).map((chip) => chip.id);
      }
      this.schema = event.schema;
      this.jobs = event.jobs ?? {};
      const known = new Set((event.schema.parameters ?? []).map((parameter) => parameter.id));
      this.values = Object.fromEntries(Object.entries(this.values).filter(([valueId]) => known.has(valueId)));
      this.watchStreams();
    });
    this.on("device.values", (event) => {
      this.values = { ...this.values, ...event.values };
    });
    this.on("device.closed", () => {
      this.closed = true;
      this.level = null;
      this.levelRun = null;
      this.manual = null;
      this.manualEnded = null;
      this.manualStep = null;
      this.reviveIfOpen();
    });
    this.on("device.busy", (event) => {
      this.setBusy(event.busy ? { until: event.until ?? null, note: event.note ?? "" } : null);
    });
    client.on("operation.progress", (event) => {
      const held = this.running[event.operation];
      if (held !== undefined) {
        held.fraction = event.fraction ?? null;
        held.note = event.note ?? "";
      }
      if (event.point !== undefined && this.levelRun?.operation === event.operation) {
        this.levelRun.points = [...this.levelRun.points, event.point as LevelPoint];
      }
      if (event.point !== undefined && this.responseRun?.operation === event.operation) {
        this.responseRun.points = [...this.responseRun.points, event.point as ResponsePoint];
      }
    });
    this.on("device.progress", (event) => {
      this.progress = { fraction: event.fraction ?? null, note: event.note ?? "" };
    });
    this.on("device.unresponsive", (event) => {
      this.unresponsive = event.since;
    });
    this.on("device.log", (event) => {
      this.log = [...this.log.slice(1 - log_lines), { level: event.level, message: event.message }];
    });
    this.on("device.recording", (event) => {
      this.recording = event;
    });
    this.profiles.ask();
    this.on("run.status", (event) => this.runs.took(event.run));
    this.on("monitor.status", (event) => {
      this.monitorStatus = event.monitor;
    });
    client.on("operation.done", (event) => this.onDone(event));
    this.on("calibration.level", (event) => {
      this.level = { calibration: event.calibration, streams: event.streams };
    });
    client.on("calibration.level.prompt", (prompt) => {
      if (this.levelRun?.operation === prompt.operation) {
        this.levelRun.prompt = prompt;
      }
    });
    this.on("calibration.manual", (event) => {
      this.manual = event.session;
      this.manualEnded = event.reason ?? null;
      if (event.session === null) {
        this.manualStep = null;
      }
    });
    // Without a connection nothing is busy or running; the values and frames stay as last received.
    client.on("connection.lost", () => {
      this.setBusy(null);
      this.progress = null;
      this.unresponsive = null;
      this.recording = null;
      this.running = {};
      if (this.levelRun?.done === null) {
        this.levelRun = null;
      }
      if (this.responseRun?.done === null) {
        this.responseRun = null;
      }
      if (this.calibrating) {
        this.calibration = null;
        this.manualStep = null;
      }
    });
    client.on("frame", (event) => {
      if (event.header.device === this.deviceId) {
        if (event.header.swept === undefined) {
          this.progress = null;
        }
        this.lastFrames.set(event.header.stream, event);
        for (const listener of this.frameListeners.get(event.header.stream) ?? []) {
          listener(event);
        }
      }
    });
    this.bootstrap();
  }

  /** With `revived` a refused watch leaves the session closed instead of an error. */
  private bootstrap(revived = false): void {
    const client = this.client;
    const deviceId = this.deviceId;
    client.request("device.watch", { device: deviceId }).catch((reason: unknown) => {
      this.closed = true;
      if (!revived) {
        this.error = errorMessage(reason);
      }
    });
    client
      .request<{ devices: (ListEntry & { device: string })[] }>("devices.list")
      .then((result) => {
        const entry = result.devices.find((device) => device.device === deviceId);
        if (entry === undefined) {
          return;
        }
        this.listed = entry;
        this.runs.restore(entry.address);
      })
      .catch(() => {
        // Best effort: without it the device is named by its schema or id.
      });
  }

  /** A closed device may open again under the same id; a refused watch means it is not open yet. */
  revive(): void {
    if (!this.closed) {
      return;
    }
    this.closed = false;
    this.error = null;
    // The settings sequence starts over, and the server holds nothing of the old device.
    this.lastWriteSequence = 0;
    this.lastFrames.clear();
    this.progress = null;
    this.recording = null;
    this.monitorStatus = null;
    this.setBusy(null);
    for (const listener of this.reviveListeners) {
      listener();
    }
    this.bootstrap(true);
  }

  /** For a `device.close` that left the device open for others: the server dropped this page's watch. */
  leave(): void {
    this.closed = true;
  }

  /** Another client may have reopened it at once. */
  private reviveIfOpen(): void {
    this.client
      .request<{ devices: { device: string }[] }>("devices.list")
      .then((result) => {
        if (this.closed && result.devices.some((entry) => entry.device === this.deviceId)) {
          this.revive();
        }
      })
      .catch(() => {
        // Best effort: a later acquire of the session revives it.
      });
  }

  private setBusy(busy: { until: string | null; note: string } | null): void {
    this.busy = busy;
    if (this.ticker !== null) {
      clearInterval(this.ticker);
      this.ticker = null;
    }
    if (busy !== null && busy.until !== null) {
      this.now = Date.now();
      this.ticker = setInterval(() => {
        this.now = Date.now();
      }, 1000);
    }
  }

  private onDone(event: DoneEvent): void {
    const held = this.running[event.operation];
    if (held === undefined) {
      return; // another device's operation: every session hears every done event
    }
    delete this.running[event.operation];
    saveFiles(event, held.results);
    const text = held.done?.(event) ?? doneText(event, held.results);
    this.operationStatus = { label: held.label, text, error: event.error !== undefined };
  }

  private async startOperation(method: Method, params: Record<string, unknown>, running: Pick<Running, "label" | "cancellable" | "results" | "done">): Promise<string> {
    // The server answers before the operation reports anything.
    const { operation } = await this.client.request<RunResult>(method, { ...params, device: this.deviceId });
    this.running[operation] = { fraction: null, note: "", ...running };
    return operation;
  }

  async runAction(action: ActionModel, arguments_: Record<string, JsonValue> = {}): Promise<void> {
    try {
      await this.startOperation("device.run", { action: action.id, arguments: arguments_ }, { label: action.label, cancellable: action.cancellable, results: action.results });
    } catch (reason) {
      this.operationStatus = { label: action.label, text: errorMessage(reason), error: true };
    }
  }

  get calibrating(): boolean {
    return (this.calibration !== null && this.calibration.done === null) || (this.manualStep !== null && this.manualStep.done === null);
  }

  /** Which module port stands at which test port; measures no standard. */
  detectPorts(ecal: string, params: Record<string, unknown>): Promise<void> {
    return this.startWithModule("calibration.detect", "Port detection", ecal, params);
  }

  calibrate(ecal: string, params: Record<string, unknown>): Promise<void> {
    return this.startWithModule("calibration.run", "Calibration", ecal, params);
  }

  private async startWithModule(method: "calibration.detect" | "calibration.run", label: string, ecal: string, params: Record<string, unknown>): Promise<void> {
    this.calibration = { operation: null, ecal, done: null };
    this.operationStatus = null;
    try {
      this.calibration.operation = await this.startOperation(method, { ...params, ecal }, {
        label,
        cancellable: true,
        done: (event) => {
          if (this.calibration?.operation === event.operation) {
            this.calibration.done = event;
          }
          return outcome(event);
        },
      });
    } catch (reason) {
      this.calibration = null;
      throw reason;
    }
  }

  async startLevel(params: Record<string, unknown> & { name: string; check?: boolean }): Promise<void> {
    this.levelRun = { operation: null, name: params.name, manual: params.generator === "manual", started: Date.now(), check: params.check === true, points: [], prompt: null, done: null };
    this.operationStatus = null;
    try {
      this.levelRun.operation = await this.startOperation("calibration.level.run", params, {
        label: params.check === true ? "Connection check" : "Level calibration",
        cancellable: true,
        done: (event) => {
          if (this.levelRun?.operation === event.operation) {
            this.levelRun.done = event;
            this.levelRun.prompt = null;
          }
          return outcome(event);
        },
      });
    } catch (reason) {
      this.levelRun = null;
      throw reason;
    }
  }

  /** A zoom for the views open now: one that none takes is dropped. */
  askZoom(zoom: NonNullable<DeviceSession["runZoom"]>): void {
    this.runZoom = zoom;
    void tick().then(() => (this.runZoom = null));
  }

  /** `monitor.start`, `monitor.stop`, `monitor.clear` or `monitor.events`; a refusal throws. */
  monitor<T>(method: keyof typeof monitor_methods, params: Record<string, unknown> = {}): Promise<T> {
    return this.client.request<T>(monitor_methods[method], { ...params, device: this.deviceId });
  }

  /** `run.start`, `run.continue`, `run.stop` or `run.clear`; a refusal throws. */
  async run(method: keyof typeof run_methods, params: Record<string, unknown> = {}): Promise<void> {
    await this.client.request(run_methods[method], { ...params, device: this.deviceId });
    if (method === "start" || method === "continue") {
      this.runStarts += 1;
    }
  }

  /** The next run is measured against it; the one on screen goes back to its own levels. */
  setResponseReference(reference: ResponseReference | null): void {
    this.responseReference = reference;
    if (this.responseRun !== null) {
      this.responseRun.against = false;
    }
  }

  async startResponse(params: { sweep: "frequency" | "level"; log?: boolean } & Record<string, unknown>): Promise<void> {
    const reference = this.responseReference?.sweep === params.sweep ? this.responseReference.points : undefined;
    this.responseRun = { operation: null, sweep: params.sweep, logarithmic: params.log === true, points: [], against: reference !== undefined, done: null, ended: "" };
    this.operationStatus = null;
    try {
      this.responseRun.operation = await this.startOperation("response.run", { ...params, reference }, {
        label: "Response",
        cancellable: true,
        done: (event) => {
          if (this.responseRun?.operation === event.operation) {
            this.responseRun.done = event;
            this.responseRun.ended = new Date().toISOString();
          }
          return outcome(event);
        },
      });
    } catch (reason) {
      this.responseRun = null;
      throw reason;
    }
  }

  async preset(): Promise<void> {
    this.operationStatus = null;
    this.commandError = null;
    const done = (event: DoneEvent): string | void => {
      if (event.error !== undefined) {
        return;
      }
      const refused = ((event.result?.refused ?? []) as { id: string }[]).map(({ id }) => this.schema?.parameters?.find((parameter) => parameter.id === id)?.label || id);
      this.freshStarts += 1;
      for (const listener of this.presetListeners) {
        listener();
      }
      return refused.length === 0 ? "done" : `not set: ${refused.join(", ")}`;
    };
    try {
      await this.startOperation("device.preset", {}, { label: "Preset", cancellable: false, done });
    } catch (reason) {
      this.commandError = errorMessage(reason);
    }
  }

  /** An analyzer looks for the strongest signal; a network analyzer keeps its sweep, a calibration holds for it only. */
  async autoset(): Promise<void> {
    this.operationStatus = null;
    this.commandError = null;
    if (this.measuresNetwork) {
      this.setUpFor(null);
      return;
    }
    const done = (event: DoneEvent): string | void => {
      if (event.error !== undefined) {
        return;
      }
      const result = event.result as (FoundSignal & { found: true }) | { found: false } | undefined;
      if (result?.found !== true) {
        return "no signal found, nothing changed";
      }
      this.setUpFor(result);
      return `${formatQuantity(result.frequency, "Hz", 6)}, ${levelText(result.level, result.unit)}`;
    };
    try {
      await this.startOperation("device.autoset", {}, { label: "Auto set", cancellable: true, done });
    } catch (reason) {
      this.commandError = errorMessage(reason);
    }
  }

  async measureStep(step: string, title: string): Promise<void> {
    this.manualStep = { operation: null, step, done: null };
    this.operationStatus = null;
    try {
      this.manualStep.operation = await this.startOperation("calibration.manual.measure", { step }, {
        label: title,
        cancellable: true,
        done: (event) => {
          if (this.manualStep?.operation === event.operation) {
            this.manualStep.done = event;
          }
          return outcome(event);
        },
      });
    } catch (reason) {
      this.manualStep = null;
      throw reason;
    }
  }

  cancelOperation(operation: string): void {
    this.client.request("operation.cancel", { operation }).catch((reason: unknown) => {
      this.operationStatus = { label: this.running[operation]?.label ?? operation, text: errorMessage(reason), error: true };
    });
  }

  /** The shown frames are not greyed. */
  async setContinuous(run: boolean): Promise<void> {
    const parameter = this.runParameter;
    if (parameter === null) {
      return;
    }
    this.commandError = null;
    this.runPending = run;
    try {
      await this.send([[parameter.id, run]]);
    } catch (reason) {
      this.commandError = errorMessage(reason);
    }
    this.runPending = null;
  }

  /** A `rejected` outcome throws, as an error response does. */
  async write(id: string, value: unknown): Promise<void> {
    await this.writeAll([[id, value]]);
  }

  /** `writeAll` for a button or a key: a refusal stands in `commandError`. */
  async command(changes: [string, unknown][]): Promise<boolean> {
    this.commandError = null;
    try {
      await this.writeAll(changes);
      return true;
    } catch (reason) {
      this.commandError = errorMessage(reason);
      return false;
    }
  }

  /** In order; the first `rejected` outcome throws as `write` does. */
  async writeAll(changes: [string, unknown][]): Promise<void> {
    await this.send(changes, this.noteWrite);
  }

  /** `written` greys the frames of older settings, also when an entry was refused. */
  private async send(changes: [string, unknown][], written?: (sequence: number) => void): Promise<void> {
    const response = await this.client.request<{ results?: { outcome: string; message?: string }[]; settings_sequence?: number }>("device.write", {
      device: this.deviceId,
      changes,
    });
    written?.(response.settings_sequence ?? 0);
    const refused = response.results?.find((entry) => entry.outcome === "rejected");
    if (refused !== undefined) {
      throw new Error(refused.message ?? "rejected");
    }
  }

  /** A continuous sweep stops first, so one sweep stays. */
  async runSingle(): Promise<void> {
    if (this.singleAction !== null) {
      if (this.continuous === true) {
        await this.setContinuous(false);
        if (this.commandError !== null) {
          return;
        }
      }
      await this.runAction(actionModel(this.singleAction));
    }
  }

  async refresh(): Promise<void> {
    this.refreshing = true;
    this.error = null;
    try {
      const result = await this.client.request<{ values: Record<string, JsonValue> }>("device.read", { device: this.deviceId, ids: [], refresh: true });
      this.values = { ...this.values, ...result.values };
    } catch (reason) {
      this.error = errorMessage(reason);
    }
    this.refreshing = false;
  }
}

/** A session outlives its panels: unwatching would drop this client's traces, markers, limits and memories. */
export class SessionPool {
  private readonly entries = new Map<string, DeviceSession>();
  private readonly client: ProtocolClient;
  private readonly profiles: Profiles;

  constructor(client: ProtocolClient) {
    this.client = client;
    this.profiles = new Profiles(client);
  }

  acquire(deviceId: string): DeviceSession {
    let session = this.entries.get(deviceId);
    if (session === undefined) {
      // In a root of their own: the teardown of the component that asks first would freeze the deriveds.
      let made: DeviceSession | undefined;
      $effect.root(() => {
        made = new DeviceSession(this.client, deviceId, this.profiles);
      });
      // Vitest compiles for the server, where `$effect.root` runs nothing and deriveds are plain getters.
      session = made ?? new DeviceSession(this.client, deviceId, this.profiles);
      this.entries.set(deviceId, session);
      session.start();
    }
    session.revive(); // a panel that mounts for an id that opened again finds its session closed
    return session;
  }

  peek(deviceId: string): DeviceSession | undefined {
    return this.entries.get(deviceId);
  }

  get size(): number {
    return this.entries.size;
  }
}
