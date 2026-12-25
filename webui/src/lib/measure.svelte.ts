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
  adoptMarkers,
  decodeBytes,
  decodeFile,
  encodeFile,
  newLimit,
  type AnswerMarker,
  type LimitSetting,
  type RippleTableSetting,
  type StreamSettings,
  type TraceSetting,
  type TransducerSetting,
} from "./measure";
import type { DecodedFrame, Method } from "./protocol";
import type { DeviceSession } from "./session.svelte";
import { baseNumber, effectiveTraces, freeNumber, isBase, offTraceSwitches } from "./traces";
import { measure_prefix } from "./workspace_store";

/** The memories of one stream, by trace. */
type MemoryFiles = Record<number, DecodedFrame | undefined>;

// The base64 becomes a Blob; the click and the deferred revoke live in lib/download.
function download(base64: string, name: string): void {
  downloadBlob(new Blob([decodeBytes(base64).buffer as ArrayBuffer]), name);
}

const settings_key = (address: string): string => `${measure_prefix}${address}`;

/** The settings kept for a device, per stream; a missing or broken entry gives none. */
function keptSettings(address: string): Record<string, StreamSettings> {
  try {
    const kept: unknown = JSON.parse(sessionStorage.getItem(settings_key(address)) ?? "{}");
    return typeof kept === "object" && kept !== null ? (kept as Record<string, StreamSettings>) : {};
  } catch {
    return {};
  }
}

