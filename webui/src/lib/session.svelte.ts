/**
 * The device session store: everything the screen knows about one open device (schema, values, busy state,
 * operations, frames) in one object that every panel of the device shares, so the device is watched once however many
 * tiles show it. `SessionPool` counts the panels that hold a session.
 */

import { downloadBlob } from "./download";
import { levelOffset, levelView, type LevelPoint, type LevelState } from "./level";
import { decodeBytes } from "./measure";
import { layer_chips } from "./rendered";
import { formatQuantity, display_digits, errorMessage, formatValue } from "./format";
import { chips, runParameterOf } from "./groups";
import { displayName } from "./name";
import { actionModel, type ActionModel, type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
import type { ManualSession } from "./calibration";
import type { DecodedFrame, ProtocolClient } from "./protocol";

interface SchemaEvent {
  device: string;
  schema: SchemaJson;
}

interface ValuesEvent {
  device: string;
  values: Record<string, JsonValue>;
}

/** The params of the `device.busy` event. */
interface BusyEvent {
  device: string;
  busy: boolean;
  until: string | null;
  note?: string;
}

/** The params of the `device.recording` event: how far the device's IQ recording has come. */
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

/** One entry of `devices.list`. */
interface ListEntry {
  address: string;
  label?: string;
  serial?: string;
}

/** The params of the `operation.progress` event. */
interface ProgressEvent {
  operation: string;
  fraction: number | null;
  note?: string;
  point?: LevelPoint; // of a level calibration
}

/** What a level calibration with a generator set by hand asks for. */
export interface LevelPrompt {
  operation: string;
  frequency_hz: number;
  level_dbm: number;
  output: boolean;
}

/** A level calibration this window started: it lives here so the dialog finds it again after it was closed. */
export interface LevelRun {
  operation: string | null;
  name: string;
  started: number;
  check: boolean; // only whether the tone arrives
  points: LevelPoint[];
  prompt: LevelPrompt | null;
  done: DoneEvent | null;
}

/** The params of the `operation.done` event. */
export interface DoneEvent {
  operation: string;
  result?: Record<string, JsonValue>;
  error?: { code: string; message: string; target?: string };
  // A calibration that could not put the devices back, whatever its outcome.
  restore_problem?: string;
}

/** The spurious search over all ranges this window started, and its `operation.done` with the time it came. */
export interface SpurRun {
  operation: string | null;
  stream: string;
  done: DoneEvent | null;
  ended: string; // ISO 8601, "" while it runs
}

/** The result entries of one `device.run` response. */
interface RunResult {
  operation: string;
}

/** The `device.log` lines a session keeps. */
const log_lines = 20;

/** One operation that runs; the status strip shows its progress and its Cancel button. */
export interface Running {
  label: string;
  fraction: number | null;
  note: string;
  cancellable: boolean;
  results?: SchemaParameter[]; // the action's, which name its result entries
}

/**
 * The result of a finished operation as text: every entry as `label value unit`, the label and unit from the action's
 * `results`.
 *
 * @param result the operation's result entries
 * @param declared the action's result parameters
 *
 * @return the text, `done` without entries
 */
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

/**
 * Downloads every `bytes` entry of a finished operation as a file named by the entry's id.
 *
 * @param event the done event
 * @param declared the action's result parameters
 */
function saveFiles(event: DoneEvent, declared: SchemaParameter[] = []): void {
  for (const [id, value] of Object.entries(event.result ?? {})) {
    if (declared.find((entry) => entry.id === id)?.type === "bytes") {
      downloadBlob(new Blob([decodeBytes((value as { base64: string }).base64).buffer as ArrayBuffer]), id);
    }
  }
}

/** What the status strip says of a done event. */
function doneText(event: DoneEvent, declared?: SchemaParameter[]): string {
  const outcome = event.error !== undefined ? (event.error.message === "" ? event.error.code : event.error.message) : formatResult(event.result ?? {}, declared);
  return event.restore_problem === undefined ? outcome : `${outcome}; the devices were not put back: ${event.restore_problem}`;
}

/** How long a write waits before the card says it is pending: shorter ones would only make the card jump. */
const pending_after_ms = 300;

/** One open device as the screen sees it. */
export class DeviceSession {
  readonly client: ProtocolClient;
  readonly deviceId: string;

  values = $state<Record<string, JsonValue>>({});
  schema = $state<SchemaJson | null>(null);
  units = $state<Record<string, string>>({});
  error = $state<string | null>(null);
  refreshing = $state(false);
  // The `devices.list` entry; its address, label and serial give the device its display name.
  listed = $state<ListEntry | null>(null);
  // The settings sequence of the last write; frames older than it are drawn greyed.
  lastWriteSequence = $state(0);
  busy = $state<{ until: string | null; note: string } | null>(null);
  now = $state(Date.now());
  // Why the last Run/Stop or menu write was refused.
  commandError = $state<string | null>(null);
  // The open keys of the device's card in the order they were opened, none by default: chip ids, measure, traces, markers.
  openKeys = $state<string[]>([]);
  readonly openGroups = $derived(this.openKeys.filter((key) => !layer_chips.includes(key)));
  readonly measureOpen = $derived(this.openKeys.includes("measure"));
  readonly tracesOpen = $derived(this.openKeys.includes("traces"));
  readonly markersOpen = $derived(this.openKeys.includes("markers"));
  // The running sweep's progress (`device.progress`); a frame ends it.
  progress = $state<{ fraction: number | null; note: string } | null>(null);
  running = $state<Record<string, Running>>({});
  // Since when the device has not answered (`device.unresponsive`); null while it answers.
  unresponsive = $state<string | null>(null);
  // The Run/Stop write under way: it can wait for the running sweep to end.
  runPending = $state<boolean | null>(null);
  // The labels of the field writes that have waited long enough to be told on the card.
  writing = $state<string[]>([]);
  // The last lines the device logged (`device.log`), oldest first.
  log = $state<{ level: string; message: string }[]>([]);
  // The IQ recording, running or the last one this window heard of.
  recording = $state<RecordingState | null>(null);
  operationStatus = $state<{ label: string; text: string; error: boolean } | null>(null);
  // The level calibration of this receiver as the server tells it, and the run this window started.
  level = $state<LevelState | null>(null);
  levelRun = $state<LevelRun | null>(null);
  spurRun = $state<SpurRun | null>(null);
  // The schema and values as the screen shows them: a calibrated receiver's reference level in dBm.
  readonly levelOffset = $derived(levelOffset(this.level));
  readonly shown = $derived(this.schema === null ? null : levelView(this.schema, this.values, this.levelOffset));
  // The calibration this window started on this VNA: the module it uses, and its `operation.done` once it ended. It
  // lives here so the dialog finds it again after it was closed.
  calibration = $state<{ operation: string | null; ecal: string; done: DoneEvent | null } | null>(null);
  // The manual calibration of this VNA as the server tells it, whoever started it, and why the last one ended.
  manual = $state<ManualSession | null>(null);
  manualEnded = $state<string | null>(null);
  // The last step this window measured, with its `operation.done` once it ended.
  manualStep = $state<{ operation: string | null; step: string; done: DoneEvent | null } | null>(null);
  // The `device.run` requests under way: only then is an unknown operation's done event this device's.
  private starting = 0;

  // Assigned in the constructor, after the ids they read.
  readonly deviceName: string;
  // The writable boolean parameter tagged `spectrum.continuous` and the action tagged `spectrum.single_sweep`; the
  // Run/Stop and Single buttons exist only for a schema that has them.
  readonly runParameter = $derived(runParameterOf(this.schema));
  readonly singleAction = $derived((this.schema?.actions ?? []).find((candidate) => candidate.tag === "spectrum.single_sweep") ?? null);
  // Whether the device sweeps on its own; null when the schema has no such parameter or the value is not known yet.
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
      // No end in sight: the device waits for an external event and the note says which.
      return this.busy.note !== "" ? this.busy.note : "busy";
    }
    const end = Date.parse(this.busy.until);
    const left = Math.max(0, Math.ceil((end - this.now) / 1000));
    const clock = new Date(end).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
    return `busy until ${clock} (${left} s)`;
  });
  readonly stripVisible = $derived(this.busy !== null || Object.keys(this.running).length > 0 || this.writing.length > 0 || this.operationStatus !== null);
  readonly valueIds = $derived(Object.keys(this.values).sort());

  // The device closed (`device.closed`) or this page left it: there is nothing left to unwatch.
  private closed = false;
  private readonly reviveListeners: (() => void)[] = [];
  // The server queues an operation's `done` event before its `device.run` answer, so a fast operation can finish before
  // its answer arrives; the ids seen done must not register afterwards.
  private readonly shownComputed = new Map<string, number>(); // computed stream id → tiles showing it
  private readonly finished = new Set<string>();
  private readonly early = new Map<string, DoneEvent>();
  private readonly lastFrames = new Map<string, DecodedFrame>();
  private readonly frameListeners = new Map<string, Set<(frame: DecodedFrame) => void>>();
  private viewers = 0; // the tiles drawing this device; without one it sends values only
  private ticker: ReturnType<typeof setInterval> | null = null;

  /**
   * @param client the protocol client
   * @param deviceId the device id
   */
  constructor(client: ProtocolClient, deviceId: string) {
    this.client = client;
    this.deviceId = deviceId;
    this.deviceName = $derived(
      this.listed !== null ? displayName(this.listed.label, this.listed.serial, this.listed.address) : (this.schema?.device_label ?? this.deviceId),
    );
  }

  /**
   * Calls `listener` with every frame of a stream, as it arrives. A stopped device sends none, so a new listener (a
   * tile of a changed layout) starts with the last one there was.
   *
   * @param stream the stream id
   * @param listener the callback
   *
   * @return the function that removes it
   */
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

  /** Calls `listener` each time the session starts over on a device that opened again. */
  onRevive(listener: () => void): void {
    this.reviveListeners.push(listener);
  }

  /** Records the settings sequence of a write so the plots can grey older frames. */
  noteWrite = (sequence: number): void => {
    this.lastWriteSequence = sequence;
  };

  /**
   * Follows one write of a field: the card names it as pending once it has waited `pending_after_ms`, whether or not
   * its chip is still open. Ending it takes the name away; a write refused while its field is gone is told in the
   * card's status strip.
   *
   * @param label the field's label
   *
   * @return ends the write, with why it was refused when nobody else shows that
   */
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

  /** Opens or closes a key of the card; the others stay as they are. */
  toggleKey = (key: string): void => {
    this.openKeys = this.openKeys.includes(key) ? this.openKeys.filter((open) => open !== key) : [...this.openKeys, key];
  };

  /** Closes the key opened last, as Escape does on an analyzer's menu. */
  closeLastKey = (): void => {
    this.openKeys = this.openKeys.slice(0, -1);
  };

  /**
   * Sends the delivery mode of every stream: each trace stream of the device "latest", a stream the server computes
   * from IQ only while a tile shows it, every other stream none.
   */
  private watchStreams(): void {
    // A closed device: the session no longer has it open, and the server would refuse the watch.
    if (this.closed || this.schema === null) {
      return;
    }
    const streams: Record<string, string> = {};
    for (const stream of this.schema.streams ?? []) {
      const wanted = this.viewers > 0 && (stream.source === undefined || (this.shownComputed.get(stream.id) ?? 0) > 0);
      streams[stream.id] = (stream.kind ?? "trace") === "trace" && wanted ? "latest" : "none";
    }
    this.client.request("device.watch", { device: this.deviceId, streams }).catch((reason: unknown) => {
      console.error("device.watch failed", reason);
    });
  }

  /**
   * Asks for the device's frames while a tile draws it.
   *
   * @return gives the request up again
   */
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

  /**
   * Asks for a computed stream while a tile shows it.
   *
   * @param stream the computed stream's id
   *
   * @return gives the request up again
   */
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

  /** Starts watching: subscribes to the device's events and asks the server for its schema, values and frames. */
  start(): void {
    const client = this.client;
    const deviceId = this.deviceId;
    // The subscriptions live as long as the session, which lives as long as the page.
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
        this.levelRun.points = [...this.levelRun.points, event.point];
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
      if (this.calibrating) {
        this.calibration = null;
        this.manualStep = null;
      }
    });
    client.on("frame", (params) => {
      const event = params as DecodedFrame;
      if (event.header.device === deviceId) {
        this.progress = null;
        this.lastFrames.set(event.header.stream, event);
        for (const listener of this.frameListeners.get(event.header.stream) ?? []) {
          listener(event);
        }
      }
    });
    this.bootstrap();
  }

  /**
   * Watches the device and reads what it is called.
   *
   * @param revived true when the device had closed; a refused watch then leaves the session closed instead of an error
   */
  private bootstrap(revived = false): void {
    const client = this.client;
    const deviceId = this.deviceId;
    client.request("device.watch", { device: deviceId }).catch((reason: unknown) => {
      this.closed = true;
      if (!revived) {
        this.error = errorMessage(reason);
      }
    });
    // The label and serial that name the device come from devices.list.
    client
      .request<{ devices: (ListEntry & { device: string })[] }>("devices.list")
      .then((result) => {
        const entry = result.devices.find((device) => device.device === deviceId);
        if (entry === undefined) {
          return;
        }
        this.listed = entry;
      })
      .catch(() => {
        // Best effort: without it the device is named by its schema or id.
      });
  }

  /** Whether the device closed and the session has not seen it open again. */
  get isClosed(): boolean {
    return this.closed;
  }

  /**
   * A closed device may open again under the same id: this watches it anew and clears the closed state; a refused watch
   * means it is not open yet, and the session stays closed.
   */
  revive(): void {
    if (!this.closed) {
      return;
    }
    this.closed = false;
    this.error = null;
    // The device opened anew: its settings sequence starts over, and the server holds nothing of the old one.
    this.lastWriteSequence = 0;
    this.lastFrames.clear();
    this.progress = null;
    this.recording = null;
    this.setBusy(null);
    for (const listener of this.reviveListeners) {
      listener();
    }
    this.bootstrap(true);
  }

  /** After a `device.close` that left the device open for others: the server dropped this page's watch, the next panel watches again. */
  leave(): void {
    this.closed = true;
  }

  /** After a `device.closed`: asks the server whether the id is open again, as it is when another client reopened it at once. */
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

  /** Sets the busy state; the countdown ticks every second while an end is in sight. */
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
    if (this.spurRun?.operation === event.operation) {
      this.spurRun.done = event;
      this.spurRun.ended = new Date().toISOString();
      this.operationStatus = { label: held.label, text: event.error === undefined ? "done" : text, error: event.error !== undefined };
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

  /**
   * Sends `device.run` and records the operation, so that its progress and its done find it.
   *
   * @param action the action to run
   * @param arguments_ the action's arguments; empty when the action takes none
   */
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

  /** Whether a calibration this window started on the device is under way. */
  get calibrating(): boolean {
    return (this.calibration !== null && this.calibration.done === null) || (this.manualStep !== null && this.manualStep.done === null);
  }

  /**
   * Sends `calibration.run`, or `calibration.detect`, for this VNA; its progress shows in the status strip like an action's. A refusal rejects.
   *
   * @param ecal the module's device id
   * @param params the request's fields beside `device` and `ecal`
   * @param detect true to find the ports only
   */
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

  /**
   * Sends `calibration.level.run`; its progress shows in the status strip and in the dialog. A refusal rejects.
   *
   * @param params the request's fields beside `device`
   */
  async startLevel(params: Record<string, unknown> & { name: string; check?: boolean }): Promise<void> {
    this.levelRun = { operation: null, name: params.name, started: Date.now(), check: params.check === true, points: [], prompt: null, done: null };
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

  /**
   * Sends `spurious.run`; its progress shows in the status strip and in the range table. A refusal rejects.
   *
   * @param stream the spectrum stream to search
   * @param params the request's fields beside `device` and `stream`
   */
  async startSpurious(stream: string, params: Record<string, unknown>): Promise<void> {
    this.spurRun = { operation: null, stream, done: null, ended: "" };
    this.operationStatus = null;
    try {
      const { operation } = await this.client.request<RunResult>("spurious.run", { ...params, device: this.deviceId, stream });
      this.spurRun.operation = operation;
      this.running[operation] = { label: "Spurious search", fraction: null, note: "", cancellable: true };
    } catch (reason) {
      this.spurRun = null;
      throw reason;
    }
  }

  /**
   * Sends `calibration.manual.measure` for one step; its progress shows in the status strip. A refusal rejects.
   *
   * @param step the step id
   * @param title the step in words
   */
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

  /**
   * Asks the server to cancel a running operation; its done event then reports it as cancelled.
   *
   * @param operation the operation id
   */
  cancelOperation(operation: string): void {
    this.client.request("operation.cancel", { operation }).catch((reason: unknown) => {
      this.operationStatus = { label: this.running[operation]?.label ?? operation, text: errorMessage(reason), error: true };
    });
  }

  /**
   * Starts or stops the continuous sweep; the shown frames stay as they are (the write does not grey them).
   *
   * @param run true to sweep continuously, false to stop
   */
  async setContinuous(run: boolean): Promise<void> {
    const parameter = this.runParameter;
    if (parameter === null) {
      return;
    }
    this.commandError = null;
    this.runPending = run;
    try {
      await this.write(parameter.id, run);
    } catch (reason) {
      this.commandError = errorMessage(reason);
    }
    this.runPending = null;
  }

  /**
   * Writes one parameter; a `rejected` outcome throws with the plugin's message, as an error response does.
   *
   * @param id the parameter id
   * @param value the value to write
   */
  async write(id: string, value: unknown): Promise<void> {
    await this.writeAll([[id, value]]);
  }

  /**
   * Writes several parameters in one request, in order; the first `rejected` outcome throws as `write` does.
   *
   * @param changes the parameter ids and values
   */
  async writeAll(changes: [string, unknown][]): Promise<void> {
    const response = await this.client.request<{ results?: { outcome: string; message?: string }[] }>("device.write", {
      device: this.deviceId,
      changes,
    });
    const refused = response.results?.find((entry) => entry.outcome === "rejected");
    if (refused !== undefined) {
      throw new Error(refused.message ?? "rejected");
    }
  }

  /** Runs the `single_sweep` action when the schema has one (the Single button); a continuous sweep stops first, so one sweep stays. */
  async runSingle(): Promise<void> {
    if (this.singleAction !== null) {
      if (this.continuous === true) {
        await this.setContinuous(false);
      }
      await this.runAction(actionModel(this.singleAction));
    }
  }

  /** Reads every value from the device. */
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

/**
 * The sessions of one page, one per device. A session stays when its last panel goes: unwatching would make the server
 * drop this client's traces, markers, limits and memories.
 */
export class SessionPool {
  private readonly entries = new Map<string, DeviceSession>();
  private readonly client: ProtocolClient;

  /**
   * @param client the protocol client
   */
  constructor(client: ProtocolClient) {
    this.client = client;
  }

  /**
   * The session of a device, started when it is the first panel to ask for it.
   *
   * @param deviceId the device id
   *
   * @return the shared session
   */
  acquire(deviceId: string): DeviceSession {
    let session = this.entries.get(deviceId);
    if (session === undefined) {
      // The session's deriveds must not belong to whichever effect or component asks first: that owner's teardown would
      // freeze them, so they get a root of their own.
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

  /**
   * The session of a device when one was made.
   *
   * @param deviceId the device id
   *
   * @return the session, or undefined
   */
  peek(deviceId: string): DeviceSession | undefined {
    return this.entries.get(deviceId);
  }

  /**
   * The number of sessions that run, for the tests.
   *
   * @return the count
   */
  get size(): number {
    return this.entries.size;
  }
}
