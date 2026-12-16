/**
 * The badge state machine of doc/webui.md#screens: one stream's frames feed it, and it shows the `OVLD` badge while
 * the newest frame carries `overload` and for 1 s after, and the `input_warning` badge the same way, so a flickering
 * flag is still seen. The state is emitted only when it changes.
 */

import type { FrameHeader } from "./protocol";

/** The input badge of one plot: the frame's `input_warning` with its level and the device's maximum, in dBm. */
export interface InputBadge {
  state: "near" | "over";
  level: number;
  max: number;
}

/** What a plot shows in its top-left corner (doc/webui.md#screens). */
export interface BadgeState {
  overload: boolean;
  input: InputBadge | null;
}

/** No badges at all. */
export const no_badges: BadgeState = { overload: false, input: null };

/** The hold of doc/webui.md#screens: a badge stays this long after the last frame that carried its flag. */
export const badge_hold_ms = 1000;

// Two input badges are the same when their state, level and max are equal.
function sameInput(a: InputBadge | null, b: InputBadge | null): boolean {
  return a === b || (a !== null && b !== null && a.state === b.state && a.level === b.level && a.max === b.max);
}

/**
 * The badge state machine of one stream: `note` feeds it a frame header, the state shows while a deadline stands in
 * the future, and a timer re-checks the earliest deadline so a badge clears without a new frame.
 */
export class BadgeHold {
  #overloadUntil = 0;
  #inputUntil = 0;
  #input: InputBadge | null = null;
  #timer: ReturnType<typeof setTimeout> | null = null;
  #emitted: BadgeState = no_badges;
  #emit: (state: BadgeState) => void;

  /**
   * @param emit called with the state whenever it changes
   */
  constructor(emit: (state: BadgeState) => void) {
    this.#emit = emit;
  }

  /**
   * Notes one frame's header: an `overload` flag or an `input_warning` extends that badge's hold to 1 s from now.
   *
   * @param header the frame's header
   */
  note(header: FrameHeader): void {
    const now = Date.now();
    if (header.overload === true) {
      this.#overloadUntil = now + badge_hold_ms;
    }
    const warning = header.input_warning ?? null;
    if (warning !== null) {
      this.#input = { state: warning.state, level: warning.level, max: warning.max };
      this.#inputUntil = now + badge_hold_ms;
    }
    this.refresh();
  }

  /**
   * The state the frames so far give.
   *
   * @param now the moment to read the deadlines at; the clock now by default
   *
   * @return the badge state
   */
  state(now = Date.now()): BadgeState {
    return {
      overload: now < this.#overloadUntil,
      input: now < this.#inputUntil ? this.#input : null,
    };
  }

  /** Emits the state when it changed and schedules the re-check of the earliest deadline still ahead. */
  refresh(): void {
    const next = this.state();
    if (next.overload !== this.#emitted.overload || !sameInput(next.input, this.#emitted.input)) {
      this.#emitted = next;
      this.#emit(next);
    }
    if (this.#timer !== null) {
      clearTimeout(this.#timer);
      this.#timer = null;
    }
    const now = Date.now();
    const ahead = [this.#overloadUntil, this.#inputUntil].filter((until) => until > now);
    if (ahead.length > 0) {
      const deadline = Math.min(...ahead);
      this.#timer = setTimeout(() => {
        this.#timer = null;
        this.refresh();
      }, deadline - now);
    }
  }

  /** Stops the timer; the hold ends with the plot. */
  dispose(): void {
    if (this.#timer !== null) {
      clearTimeout(this.#timer);
      this.#timer = null;
    }
  }
}