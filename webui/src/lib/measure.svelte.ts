/**
 * The layer-2 settings of one device session (doc/webui.md#layer-2): per trace stream, held in the browser and sent whole
 * with `measure.set` on every change, and the marker the user picked. One state per session, so a session the pool
 * starts again starts with none.
 */

import { errorMessage } from "./format";
import { activeMarker, defaultSettings, type StreamSettings } from "./measure";
import type { DeviceSession } from "./session.svelte";

/** The layer-2 settings of one device session. */
export class MeasureState {
  readonly session: DeviceSession;
  streams = $state<Record<string, StreamSettings>>({});
  picked = $state<Record<string, string>>({});
  error = $state<string | null>(null);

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

  /** Sends one layer-2 request; a refusal is shown on the card. */
  private async send(method: string, params: Record<string, unknown>): Promise<void> {
    this.error = null;
    try {
      await this.session.client.request(method, { device: this.session.deviceId, ...params });
    } catch (reason) {
      this.error = errorMessage(reason);
    }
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
