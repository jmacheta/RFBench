/**
 * The layer-2 settings of one device session: per trace stream, held in the browser and sent whole with `measure.set`
 * on every change, and the marker the user picked. One state per session, so a session the pool starts again starts
 * with none. The stored settings hold the server's traces; the device's own traces are derived from the schema and
 * merged into every send.
 */

import { downloadBlob } from "./download";
import { errorMessage } from "./format";
import {
  activeMarker,
  addServerTraceAt,
  adoptMarkers,
  decodeBytes,
  decodeFile,
  devTraces,
  encodeFile,
  memory_slots,
  newLimit,
  offTraceSwitches,
  shownTraces,
  type AnswerMarker,
  type DevTrace,
  type LimitSetting,
  type RippleTableSetting,
  type StreamSettings,
  type TraceSetting,
  type TransducerSetting,
} from "./measure";
import type { DecodedFrame, Method } from "./protocol";
import type { DeviceSession } from "./session.svelte";

/** The memory files of one stream, per slot; a slot without a file holds none. */
type SlotFiles = Record<string, DecodedFrame | undefined>;

// The base64 becomes a Blob; the click and the deferred revoke live in lib/download.
function download(base64: string, name: string): void {
  downloadBlob(new Blob([decodeBytes(base64).buffer as ArrayBuffer]), name);
}

/** The localStorage key of the settings of one device, by its address: the server forgets them with the page. */
const settings_key = (address: string): string => `rfb:measure:${address}`;

/** The settings kept for a device, per stream; a missing or broken entry gives none. */
function keptSettings(address: string): Record<string, StreamSettings> {
  try {
    const kept: unknown = JSON.parse(localStorage.getItem(settings_key(address)) ?? "{}");
    return typeof kept === "object" && kept !== null ? (kept as Record<string, StreamSettings>) : {};
  } catch {
    return {};
  }
}

/** The settings without the maths that need a memory slot: the slots go with the page. */
function withoutMemories({ memory_math: _, ...settings }: StreamSettings): StreamSettings {
  return { ...settings, traces: settings.traces.map((trace) => ((trace.math ?? "").includes("MEM") ? { ...trace, math: "" } : trace)) };
}

/** The settings of a stream nobody changed yet: no server trace, the device's traces derived from the schema. */
function emptySettings(): StreamSettings {
  return { traces: [], excursion: 6, markers: [] };
}

/** The layer-2 settings of one device session. */
export class MeasureState {
  readonly session: DeviceSession;
  streams = $state<Record<string, StreamSettings>>({});
  picked = $state<Record<string, string>>({});
  private readonly updates: Record<string, number> = {}; // the changes sent per stream
  private readonly accepted: Record<string, StreamSettings> = {}; // the settings the server last took, per stream
  private readonly restored = new Set<string>(); // the streams whose kept settings were sent
  error = $state<string | null>(null);
  files = $state<Record<string, SlotFiles>>({}); // the slots' files, kept per session and stream
  shown = $state<Record<string, string[]>>({}); // the slots drawn beside the live trace, per stream
  chosen = $state(""); // the stream the keys work on, shared per session
  hidden = $state<Record<string, number[]>>({}); // the traces the tiles do not draw, per stream
  hiddenLines = $state<Record<string, string[]>>({}); // the limit lines the plots do not draw, per stream

  /**
   * @param session the device session
   */
  constructor(session: DeviceSession) {
    this.session = session;
    session.onRevive(() => this.forget());
  }

  /** Keeps a stream's settings for the next page that opens the device. */
  private remember(stream: string): void {
    const address = this.session.listed?.address;
    if (address === undefined) {
      return;
    }
    try {
      localStorage.setItem(settings_key(address), JSON.stringify({ ...keptSettings(address), [stream]: withoutMemories(this.accepted[stream]) }));
    } catch {
      // quota or privacy mode: the settings last as long as the page
    }
  }

  /**
   * Sends the settings an earlier page left for the streams the device has now, each once; one the user has already
   * changed keeps the change. What the server refuses is dropped in silence: nobody asked for it on this page.
   */
  async restore(): Promise<void> {
    const address = this.session.listed?.address;
    if (address === undefined || this.session.schema === null) {
      return;
    }
    for (const [stream, settings] of Object.entries(keptSettings(address))) {
      if (this.restored.has(stream) || !(this.session.schema.streams ?? []).some((entry) => entry.id === stream)) {
        continue;
      }
      this.restored.add(stream);
      if (this.streams[stream] === undefined) {
        this.streams[stream] = { ...emptySettings(), ...settings };
        await this.update(stream, {}); // with the device's own traces
        this.error = null;
      }
    }
  }

