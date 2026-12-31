/** Held in the browser and sent whole with `measure.set` on every change. */

import { encodeFile } from "./download";
import { errorMessage } from "./format";
import { activeMarker, addMarker } from "./markers";
import { without, type HeldSettings, type MarkerSetting, type LimitSetting, type StreamSettings, type TraceSetting } from "./measure";
import { newLimit } from "./limits";
import { averagedTrace, type MeasurementMethod } from "./measurement";
import type { Method, ProtocolClient } from "./protocol";
import type { DeviceSession, FoundSignal } from "./session.svelte";
import { findsSignal, trackSignal } from "./track";
import { download, Memories } from "./memories.svelte";
import { baseNumber, effectiveTraces, freeNumber, isBase, offTraceSwitches, parseMath } from "./traces";
import { measure_prefix } from "./workspace_store";

const settings_key = (address: string): string => `${measure_prefix}${address}`;

/** `measure.methods` is static, so asked once a connection; a failure asks again at the next session. */
class MethodList {
  list = $state.raw<MeasurementMethod[]>([]);
}
const method_lists = new WeakMap<ProtocolClient, MethodList>();

function methodList(client: ProtocolClient): MethodList {
  let held = method_lists.get(client);
  if (held === undefined) {
    const made = new MethodList();
    method_lists.set(client, made);
    client
      .request<{ methods?: MeasurementMethod[] }>("measure.methods")
      .then((answer) => (made.list = answer.methods ?? []))
      .catch(() => method_lists.delete(client));
    held = made;
  }
  return held;
}

/** A missing or broken entry gives none. */
function keptSettings(address: string): Record<string, HeldSettings> {
  try {
    const kept: unknown = JSON.parse(sessionStorage.getItem(settings_key(address)) ?? "{}");
    if (typeof kept !== "object" || kept === null) {
      return {};
    }
    return kept as Record<string, HeldSettings>;
  } catch {
    return {};
  }
}

/** The memories go with the page. */
function withoutMemories(settings: StreamSettings): StreamSettings {
  return { ...settings, ...without(settings, (math) => math.slot > 0) };
}

const through = "Through"; // the memory a trace is normalised to

function emptySettings(): StreamSettings {
  return { traces: [], excursion: 6, markers: [] };
}

export class MeasureState {
  readonly session: DeviceSession;
  streams = $state<Record<string, HeldSettings>>({});
  picked = $state<Record<string, string>>({});
  private readonly updates: Record<string, number> = {}; // the changes sent per stream
  private readonly accepted: Record<string, HeldSettings> = {}; // the settings the server last took, per stream
  private readonly sentFor: Record<string, string> = {}; // the channels the settings were last sent for
  private readonly restored = new Set<string>(); // the streams whose kept settings were sent
  error = $state<string | null>(null);
  errorAt = $state("measure"); // the card section the refusal belongs to
  readonly memory = new Memories(this);
  chosen = $state(""); // the stream the keys work on, shared per session
  hidden = $state<Record<string, number[]>>({}); // the traces the tiles do not draw, per stream
  hiddenLines = $state<Record<string, string[]>>({}); // the limit lines the plots do not draw, per stream
  displayLines = $state<Record<string, { level: number; unit: string }>>({});
  tracked = $state(""); // the stream whose active marker the centre follows
  private stopTracking: () => void = () => undefined;

  private readonly methodList: MethodList;

  constructor(session: DeviceSession) {
    this.session = session;
    this.methodList = methodList(session.client);
    session.onRevive(() => this.forget());
    session.onPreset(() => void this.preset());
    session.onAutoset((found) => void this.autoset(found));
  }

  get methods(): MeasurementMethod[] {
    return this.methodList.list;
  }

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

  /** Each stream once; sent again when its channels changed, as the traces follow them. A refusal is silent. */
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

  /** The server dropped it when the device closed. */
  private forget(): void {
    this.track("");
    for (const held of [this.accepted, this.streams, this.hidden, this.hiddenLines, this.displayLines, this.picked]) {
      for (const stream of Object.keys(held)) {
        delete held[stream];
      }
    }
    this.memory.all = {};
    this.restored.clear();
    this.error = null;
  }

