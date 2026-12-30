/** One session a device for the page, so a device is watched once however many panels show it. */

import { tick } from "svelte";
import { downloadBlob } from "./download";
import { levelOffset, levelView, type LevelPoint, type LevelState } from "./level";
import { decodeBytes } from "./measure";
import { layer_chips } from "./rendered";
import type { MonitorStatus } from "./monitor";
import type { ResponsePoint, ResponseReference } from "./response";
import { rbwOf, startParams, underWay, type Profile, type RunEstimate, type RunFields, type RunPlan, type RunStatus } from "./run";
import { formatQuantity, levelNumber, display_digits, errorMessage, formatValue } from "./format";
import { chips, runParameterOf } from "./groups";
import { displayName } from "./name";
import { actionModel, type ActionModel, type Jobs, type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
import type { ManualSession } from "./calibration";
import type { DecodedFrame, ProtocolClient } from "./protocol";
import { plan_prefix } from "./workspace_store";

const run_methods = { start: "run.start", continue: "run.continue", stop: "run.stop", clear: "run.clear" } as const;
const monitor_methods = { start: "monitor.start", stop: "monitor.stop", clear: "monitor.clear", events: "monitor.events" } as const;

/** A missing or broken entry gives none. */
function keptPlan(address: string): RunPlan | null {
  try {
    const kept = JSON.parse(sessionStorage.getItem(plan_prefix + address) ?? "null") as RunPlan | null;
    return kept !== null && Array.isArray(kept.profile?.steps) && Array.isArray(kept.off) ? kept : null;
  } catch {
    return null;
  }
}

interface SchemaEvent {
  device: string;
  schema: SchemaJson;
  jobs?: Jobs;
}

interface ValuesEvent {
  device: string;
  values: Record<string, JsonValue>;
}

interface BusyEvent {
  device: string;
  busy: boolean;
  until: string | null;
  note?: string;
}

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

interface ProgressEvent {
  operation: string;
  fraction: number | null;
  note?: string;
  point?: LevelPoint | ResponsePoint; // of a level calibration or a response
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
  done: DoneEvent | null;
  ended: string; // ISO 8601, "" while it runs
}

interface RunResult {
  operation: string;
}

const log_lines = 20;

export interface Running {
  label: string;
  fraction: number | null;
  note: string;
  cancellable: boolean;
  results?: SchemaParameter[]; // the action's, which name its result entries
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
      downloadBlob(new Blob([decodeBytes((value as { base64: string }).base64).buffer as ArrayBuffer]), id);
    }
  }
}

function doneText(event: DoneEvent, declared?: SchemaParameter[]): string {
  const outcome = event.error !== undefined ? (event.error.message === "" ? event.error.code : event.error.message) : formatResult(event.result ?? {}, declared);
  return event.restore_problem === undefined ? outcome : `${outcome}; the devices were not put back: ${event.restore_problem}`;
}

/** A shorter write would only make the card jump. */
const pending_after_ms = 300;

export class DeviceSession {
  readonly client: ProtocolClient;
  readonly deviceId: string;

  values = $state<Record<string, JsonValue>>({});
  schema = $state<SchemaJson | null>(null);
  jobs = $state<Jobs>({});
  units = $state<Record<string, string>>({});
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
  readonly openGroups = $derived(this.openKeys.filter((key) => !layer_chips.includes(key)));
  readonly measureOpen = $derived(this.openKeys.includes("measure"));
  readonly tracesOpen = $derived(this.openKeys.includes("traces"));
  readonly markersOpen = $derived(this.openKeys.includes("markers"));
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
  runStatus = $state.raw<RunStatus | null>(null);
  runPlan = $state.raw<RunPlan | null>(null);
  profiles = $state.raw<Profile[]>([]); // of the standards the server ships
  runEstimate = $state.raw<RunEstimate | null>(null); // of the next start
  private estimateTimer: ReturnType<typeof setTimeout> | undefined;
  private estimates = 0;
  runFields = $state.raw<RunFields | null>(null); // the form of a profile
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
  // Only while a `device.run` waits is an unknown operation's done event this device's.
  private starting = 0;