  /** Forgets everything the server dropped when the device closed: the settings and the memory slots. */
  private forget(): void {
    for (const held of [this.accepted, this.streams, this.files, this.shown, this.hidden, this.hiddenLines, this.picked]) {
      for (const stream of Object.keys(held)) {
        delete held[stream];
      }
    }
    this.restored.clear();
    this.error = null;
  }

  /**
   * The device's own traces of a stream, from the schema's channels.
   *
   * @param stream the stream id
   *
   * @return the device traces, in channel order
   */
  devTraces(stream: string): DevTrace[] {
    const channels = (this.session.schema?.streams ?? []).find((candidate) => candidate.id === stream)?.channels ?? [];
    return devTraces(channels);
  }

  /**
   * The settings of a stream: the stored server traces with the device's traces merged in at their channel numbers.
   *
   * @param stream the stream id
   *
   * @return the effective settings
   */
  of(stream: string): StreamSettings {
    const stored = this.streams[stream] ?? emptySettings();
    const traces: TraceSetting[] = [];
    for (let id = 1; id <= 6; id++) {
      traces.push(stored.traces.find((trace) => trace.id === id) ?? { id, mode: "blank", count: 10 });
    }
    for (const dev of this.devTraces(stream)) {
      traces[dev.number - 1] = { id: dev.number, source: dev.channel, mode: "clear_write", count: 10, math: "" };
    }
    return { ...stored, traces };
  }

  /**
   * Picks the stream the keys work on.
   *
   * @param stream the stream id
   */
  pickStream(stream: string): void {
    this.chosen = stream;
  }

  /**
   * The trace numbers the tile draws of a stream: the non-blank ones minus the hidden.
   *
   * @param stream the stream id
   *
   * @return the shown trace numbers
   */
  shownTraces(stream: string): number[] {
    return shownTraces(this.of(stream).traces, this.hidden[stream] ?? []);
  }

  /**
   * Switches a trace's master switch: shown traces are hidden, hidden ones shown again.
   *
   * @param stream the stream id
   * @param id the trace number
   */
  toggleTrace(stream: string, id: number): void {
    const hidden = this.hidden[stream] ?? [];
    this.hidden[stream] = hidden.includes(id) ? hidden.filter((other) => other !== id) : [...hidden, id];
  }

  /**
   * Adds a server trace at the lowest free number the device has no switched-off trace at.
   *
   * @param stream the stream id
   *
   * @return the new trace's number, or 0 when the stream holds all six
   */
  addServerTrace(stream: string): number {
    const schema = this.session.schema;
    const channels = (schema?.streams ?? []).find((candidate) => candidate.id === stream)?.channels ?? [];
    const off = offTraceSwitches(schema, channels).map((parameter) => Number(/\d+/.exec(parameter.id)));
    const added = addServerTraceAt(this.of(stream).traces, off);
    if (added === null) {
      return 0;
    }
    void this.update(stream, { traces: added.traces });
    return added.id;
  }

  /**
   * Removes a server trace: its number goes back to the pool.
   *
   * @param stream the stream id
   * @param id the trace number
   */
  removeServerTrace(stream: string, id: number): void {
    const traces = this.of(stream).traces.filter((trace) => trace.id !== id);
    void this.update(stream, { traces });
  }

  /**
   * Changes one trace of a stream and sends the settings.
   *
   * @param stream the stream id
   * @param id the trace number
   * @param patch the trace's fields that change
   *
   * @return the request's promise
   */
  updateTrace(stream: string, id: number, patch: Partial<TraceSetting>): Promise<void> {
    const traces = this.of(stream).traces.map((trace) => (trace.id === id ? { ...trace, ...patch } : trace));
    return this.update(stream, { traces });
  }

  /**
   * The active marker of a stream: the one picked while it exists, otherwise the newest.
   *
   * @param stream the stream id
   *
   * @return its id, or "" when the stream has no marker
   */
  active(stream: string): string {
    return activeMarker(this.of(stream).markers, this.picked[stream] ?? "");
  }

  /**
   * Picks the active marker of a stream.
   *
   * @param stream the stream id
   * @param id the marker, or "" for the newest
   */
  pick(stream: string, id: string): void {
    this.picked[stream] = id;
  }