  /** Corrections of the setup (transducers, port extension, fixtures, reference impedance) stay. */
  private async preset(): Promise<void> {
    this.track("");
    this.displayLines = {};
    for (const stream of new Set([...Object.keys(this.streams), ...Object.keys(this.memory.all)])) {
      await this.memory.clear(stream, this.memory.of(stream));
      const { transducers, port_extension, fixtures, reference_ohm } = this.of(stream);
      for (const held of [this.hidden, this.hiddenLines, this.picked]) {
        delete held[stream];
      }
      this.streams[stream] = { ...emptySettings(), transducers, port_extension, fixtures, reference_ohm };
      await this.update(stream, {});
    }
  }

  /** The traces and memories stay; the one marker sits on the signal that was found. */
  private async autoset(found: FoundSignal | null): Promise<void> {
    for (const stream of Object.keys(this.streams)) {
      if (this.of(stream).markers.length > 0) {
        await this.update(stream, { markers: [] });
      }
    }
    if (found !== null) {
      const trace_no = this.of(found.stream).traces.find((trace) => trace.source === found.channel)?.id;
      await this.update(found.stream, { markers: addMarker([], "peak").map((marker) => ({ ...marker, trace_no })) });
    }
  }

  channels(stream: string): string[] {
    return (this.session.schema?.streams ?? []).find((candidate) => candidate.id === stream)?.channels ?? [];
  }

  of(stream: string): HeldSettings {
    const kept = this.streams[stream] ?? emptySettings();
    return { ...kept, traces: effectiveTraces(kept.traces, this.channels(stream)) };
  }

  pickStream(stream: string): void {
    this.chosen = stream;
  }

  toggleTrace(stream: string, id: number): void {
    const hidden = this.hidden[stream] ?? [];
    this.hidden[stream] = hidden.includes(id) ? hidden.filter((other) => other !== id) : [...hidden, id];
  }

  /** Returns its number, 0 when all are taken. */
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

  /** Its markers, limit lines and ripple tables go to the plain trace of its channel; the maths on it goes. */
  async removeTrace(stream: string, id: number): Promise<void> {
    await this.memory.clear(stream, this.memory.of(stream, id));
    const settings = this.of(stream);
    const { traces, markers } = without(settings, (math) => math.trace === id);
    const source = traces.find((trace) => trace.id === id)?.source ?? "";
    this.hidden[stream] = (this.hidden[stream] ?? []).filter((other) => other !== id);
    const moved = <T extends { trace_no?: number }>(items: T[]): T[] =>
      items.map((item) => (item.trace_no === id ? { ...item, trace_no: baseNumber(source, this.channels(stream)) } : item));
    await this.update(stream, {
      traces: traces.filter((trace) => trace.id !== id),
      markers: moved(markers),
      limits: settings.limits && moved(settings.limits),
      ripple: settings.ripple && moved(settings.ripple),
    });
  }

  /** A trace that reads another channel loses its memories. */
  async updateTrace(stream: string, id: number, patch: Partial<TraceSetting>): Promise<void> {
    if (patch.source !== undefined) {
      await this.memory.clear(stream, this.memory.of(stream, id));
    }
    const settings = this.of(stream);
    // A mode the user picks stays when the measurement is left.
    const raised = patch.mode !== undefined && settings.raised === id ? undefined : settings.raised;
    await this.update(stream, { raised, traces: settings.traces.map((trace) => (trace.id === id ? { ...trace, ...patch } : trace)) });
  }

  /** The one picked while it exists, otherwise the newest; "" without markers. */
  active(stream: string): string {
    return activeMarker(this.of(stream).markers, this.picked[stream] ?? "");
  }

  pick(stream: string, id: string): void {
    this.picked[stream] = id;
  }