/** The settings without the maths that need a memory: the memories go with the page. */
function withoutMemories(settings: StreamSettings): StreamSettings {
  return { ...settings, traces: settings.traces.map((trace) => (trace.math === "MEM" ? { ...trace, math: "" } : trace)) };
}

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
  private readonly sentFor: Record<string, string> = {}; // the channels the settings were last sent for
  private readonly restored = new Set<string>(); // the streams whose kept settings were sent
  error = $state<string | null>(null);
  files = $state<Record<string, MemoryFiles>>({}); // per stream
  shown = $state<Record<string, number[]>>({}); // the traces whose memory is drawn, per stream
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
      sessionStorage.setItem(settings_key(address), JSON.stringify({ ...keptSettings(address), [stream]: withoutMemories(this.accepted[stream]) }));
    } catch {
      // quota or privacy mode: the settings last as long as the page
    }
  }

  /**
   * Sends the settings an earlier page left for the streams the device has now, each once; one the user has already
   * changed keeps the change. Settings in force are sent again when the stream's channels changed: the traces follow them. What the server refuses is dropped in silence: nobody asked for it on this page.
   */
  async restore(): Promise<void> {
    const address = this.session.listed?.address;
    if (address === undefined || this.session.schema === null) {
      return;
    }
    for (const stream of Object.keys(this.accepted)) {
      if (this.channels(stream).length > 0 && this.sentFor[stream] !== this.channels(stream).join()) {
        await this.update(stream, {});
      }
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

  /** Forgets everything the server dropped when the device closed. */
  private forget(): void {
    for (const held of [this.accepted, this.streams, this.files, this.shown, this.hidden, this.hiddenLines, this.picked]) {
      for (const stream of Object.keys(held)) {
        delete held[stream];
      }
    }
    this.restored.clear();
    this.error = null;
  }

  /** The channels a stream delivers now. */
  channels(stream: string): string[] {
    return (this.session.schema?.streams ?? []).find((candidate) => candidate.id === stream)?.channels ?? [];
  }

  /** The settings in force: the kept ones with the traces the stream's channels have now. */
  of(stream: string): StreamSettings {
    const kept = this.streams[stream] ?? emptySettings();
    return { ...kept, traces: effectiveTraces(kept.traces, this.channels(stream)) };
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
   * Adds a trace derived from the first channel on the plots, an average of it.
   *
   * @return its number, 0 when all are taken
   */
  addTrace(stream: string): number {
    const channels = this.channels(stream);
    const off = offTraceSwitches(this.session.schema, channels).map((parameter) => Number(/\d+/.exec(parameter.id)));
    const traces = this.of(stream).traces;
    const id = freeNumber(traces, channels, off);
    const hidden = this.hidden[stream] ?? [];
    const source = (traces.find((trace) => !hidden.includes(trace.id)) ?? traces[0])?.source;
    if (id === null || source === undefined) {
      return 0;
    }
    void this.update(stream, { traces: [...traces, { id, source, mode: "average", count: 10 }] });
    return id;
  }

  /** Removes a derived trace with its memory; the maths and markers on it go to the plain trace. */
  async removeTrace(stream: string, id: number): Promise<void> {
    const { traces, markers } = this.of(stream);
    if (this.fileOf(stream, id) !== undefined) {
      await this.clear(stream, id);
    }
    const source = traces.find((trace) => trace.id === id)?.source ?? "";
    this.hidden[stream] = (this.hidden[stream] ?? []).filter((other) => other !== id);
    await this.update(stream, {
      traces: traces.filter((trace) => trace.id !== id).map((trace) => (trace.math === `T${id}` || trace.math === `+T${id}` ? { ...trace, math: "" } : trace)),
      markers: markers.map((marker) => (marker.trace_no === id ? { ...marker, trace_no: baseNumber(source, this.channels(stream)), memory: undefined } : marker)),
    });
  }

  /** Changes one trace; one that reads another channel loses its memory. */
  async updateTrace(stream: string, id: number, patch: Partial<TraceSetting>): Promise<void> {
    if (patch.source !== undefined && this.fileOf(stream, id) !== undefined) {
      await this.clear(stream, id);
    }
    await this.update(stream, { traces: this.of(stream).traces.map((trace) => (trace.id === id ? { ...trace, ...patch } : trace)) });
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
    const sent = this.storedOf(stream, next);
    this.streams[stream] = sent;
    const mine = (this.updates[stream] ?? 0) + 1;
    this.updates[stream] = mine;
    this.sentFor[stream] = this.channels(stream).join();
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

  /** What is kept of the settings: the traces the user changed or added, also those whose channel is not there now. */
  private storedOf(stream: string, settings: StreamSettings): StreamSettings {
    const channels = this.channels(stream);
    const changed = settings.traces.filter((trace) => !isBase(trace, channels) || trace.mode !== "clear_write" || (trace.math ?? "") !== "" || (trace.smoothing ?? 0) > 0);
    const away = (this.streams[stream]?.traces ?? []).filter((trace) => !channels.includes(trace.source) && !settings.traces.some((other) => other.id === trace.id));
    return { ...settings, traces: [...changed, ...away] };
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

  /** The memory of a trace, undefined when it has none. */
  fileOf(stream: string, id: number): DecodedFrame | undefined {
    return this.files[stream]?.[id];
  }

  /** The traces whose memory the plots draw. */
  shownMemories(stream: string): number[] {
    return this.shown[stream] ?? [];
  }

  /** Switches the drawing of a trace's memory. */
  toggleShow(stream: string, id: number): void {
    const shown = this.shown[stream] ?? [];
    this.shown[stream] = shown.includes(id) ? shown.filter((other) => other !== id) : [...shown, id];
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

  /** Shows trace 1 as the difference to itself as it is now, or ends that. */
  async normalise(stream: string): Promise<void> {
    if (this.of(stream).traces.find((trace) => trace.id === 1)?.math === "MEM") {
      await this.updateTrace(stream, 1, { math: "" });
      return;
    }
    await this.store(stream, 1);
    if (this.error === null) {
      await this.updateTrace(stream, 1, { math: "MEM" });
    }
  }

  /** Stores a trace as it is now in its memory and shows it. */
  async store(stream: string, id: number): Promise<void> {
    if (this.accepted[stream] === undefined) {
      await this.update(stream, {}); // the server has no traces before the first settings
    }
    await this.fetchMemory(stream, id, "measure.store");
  }

  /** Clears a trace's memory and the math that needs it. */
  async clear(stream: string, id: number): Promise<void> {
    if ((await this.ask("measure.clear", { stream, trace: id })) === null) {
      return;
    }
    this.keep(stream, id, undefined);
    if (this.of(stream).traces.some((trace) => trace.id === id && trace.math === "MEM")) {
      await this.updateTrace(stream, id, { math: "" });
    }
  }

  /** Downloads a trace's memory as a file. */
  async save(stream: string, id: number, name: string): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.save", { stream, trace: id });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${name}.rfb`);
    }
  }

  /** Loads a file into a trace's memory and shows it. */
  async load(stream: string, id: number, file: File): Promise<void> {
    await this.fetchMemory(stream, id, "measure.load", { file: { base64: await encodeFile(file) } });
  }

  /** Runs a request that fills a memory and keeps what the server answers with. */
  private async fetchMemory(stream: string, id: number, method: Method, params: Record<string, unknown> = {}): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>(method, { stream, trace: id, ...params });
    if (answer?.file !== undefined) {
      this.keep(stream, id, decodeFile(answer.file.base64));
      if (!this.shownMemories(stream).includes(id)) {
        this.toggleShow(stream, id);
      }
    }
  }

  private keep(stream: string, id: number, frame: DecodedFrame | undefined): void {
    this.files[stream] = { ...this.files[stream], [id]: frame };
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