  /**
   * Changes the settings of a stream and sends them; the answer's marker list — the server's effective list after the
   * chain rule — replaces the stored markers.
   *
   * @param stream the stream id
   * @param patch the fields that change
   *
   * @return the request's promise
   */
  async update(stream: string, patch: Partial<StreamSettings>): Promise<void> {
    const next = { ...this.of(stream), ...patch };
    this.streams[stream] = this.storedOf(stream, next);
    const mine = (this.updates[stream] ?? 0) + 1;
    this.updates[stream] = mine;
    const sent = this.storedOf(stream, next);
    const answer = await this.ask<{ markers?: AnswerMarker[] }>("measure.set", { stream, ...next });
    if (answer !== null) {
      this.accepted[stream] = sent;
    } else if (this.updates[stream] === mine) {
      // A refused value goes back, else every later change sends it again and is refused too.
      this.streams[stream] = this.accepted[stream] ?? emptySettings();
    }
    // The answer to an earlier change does not know the later ones: it would take back a marker set meanwhile.
    if (answer !== null && answer.markers !== undefined && this.updates[stream] === mine) {
      const held = this.streams[stream] ?? emptySettings();
      this.streams[stream] = { ...held, markers: adoptMarkers(answer.markers) };
      this.accepted[stream] = $state.snapshot(this.streams[stream]) as StreamSettings;
    }
    if (answer !== null) {
      this.remember(stream);
    }
  }

  /** Imports a file of limit lines, ripple tables or transducer factors; the answer's list replaces the stored one. */
  private async importList(method: Method, stream: string, key: "limits" | "ripple" | "transducers" | "fixtures", file: File, params: Record<string, unknown> = {}): Promise<void> {
    const base64 = await encodeFile(file);
    let sent: number;
    let answer: Partial<StreamSettings> | null;
    // A change sent while the import was under way replaced the server's list without the file's entries: import again.
    do {
      sent = this.updates[stream] ?? 0;
      answer = await this.ask<Partial<StreamSettings>>(method, { stream, ...params, file: { base64 } });
    } while (answer !== null && (this.updates[stream] ?? 0) !== sent);
    if (answer?.[key] !== undefined) {
      this.streams[stream] = { ...(this.streams[stream] ?? emptySettings()), [key]: answer[key] };
      this.accepted[stream] = this.streams[stream];
      this.remember(stream);
    }
  }

  /**
   * The stored settings of a stream: the server's traces only — the device's traces are derived from the schema and
   * merged into every send.
   *
   * @param stream the stream id
   * @param settings the effective settings
   *
   * @return the settings to keep
   */
  private storedOf(stream: string, settings: StreamSettings): StreamSettings {
    const devNumbers = new Set(this.devTraces(stream).map((dev) => dev.number));
    const traces = settings.traces.filter((trace) => trace.mode !== "blank" && !devNumbers.has(trace.id));
    return { ...settings, traces };
  }

  /**
   * Restarts the average or hold of a stream.
   *
   * @param stream the stream id
   *
   * @return the request's promise
   */
  reset(stream: string): Promise<void> {
    return this.send("measure.reset", { stream });
  }

  /**
   * The file of a memory slot, or undefined when it holds none.
   *
   * @param stream the stream id
   * @param slot the slot, MEM1–MEM4
   *
   * @return its file
   */
  fileOf(stream: string, slot: string): DecodedFrame | undefined {
    return this.files[stream]?.[slot];
  }

  /**
   * The slots a stream draws beside its live trace.
   *
   * @param stream the stream id
   *
   * @return the shown slots, in slot order
   */
  shownSlots(stream: string): string[] {
    return this.shown[stream] ?? [];
  }

  /**
   * Toggles a slot's show switch: drawn beside the live trace while on.
   *
   * @param stream the stream id
   * @param slot the slot
   */
  toggleShow(stream: string, slot: string): void {
    const shown = this.shown[stream] ?? [];
    this.shown[stream] = shown.includes(slot) ? shown.filter((other) => other !== slot) : [...shown, slot];
  }

  /**
   * Whether a limit line is drawn on the stream's plots; the hidden ones are not.
   *
   * @param stream the stream id
   * @param id the line's id
   *
   * @return true while the line is shown
   */
  lineShown(stream: string, id: string): boolean {
    return !(this.hiddenLines[stream] ?? []).includes(id);
  }