  // Assigned in the constructor, after the ids they read.
  readonly deviceName: string;
  readonly runParameter = $derived(runParameterOf(this.schema));
  readonly singleAction = $derived((this.schema?.actions ?? []).find((candidate) => candidate.tag === "spectrum.single_sweep") ?? null);
  readonly measuresNetwork = $derived((this.schema?.parameters ?? []).some((parameter) => parameter.tag === "vna.parameters"));
  freshStarts = $state(0); // the presets and auto sets that finished here
  private presetRun: string | null = null;
  private autosetRun: string | null = null;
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
    const clock = new Date(end).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
    return `busy until ${clock} (${left} s)`;
  });
  readonly stripVisible = $derived(this.busy !== null || Object.keys(this.running).length > 0 || this.writing.length > 0 || this.operationStatus !== null);
  readonly valueIds = $derived(Object.keys(this.values).sort());

  // Closed or left: there is nothing left to unwatch.
  private closed = false;
  private readonly reviveListeners: (() => void)[] = [];
  private readonly presetListeners: (() => void)[] = [];
  private readonly autosetListeners: ((found: FoundSignal | null) => void)[] = [];
  // The done event is queued before the `device.run` answer; an id seen done must not register afterwards.
  private readonly shownComputed = new Map<string, number>(); // computed stream id → tiles showing it
  private readonly finished = new Set<string>();
  private readonly early = new Map<string, DoneEvent>();
  private readonly lastFrames = new Map<string, DecodedFrame>();
  private readonly frameListeners = new Map<string, Set<(frame: DecodedFrame) => void>>();
  private viewers = 0; // the tiles drawing this device; without one it sends values only
  private ticker: ReturnType<typeof setInterval> | null = null;

  constructor(client: ProtocolClient, deviceId: string) {
    this.client = client;
    this.deviceId = deviceId;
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
    if (last !== undefined && this.continuous === false) {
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

  toggleKey = (key: string): void => {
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

  start(): void {
    const client = this.client;
    const deviceId = this.deviceId;
    // The subscriptions live as long as the page.
    client.on("device.schema", (params) => {
      const event = params as SchemaEvent;
      if (event.device !== deviceId) {
        return;
      }
      const plots = (schema: SchemaJson | null): boolean => schema === null || (schema.streams ?? []).length > 0;
      if (plots(this.schema) !== plots(event.schema)) {
        this.openKeys = plots(event.schema) ? [] : chips(event.schema).map((chip) => chip.id);
      }
      this.schema = event.schema;
      this.jobs = event.jobs ?? {};
      const next: Record<string, string> = {};
      for (const parameter of event.schema.parameters ?? []) {
        next[parameter.id] = parameter.unit ?? "";
      }
      this.units = next;
      this.values = Object.fromEntries(Object.entries(this.values).filter(([valueId]) => valueId in next));
      this.watchStreams();
    });
    client.on("device.values", (params) => {
      const event = params as ValuesEvent;
      if (event.device === deviceId) {
        this.values = { ...this.values, ...event.values };
      }
    });
    client.on("device.closed", (params) => {
      if ((params as { device: string }).device === deviceId) {
        this.closed = true;
        this.level = null;
        this.levelRun = null;
        this.manual = null;
        this.manualEnded = null;
        this.manualStep = null;
        this.reviveIfOpen();
      }
    });
    client.on("device.busy", (params) => {
      const event = params as BusyEvent;
      if (event.device === deviceId) {
        this.setBusy(event.busy ? { until: event.until ?? null, note: event.note ?? "" } : null);
      }
    });
    client.on("operation.progress", (params) => {
      const event = params as ProgressEvent;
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
    client.on("device.progress", (params) => {
      const event = params as { device: string; fraction: number | null; note?: string };
      if (event.device === deviceId) {
        this.progress = { fraction: event.fraction ?? null, note: event.note ?? "" };
      }
    });
    client.on("device.unresponsive", (params) => {
      const event = params as { device: string; since: string | null };
      if (event.device === deviceId) {
        this.unresponsive = event.since;
      }
    });
    client.on("device.log", (params) => {
      const event = params as { device: string; level: string; message: string };
      if (event.device === deviceId) {
        this.log = [...this.log.slice(1 - log_lines), { level: event.level, message: event.message }];
      }
    });
    client.on("device.recording", (params) => {
      const event = params as RecordingState;
      if (event.device === deviceId) {
        this.recording = event;
      }
    });
    client
      .request<{ profiles?: Profile[]; fields?: RunFields }>("run.profiles")
      .then((answer) => {
        this.profiles = answer.profiles ?? [];
        this.runFields = answer.fields ?? null;
      })
      .catch(() => {});
    client.on("run.status", (params) => {
      const event = params as { device: string; run: RunStatus | null };
      if (event.device === deviceId) {
        this.runStatus = event.run;
        // A page that did not start it takes the run's profile for the next start.
        if (event.run !== null && this.runPlan === null) {
          const off = event.run.steps.filter((step) => step.state === "off").map((step) => step.id);
          this.setPlan({ profile: event.run.profile, inputs: event.run.inputs, off, rbw: event.run.rbw });
        }
      }
    });
    client.on("monitor.status", (params) => {
      const event = params as { device: string; monitor: MonitorStatus | null };
      if (event.device === deviceId) {
        this.monitorStatus = event.monitor;
      }
    });
    client.on("operation.done", (params) => this.onDone(params as DoneEvent));
    client.on("calibration.level", (params) => {
      const event = params as LevelState & { device: string };
      if (event.device === deviceId) {
        this.level = { calibration: event.calibration, streams: event.streams };
      }
    });
    client.on("calibration.level.prompt", (params) => {
      const prompt = params as LevelPrompt;
      if (this.levelRun?.operation === prompt.operation) {
        this.levelRun.prompt = prompt;
      }
    });
    client.on("calibration.manual", (params) => {
      const event = params as { device: string; session: ManualSession | null; reason?: string };
      if (event.device === deviceId) {
        this.manual = event.session;
        this.manualEnded = event.reason ?? null;
        if (event.session === null) {
          this.manualStep = null;
        }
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
    client.on("frame", (params) => {
      const event = params as DecodedFrame;
      if (event.header.device === deviceId) {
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
        const plan = keptPlan(entry.address) ?? this.runPlan;
        if (plan !== null) {
          this.setPlan(plan);
        }
      })
      .catch(() => {
        // Best effort: without it the device is named by its schema or id.
      });
  }

  get isClosed(): boolean {
    return this.closed;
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
    this.finished.add(event.operation);
    const held = this.running[event.operation];
    const text = doneText(event, held?.results);
    if (held === undefined) {
      if (this.starting === 0) {
        return; // another device's operation: every session hears every done event
      }
      // The done event outran the answer of an instant operation: the run names it once it has the answer.
      this.early.set(event.operation, event);
      this.operationStatus = { label: event.operation, text, error: event.error !== undefined };
      return;
    }
    delete this.running[event.operation];
    saveFiles(event, held.results);
    if (this.levelRun?.operation === event.operation) {
      this.levelRun.done = event;
      this.levelRun.prompt = null;
      this.operationStatus = { label: held.label, text: event.error === undefined ? "done" : text, error: event.error !== undefined };
      return;
    }
    if (this.responseRun?.operation === event.operation) {
      this.responseRun.done = event;
      this.responseRun.ended = new Date().toISOString();
      this.operationStatus = { label: held.label, text: event.error === undefined ? "done" : text, error: event.error !== undefined };
      return;
    }
    if (this.presetRun === event.operation) {
      this.presetRun = null;
      const refused = ((event.result?.refused ?? []) as { id: string }[]).map(({ id }) => this.schema?.parameters?.find((parameter) => parameter.id === id)?.label || id);
      this.operationStatus = { label: held.label, text: event.error !== undefined ? text : refused.length === 0 ? "done" : `not set: ${refused.join(", ")}`, error: event.error !== undefined };
      if (event.error === undefined) {
        this.freshStarts += 1;
        for (const listener of this.presetListeners) {
          listener();
        }
      }
      return;
    }
    if (this.autosetRun === event.operation) {
      this.autosetRun = null;
      const result = event.result as (FoundSignal & { found: true }) | { found: false } | undefined;
      const at = result?.found === true ? `${formatQuantity(result.frequency, "Hz", 6)}, ${levelNumber(result.level, result.unit)} ${result.unit}` : "no signal found, nothing changed";
      this.operationStatus = { label: held.label, text: event.error !== undefined ? text : at, error: event.error !== undefined };
      if (result?.found === true) {
        this.setUpFor(result);
      }
      return;
    }
    if (this.manualStep !== null && this.manualStep.operation === event.operation) {
      this.manualStep.done = event;
    }
    if (this.manualStep?.operation === event.operation || this.calibration?.operation === event.operation) {
      if (this.calibration?.operation === event.operation) {
        this.calibration.done = event;
      }
      this.operationStatus = { label: held.label, text: event.error === undefined ? "done" : text, error: event.error !== undefined };
      return;
    }
    this.operationStatus = { label: held.label, text, error: event.error !== undefined };
  }

  async runAction(action: ActionModel, arguments_: Record<string, JsonValue> = {}): Promise<void> {
    this.starting += 1;
    try {
      const result = await this.client.request<RunResult>("device.run", { device: this.deviceId, action: action.id, arguments: arguments_ });
      if (this.finished.has(result.operation)) {
        const done = this.early.get(result.operation);
        if (done !== undefined) {
          saveFiles(done, action.results);
          this.operationStatus = { label: action.label, text: doneText(done, action.results), error: done.error !== undefined };
        }
        return;
      }
      this.running[result.operation] = { label: action.label, fraction: null, note: "", cancellable: action.cancellable, results: action.results };
    } catch (reason) {
      this.operationStatus = { label: action.label, text: errorMessage(reason), error: true };
    } finally {
      this.starting -= 1;
    }
  }

  get calibrating(): boolean {
    return (this.calibration !== null && this.calibration.done === null) || (this.manualStep !== null && this.manualStep.done === null);
  }

  async startCalibration(ecal: string, params: Record<string, unknown>, detect = false): Promise<void> {
    this.calibration = { operation: null, ecal, done: null };
    this.operationStatus = null;
    try {
      // The server answers before the operation reports anything.
      const method = detect ? "calibration.detect" : "calibration.run";
      const { operation } = await this.client.request<RunResult>(method, { ...params, device: this.deviceId, ecal });
      this.calibration.operation = operation;
      this.running[operation] = { label: detect ? "Port detection" : "Calibration", fraction: null, note: "", cancellable: true };
    } catch (reason) {
      this.calibration = null;
      throw reason;
    }
  }

  async startLevel(params: Record<string, unknown> & { name: string; check?: boolean }): Promise<void> {
    this.levelRun = { operation: null, name: params.name, manual: params.generator === "manual", started: Date.now(), check: params.check === true, points: [], prompt: null, done: null };
    this.operationStatus = null;
    try {
      const { operation } = await this.client.request<RunResult>("calibration.level.run", { ...params, device: this.deviceId });
      this.levelRun.operation = operation;
      this.running[operation] = { label: params.check === true ? "Connection check" : "Level calibration", fraction: null, note: "", cancellable: true };
    } catch (reason) {
      this.levelRun = null;
      throw reason;
    }
  }

  setPlan(plan: RunPlan | null): void {
    this.runPlan = plan;
    const address = this.listed?.address;
    if (address === undefined) {
      return; // stored when the list names the device
    }
    try {
      if (plan === null) {
        sessionStorage.removeItem(plan_prefix + address);
      } else {
        sessionStorage.setItem(plan_prefix + address, JSON.stringify(plan));
      }
    } catch {
      // without storage it goes with the page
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

  /** The time of the next start, asked 300 ms after the last change. */
  askEstimate(stream: string): void {
    clearTimeout(this.estimateTimer);
    this.estimateTimer = setTimeout(() => void this.estimate(stream), 300);
  }

  private async estimate(stream: string): Promise<void> {
    const plan = this.runPlan;
    if (plan === null || (this.runStatus !== null && underWay(this.runStatus))) {
      return;
    }
    const asked = ++this.estimates;
    // A refusal is Start's to say: there is just no time then.
    const answer = await this.client.request<RunEstimate>("run.estimate", { ...startParams(stream, plan), device: this.deviceId }).catch(() => null);
    if (asked === this.estimates) {
      this.runEstimate = answer;
    }
  }

  /** `run.start`, `run.continue`, `run.stop` or `run.clear`; a refusal throws. */
  async run(method: keyof typeof run_methods, params: Record<string, unknown> = {}): Promise<void> {
    await this.client.request(run_methods[method], { ...params, device: this.deviceId });
    if (method === "start" || method === "continue") {
      this.runStarts += 1;
    }
  }

  async startResponse(params: { sweep: "frequency" | "level"; log?: boolean } & Record<string, unknown>): Promise<void> {
    this.responseRun = { operation: null, sweep: params.sweep, logarithmic: params.log === true, points: [], done: null, ended: "" };
    this.operationStatus = null;
    try {
      const { operation } = await this.client.request<RunResult>("response.run", { ...params, device: this.deviceId });
      this.responseRun.operation = operation;
      this.running[operation] = { label: "Response", fraction: null, note: "", cancellable: true };
    } catch (reason) {
      this.responseRun = null;
      throw reason;
    }
  }

  async preset(): Promise<void> {
    this.operationStatus = null;
    this.commandError = null;
    try {
      const { operation } = await this.client.request<RunResult>("device.preset", { device: this.deviceId });
      this.presetRun = operation;
      this.running[operation] = { label: "Preset", fraction: null, note: "", cancellable: false };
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
    try {
      const { operation } = await this.client.request<RunResult>("device.autoset", { device: this.deviceId });
      this.autosetRun = operation;
      this.running[operation] = { label: "Auto set", fraction: null, note: "", cancellable: true };
    } catch (reason) {
      this.commandError = errorMessage(reason);
    }
  }

  async measureStep(step: string, title: string): Promise<void> {
    this.manualStep = { operation: null, step, done: null };
    this.operationStatus = null;
    try {
      const { operation } = await this.client.request<RunResult>("calibration.manual.measure", { device: this.deviceId, step });
      this.manualStep.operation = operation;
      this.running[operation] = { label: title, fraction: null, note: "", cancellable: true };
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

  constructor(client: ProtocolClient) {
    this.client = client;
  }

  acquire(deviceId: string): DeviceSession {
    let session = this.entries.get(deviceId);
    if (session === undefined) {
      // In a root of their own: the teardown of the component that asks first would freeze the deriveds.
      let made: DeviceSession | undefined;
      $effect.root(() => {
        made = new DeviceSession(this.client, deviceId);
      });
      // Vitest compiles for the server, where `$effect.root` runs nothing and deriveds are plain getters.
      session = made ?? new DeviceSession(this.client, deviceId);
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
