/**
 * The layer-2 settings of one device session (doc/webui.md#layer-2): per trace stream, held in the browser and sent whole
 * with `measure.set` on every change, and the marker the user picked. One state per session, so a session the pool
 * starts again starts with none.
 */

import { errorMessage } from "./format";
import { activeMarker, decodeBytes, decodeFile, defaultSettings, encodeFile, shownTraces, type StreamSettings, type TraceSetting } from "./measure";
import type { DecodedFrame } from "./protocol";
import type { DeviceSession } from "./session.svelte";

/** The memory files of one stream, per slot; a slot without a file holds none. */
type SlotFiles = Record<string, DecodedFrame | undefined>;

// ponytail: a download is an anchor click; the browser keeps no copy of the file
function download(base64: string, name: string): void {
  const url = URL.createObjectURL(new Blob([decodeBytes(base64).buffer as ArrayBuffer]));
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = name;
  anchor.click();
  // The URL lives until the next task: Firefox and Safari read the blob after the click returns.
  setTimeout(() => URL.revokeObjectURL(url), 0);
}

/** The layer-2 settings of one device session. */
export class MeasureState {
  readonly session: DeviceSession;
  streams = $state<Record<string, StreamSettings>>({});
  picked = $state<Record<string, string>>({});
  error = $state<string | null>(null);
  files = $state<Record<string, SlotFiles>>({}); // the slots' files, kept per session and stream
  shown = $state<Record<string, string[]>>({}); // the slots drawn beside the live trace, per stream
  chosen = $state(""); // the stream the Measure and Traces keys work on, shared per session
  hidden = $state<Record<string, number[]>>({}); // the traces the tiles do not draw, per stream
  storeFrom = $state<Record<string, number>>({}); // the trace a store takes its frame from, per stream

  /**
   * @param session the device session
   */
  constructor(session: DeviceSession) {
    this.session = session;
  }

  /**
   * The settings of a stream.
   *
   * @param stream the stream id
   *
   * @return its settings, the defaults when none were set
   */
  of(stream: string): StreamSettings {
    return this.streams[stream] ?? defaultSettings();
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
   * Switches a trace's Show checkbox: shown traces are hidden, hidden ones shown again.
   *
   * @param stream the stream id
   * @param id the trace number
   */
  toggleTrace(stream: string, id: number): void {
    const hidden = this.hidden[stream] ?? [];
    this.hidden[stream] = hidden.includes(id) ? hidden.filter((other) => other !== id) : [...hidden, id];
  }

  /**
   * The trace a store of a stream takes its frame from, 1 when none was picked.
   *
   * @param stream the stream id
   *
   * @return the trace number
   */
  storeTrace(stream: string): number {
    return this.storeFrom[stream] ?? 1;
  }

  /**
   * Picks the trace a store of a stream takes its frame from.
   *
   * @param stream the stream id
   * @param id the trace number, 1–6
   */
  pickStoreTrace(stream: string, id: number): void {
    this.storeFrom[stream] = id;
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
   * Changes the settings of a stream and sends them.
   *
   * @param stream the stream id
   * @param patch the fields that change
   *
   * @return the request's promise
   */
  update(stream: string, patch: Partial<StreamSettings>): Promise<void> {
    const next = { ...this.of(stream), ...patch };
    this.streams[stream] = next;
    return this.send("measure.set", { stream, ...next });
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
   * Toggles a slot's Show checkbox: drawn beside the live trace while checked.
   *
   * @param stream the stream id
   * @param slot the slot
   */
  toggleShow(stream: string, slot: string): void {
    const shown = this.shown[stream] ?? [];
    this.shown[stream] = shown.includes(slot) ? shown.filter((other) => other !== slot) : [...shown, slot];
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
  private async ask<T>(method: string, params: Record<string, unknown>): Promise<T | null> {
    this.error = null;
    try {
      return (await this.session.client.request<T>(method, { device: this.session.deviceId, ...params })) ?? null;
    } catch (reason) {
      this.error = errorMessage(reason);
      return null;
    }
  }

  /** Sends one layer-2 request; a refusal is shown on the card. */
  private async send(method: string, params: Record<string, unknown>): Promise<void> {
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
