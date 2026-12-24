/**
 * The badge state machine: one stream's frames feed it, and it shows the `OVLD` badge while the newest frame carries
 * `overload` and for 1 s after, and the `input_warning` badge the same way, so a flickering flag is still seen. The
 * state is emitted only when it changes. The `limits` and `ripple` verdicts of the newest frame's `measure` header show
 * without a hold.
 */

import type { LimitsReport, RippleReport } from "./measure";
import type { FrameHeader } from "./protocol";

/** The input badge of one plot: the frame's `input_warning` with its level and the device's maximum, in dBm. */
export interface InputBadge {
  state: "near" | "over";
  level: number;
  max: number;
}

/** What a plot shows in its top-left corner. */
export interface BadgeState {
  overload: boolean;
  partial: boolean; // a frame that does not hold the whole sweep
  gap: boolean; // data was lost before a frame
  input: InputBadge | null;
  limits: LimitsReport | null; // the newest frame's limit verdict, null when no frame carried one
  ripple: RippleReport | null; // the newest frame's ripple verdict, null when no frame carried one
  gated: { start: number; stop: number } | null; // the newest frame's time gate interval in s, null when the gate is off
}

/** No badges at all. */
export const no_badges: BadgeState = { overload: false, partial: false, gap: false, input: null, limits: null, ripple: null, gated: null };

/** The hold of a badge: it stays this long after the last frame that carried its flag. */
export const badge_hold_ms = 1000;

// Two input badges are the same when their state, level and max are equal.
function sameInput(a: InputBadge | null, b: InputBadge | null): boolean {
  return a === b || (a !== null && b !== null && a.state === b.state && a.level === b.level && a.max === b.max);
}

// Two limit verdicts are the same when their verdict and the numbers the badge's tooltip shows match, so a changing
// margin reaches the screen but an unchanged report does not re-emit.
function sameLimits(a: LimitsReport | null, b: LimitsReport | null): boolean {
  if (a === null || b === null) {
    return a === b;
  }
  if (a.passed !== b.passed || a.lines.length !== b.lines.length) {
    return false;
  }
  return a.lines.every((line, index) => {
    const other = b.lines[index];
    return other !== undefined && other.id === line.id && other.name === line.name && other.reason === line.reason &&
      other.passed === line.passed && other.worst_margin === line.worst_margin && other.unit === line.unit;
  });
}

// Two ripple verdicts are the same when their verdict and every band's verdict and measurement match.
function sameRipple(a: RippleReport | null, b: RippleReport | null): boolean {
  if (a === null || b === null) {
    return a === b;
  }
  if (a.passed !== b.passed || a.tables.length !== b.tables.length) {
    return false;
  }
  return a.tables.every((table, index) => {
    const other = b.tables[index];
    if (other === undefined || other.id !== table.id || other.name !== table.name || other.unit !== table.unit ||
        other.reason !== table.reason || other.passed !== table.passed || other.bands?.length !== table.bands?.length) {
      return false;
    }
    return (table.bands ?? []).every((band, at) => {
      const otherBand = other.bands?.[at];
      return otherBand !== undefined && otherBand.passed === band.passed && otherBand.measured === band.measured;
    });
  });
}

// Two gate intervals are the same when both edges match.
function sameGate(a: { start: number; stop: number } | null, b: { start: number; stop: number } | null): boolean {
  return a === b || (a !== null && b !== null && a.start === b.start && a.stop === b.stop);
}

/**
 * The badge state machine of one stream: `note` feeds it a frame header, the state shows while a deadline stands in
 * the future, and a timer re-checks the earliest deadline so a badge clears without a new frame.
 */
export class BadgeHold {
  #overloadUntil = 0;
  #partialUntil = 0;
  #gapUntil = 0;
  #inputUntil = 0;
  #input: InputBadge | null = null;
  #limits: LimitsReport | null = null;
  #ripple: RippleReport | null = null;
  #gated: { start: number; stop: number } | null = null;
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
    if (header.complete === false) {
      this.#partialUntil = now + badge_hold_ms;
    }
    if (header.gap === true) {
      this.#gapUntil = now + badge_hold_ms;
    }
    const warning = header.input_warning ?? null;
    if (warning !== null) {
      this.#input = { state: warning.state, level: warning.level, max: warning.max };
      this.#inputUntil = now + badge_hold_ms;
    }
    const limits = (header as { measure?: { limits?: LimitsReport | null } }).measure?.limits ?? null;
    if (limits !== null) {
      this.#limits = limits; // the newest frame's verdict, shown without a hold
    }
    const ripple = (header as { measure?: { ripple?: RippleReport | null } }).measure?.ripple ?? null;
    if (ripple !== null) {
      this.#ripple = ripple;
    }
    const measure = (header as { measure?: { time_gate?: { start: number; stop: number } | null } }).measure;
    if (measure !== undefined) {
      // The server writes `time_gate` only while the gate is on, so a processed frame without it turns the badge off.
      this.#gated = measure.time_gate ?? null;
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
      partial: now < this.#partialUntil,
      gap: now < this.#gapUntil,
      input: now < this.#inputUntil ? this.#input : null,
      limits: this.#limits,
      ripple: this.#ripple,
      gated: this.#gated,
    };
  }

  /** Emits the state when it changed and schedules the re-check of the earliest deadline still ahead. */
  refresh(): void {
    const next = this.state();
    if (
      next.overload !== this.#emitted.overload ||
      next.partial !== this.#emitted.partial ||
      next.gap !== this.#emitted.gap ||
      !sameInput(next.input, this.#emitted.input) ||
      !sameLimits(next.limits, this.#emitted.limits) ||
      !sameRipple(next.ripple, this.#emitted.ripple) ||
      !sameGate(next.gated, this.#emitted.gated)
    ) {
      this.#emitted = next;
      this.#emit(next);
    }
    if (this.#timer !== null) {
      clearTimeout(this.#timer);
      this.#timer = null;
    }
    const now = Date.now();
    const ahead = [this.#overloadUntil, this.#partialUntil, this.#gapUntil, this.#inputUntil].filter((until) => until > now);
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