  /**
   * Switches a limit line's draw switch.
   *
   * @param stream the stream id
   * @param id the line's id
   */
  toggleLimitShown(stream: string, id: string): void {
    const hidden = this.hiddenLines[stream] ?? [];
    this.hiddenLines[stream] = hidden.includes(id) ? hidden.filter((other) => other !== id) : [...hidden, id];
  }

  /**
   * Adds an upper limit line across `from`…`to` (the window's ends, in the frame's x unit) in `unit`; the server
   * refuses more than eight lines and the refusal shows on the card.
   *
   * @param stream the stream id
   * @param from the window's first x
   * @param to the window's last x
   * @param unit the line's unit, the channel's unit
   * @param level the level it starts at
   */
  addLimitLine(stream: string, from: number, to: number, unit: string, level: number): void {
    const lines = this.of(stream).limits ?? [];
    void this.update(stream, { limits: [...lines, newLimit(lines, from, to, unit, level)] });
  }

  /**
   * Removes a limit line and sends the settings.
   *
   * @param stream the stream id
   * @param id the line's id
   */
  removeLimitLine(stream: string, id: string): void {
    void this.update(stream, { limits: (this.of(stream).limits ?? []).filter((line) => line.id !== id) });
  }

  /**
   * Changes one limit line's fields and sends the settings.
   *
   * @param stream the stream id
   * @param id the line's id
   * @param patch the line's fields that change
   */
  patchLimitLine(stream: string, id: string, patch: Partial<LimitSetting>): void {
    void this.update(stream, { limits: (this.of(stream).limits ?? []).map((line) => (line.id === id ? { ...line, ...patch } : line)) });
  }

  /**
   * Imports a limit line file; the answer's effective line list replaces the stored ones.
   *
   * @param stream the stream id
   * @param file the file the Import input gave
   *
   * @return the request's promise
   */
  importLimits(stream: string, file: File): Promise<void> {
    return this.importList("measure.limit.import", stream, "limits", file);
  }