  /** Whether the server took it; its marker list is the effective one after the chain rule. */
  async update(stream: string, patch: Partial<HeldSettings>): Promise<boolean> {
    const held = this.of(stream);
    const next = { ...held, ...("measurement" in patch ? averagedTrace(this.methods, held, patch.measurement?.id) : {}), ...patch };
    const sent = this.storedOf(stream, next);
    this.streams[stream] = sent;
    const mine = (this.updates[stream] ?? 0) + 1;
    this.updates[stream] = mine;
    this.sentFor[stream] = this.channels(stream).join();
    const answer = await this.ask<{ markers?: MarkerSetting[] }>("measure.set", { stream, ...next, raised: undefined }, this.sectionOf(patch, held));
    if (answer !== null) {
      this.accepted[stream] = sent;
    } else if (this.updates[stream] === mine) {
      // A refused value goes back, else every later change sends it again and is refused too.
      this.streams[stream] = this.accepted[stream] ?? emptySettings();
    }
    // The answer to an earlier change does not know the later ones: it would take back a marker set meanwhile.
    if (answer !== null && answer.markers !== undefined && this.updates[stream] === mine) {
      const held = this.streams[stream] ?? emptySettings();
      this.streams[stream] = { ...held, markers: answer.markers ?? [] };
      this.accepted[stream] = $state.snapshot(this.streams[stream]) as HeldSettings;
    }
    if (answer !== null) {
      this.remember(stream);
    }
    return answer !== null;
  }

  private sectionOf(patch: Partial<HeldSettings>, held: HeldSettings): string {
    const touches = (...keys: (keyof HeldSettings)[]): boolean => keys.some((key) => key in patch);
    if (touches("traces", "time_domain", "delay_aperture", "delay_aperture_unit", "iq_view")) {
      return "traces";
    }
    if (touches("markers", "excursion")) {
      return "markers";
    }
    if (touches("spectrum")) {
      return "bandwidth";
    }
    if (touches("level_offset")) {
      return "amplitude";
    }
    const id = patch.measurement?.id ?? held.measurement?.id;
    return "measurement" in patch && this.methods.find((method) => method.id === id)?.group === "standards" ? "standards" : "measure";
  }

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

  /** Also the traces whose channel is not there now. */
  private storedOf(stream: string, settings: HeldSettings): HeldSettings {
    const channels = this.channels(stream);
    const changed = settings.traces.filter((trace) => !isBase(trace, channels) || trace.mode !== "clear_write" || (trace.math ?? "") !== "" || (trace.offset ?? 0) !== 0 || (trace.smoothing ?? 0) > 0);
    const away = (this.streams[stream]?.traces ?? []).filter((trace) => !channels.includes(trace.source) && !settings.traces.some((other) => other.id === trace.id));
    return { ...settings, traces: [...changed, ...away] };
  }

  async reset(stream: string): Promise<void> {
    await this.ask("measure.reset", { stream }, "traces");
  }

  lineShown(stream: string, id: string): boolean {
    return !(this.hiddenLines[stream] ?? []).includes(id);
  }

  toggleLimitShown(stream: string, id: string): void {
    const hidden = this.hiddenLines[stream] ?? [];
    this.hiddenLines[stream] = hidden.includes(id) ? hidden.filter((other) => other !== id) : [...hidden, id];
  }

  setDisplayLine(stream: string, level: number | null, unit = ""): void {
    if (level === null) {
      delete this.displayLines[stream];
    } else {
      this.displayLines[stream] = { level, unit };
    }
  }

  /** A line set in another unit does not show. */
  displayLine(stream: string, unit: string): number | undefined {
    const line = this.displayLines[stream];
    return line?.unit === unit ? line.level : undefined;
  }