  /**
   * Exports one limit line: the answer's bytes download under the line's name and the format's extension.
   *
   * @param stream the stream id
   * @param id the line's id
   * @param format the file format, `json` or `csv`
   *
   * @return the request's promise
   */
  async exportLimit(stream: string, id: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.limit.export", { stream, id, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${id}.${format}`);
    }
  }

  /**
   * Imports a transducer file; the answer's effective factor list replaces the stored ones.
   *
   * @param stream the stream id
   * @param file the file the Import input gave
   *
   * @return the request's promise
   */
  importTransducers(stream: string, file: File): Promise<void> {
    return this.importList("measure.transducer.import", stream, "transducers", file);
  }

  /**
   * Exports one transducer factor under its name and the format's extension.
   *
   * @param stream the stream id
   * @param name the factor's name
   * @param format the file format, `json` or `csv`
   *
   * @return the request's promise
   */
  async exportTransducer(stream: string, name: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.transducer.export", { stream, name, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${name}.${format}`);
    }
  }

  /**
   * Imports a two-port Touchstone file as a fixture of a port; the answer's effective fixture list replaces the stored
   * one. A file under a name the port holds replaces that fixture's data.
   *
   * @param stream the stream id
   * @param port the VNA port, 1 or 2
   * @param file the file the Import input gave
   *
   * @return the request's promise
   */
  importFixture(stream: string, port: 1 | 2, file: File): Promise<void> {
    return this.importList("measure.fixture.import", stream, "fixtures", file, { port, name: file.name.replace(/\.s2p$/i, "") });
  }

  /**
   * Fits a port's extension to the open or short connected there and switches the extension on with it.
   *
   * @param stream the stream id
   * @param port the VNA port, 1 or 2
   *
   * @return the alias-free delay limit of the sweep in s, or null when the fit was refused
   */
  async autoExtension(stream: string, port: 1 | 2): Promise<number | null> {
    const answer = await this.ask<{ delay: number; loss: number; loss_hz: number; dc_loss: number; max_delay: number }>("measure.extension.auto", { stream, port });
    if (answer === null) {
      return null;
    }
    const { max_delay, ...fit } = answer;
    const ports = [...(this.of(stream).port_extension?.ports ?? [{}, {}])] as [object, object];
    ports[port - 1] = { ...ports[port - 1], ...fit };
    await this.update(stream, { port_extension: { on: true, ports } });
    return max_delay;
  }

  /**
   * Imports ripple tables; the answer's effective table list replaces the stored ones.
   *
   * @param stream the stream id
   * @param file the file the Import input gave
   *
   * @return the request's promise
   */
  importRipple(stream: string, file: File): Promise<void> {
    return this.importList("measure.ripple.import", stream, "ripple", file);
  }

  /**
   * Exports one ripple table: the answer's bytes download under the table's id and the format's extension.
   *
   * @param stream the stream id
   * @param id the table's id
   * @param format the file format, `json` or `csv`
   *
   * @return the request's promise
   */
  async exportRipple(stream: string, id: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.ripple.export", { stream, id, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${id}.${format}`);
    }
  }

  /**
   * Stores a trace's last processed frame into the first slot that holds none, and shows it.
   *
   * @param stream the stream id
   * @param trace the layer-2 trace the store is from, 1–6
   *
   * @return the request's promise
   */
  async storeFrom(stream: string, trace: number): Promise<void> {
    const slot = memory_slots.find((candidate) => this.fileOf(stream, candidate) === undefined);
    if (slot === undefined) {
      this.error = "all memory slots hold a trace";
      return;
    }
    await this.store(stream, slot, trace);
    if (this.fileOf(stream, slot) !== undefined && !this.shownSlots(stream).includes(slot)) {
      this.toggleShow(stream, slot);
    }
  }

  /**
   * Normalises a tracking generator's response, or ends that: trace 1 as it is now goes into MEM1 and the stream shows
   * the difference to it, in dB; called while a memory math is set, it takes the math away.
   *
   * @param stream the stream id
   *
   * @return the requests' promise
   */
  async normalise(stream: string): Promise<void> {
    if (this.of(stream).memory_math !== undefined) {
      await this.update(stream, { memory_math: undefined });
      return;
    }
    await this.store(stream, "MEM1", 1);
    if (this.error === null) {
      await this.update(stream, { memory_math: "MEM1" });
    }
  }

  /**
   * Stores the last processed frame of a stream into a slot, from the trace it names; the answer's file is kept per
   * session and stream.
   *
   * @param stream the stream id
   * @param slot the slot
   * @param trace the layer-2 trace the store is from, 1–6
   *
   * @return the request's promise
   */
  async store(stream: string, slot: string, trace: number): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.store", { stream, slot, trace });
    if (answer?.file !== undefined) {
      this.keep(stream, slot, decodeFile(answer.file.base64));
    }
  }

  /**
   * Clears a slot: the server drops it, and so does this state.
   *
   * @param stream the stream id
   * @param slot the slot
   *
   * @return the request's promise
   */
  async clear(stream: string, slot: string): Promise<void> {
    if ((await this.ask("measure.clear", { stream, slot })) !== null) {
      this.keep(stream, slot, undefined);
    }
  }

  /**
   * Saves a slot's file: the answer's bytes download as the slot's name.
   *
   * @param stream the stream id
   * @param slot the slot
   *
   * @return the request's promise
   */
  async save(stream: string, slot: string): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.save", { stream, slot });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${slot}.rfb`);
    }
  }

  /**
   * Loads a file into a slot; a file that does not fit the stream is refused on the card.
   *
   * @param stream the stream id
   * @param slot the slot
   * @param file the file the Load input gave
   *
   * @return the request's promise
   */
  async load(stream: string, slot: string, file: File): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.load", { stream, slot, file: { base64: await encodeFile(file) } });
    if (answer?.file !== undefined) {
      this.keep(stream, slot, decodeFile(answer.file.base64));
    }
  }

  /** Keeps a slot's file in this state. */
  private keep(stream: string, slot: string, frame: DecodedFrame | undefined): void {
    this.files[stream] = { ...this.files[stream], [slot]: frame };
  }

  /** Sends one layer-2 request and answers with its result; a refusal is shown on the card and answers null. */
  private async ask<T>(method: Method, params: Record<string, unknown>): Promise<T | null> {
    this.error = null;
    try {
      return (await this.session.client.request<T>(method, { device: this.session.deviceId, ...params })) ?? null;
    } catch (reason) {
      this.error = errorMessage(reason);
      return null;
    }
  }

  /** Sends one layer-2 request; a refusal is shown on the card. */
  private async send(method: Method, params: Record<string, unknown>): Promise<void> {
    await this.ask(method, params);
  }
}

const states = new WeakMap<DeviceSession, MeasureState>();

/**
 * The layer-2 state of a session, made on first use.
 *
 * @param session the device session
 *
 * @return its state
 */
export function measureOf(session: DeviceSession): MeasureState {
  let state = states.get(session);
  if (state === undefined) {
    state = new MeasureState(session);
    states.set(session, state);
  }
  return state;
}