  /** "" ends it. A marker that finds no signal by itself becomes a peak marker. */
  track(stream: string): void {
    this.stopTracking();
    this.stopTracking = () => undefined;
    this.tracked = stream;
    if (stream === "") {
      return;
    }
    const { markers } = this.of(stream);
    const active = this.active(stream);
    if (markers.length === 0) {
      void this.update(stream, { markers: addMarker([], "peak") });
    } else if (markers.some((marker) => marker.id === active && !findsSignal(marker))) {
      void this.update(stream, { markers: markers.map((marker) => (marker.id === active ? { ...marker, kind: "peak", track: true, memory: undefined } : marker)) });
    }
    this.stopTracking = trackSignal(this.session, stream, () => this.active(stream), (reason) => {
      this.track("");
      this.errorAt = "markers";
      this.error = errorMessage(reason);
    });
  }

  /** `from`…`to` in the frame's x unit; the server refuses more than eight lines. */
  addLimitLine(stream: string, from: number, to: number, unit: string, level: number): void {
    const lines = this.of(stream).limits ?? [];
    void this.update(stream, { limits: [...lines, newLimit(lines, from, to, unit, level)] });
  }

  removeLimitLine(stream: string, id: string): void {
    void this.update(stream, { limits: (this.of(stream).limits ?? []).filter((line) => line.id !== id) });
  }

  patchLimitLine(stream: string, id: string, patch: Partial<LimitSetting>): void {
    void this.update(stream, { limits: (this.of(stream).limits ?? []).map((line) => (line.id === id ? { ...line, ...patch } : line)) });
  }

  importLimits(stream: string, file: File): Promise<void> {
    return this.importList("measure.limit.import", stream, "limits", file);
  }

  async exportLimit(stream: string, id: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.limit.export", { stream, id, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${id}.${format}`);
    }
  }

  importTransducers(stream: string, file: File): Promise<void> {
    return this.importList("measure.transducer.import", stream, "transducers", file);
  }

  async exportTransducer(stream: string, name: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.transducer.export", { stream, name, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${name}.${format}`);
    }
  }

  /** A file under a name the port holds replaces that fixture's data. */
  importFixture(stream: string, port: 1 | 2, file: File): Promise<void> {
    return this.importList("measure.fixture.import", stream, "fixtures", file, { port, name: file.name.replace(/\.s2p$/i, "") });
  }

  /** Fits to the open or short connected there; returns the alias-free delay limit of the sweep in s, null when refused. */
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

  importRipple(stream: string, file: File): Promise<void> {
    return this.importList("measure.ripple.import", stream, "ripple", file);
  }

  async exportRipple(stream: string, id: string, format: "json" | "csv"): Promise<void> {
    const answer = await this.ask<{ file?: { base64: string } }>("measure.ripple.export", { stream, id, format });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${id}.${format}`);
    }
  }

  async normalise(stream: string): Promise<void> {
    if (this.normalised(stream)) {
      await this.updateTrace(stream, 1, { math: "" });
      return;
    }
    const slot = this.memory.of(stream, 1).find((memory) => memory.name === through)?.slot ?? this.memory.freeSlot(stream, 1);
    if (await this.memory.store(stream, 1, slot, through)) {
      await this.updateTrace(stream, 1, { math: `-T1M${slot}` });
    }
  }

  normalised(stream: string): boolean {
    const math = parseMath(this.of(stream).traces.find((trace) => trace.id === 1)?.math);
    return math?.op === "-" && math.trace === 1 && math.slot > 0;
  }

  /** Whether the server has taken settings of this stream: it has no traces before. */
  accepts(stream: string): boolean {
    return this.accepted[stream] !== undefined;
  }

  /** A refusal is shown on the card and answers null. */
  async ask<T>(method: Method, params: Record<string, unknown>, at = "measure"): Promise<T | null> {
    this.error = null;
    try {
      return (await this.session.client.request<T>(method, { device: this.session.deviceId, ...params })) ?? null;
    } catch (reason) {
      this.errorAt = at;
      this.error = errorMessage(reason);
      return null;
    }
  }
}

const states = new WeakMap<DeviceSession, MeasureState>();

export function measureOf(session: DeviceSession): MeasureState {
  let state = states.get(session);
  if (state === undefined) {
    state = new MeasureState(session);
    states.set(session, state);
  }
  return state;
}
