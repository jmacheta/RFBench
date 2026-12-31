import type { LimitsReport, RippleReport } from "./measure";
import type { FrameHeader } from "./protocol";

/** dBm */
interface InputBadge {
  state: "near" | "over";
  level: number;
  max: number;
}

export interface BadgeState {
  overload: boolean;
  partial: boolean; // a frame that does not hold the whole sweep
  gap: boolean; // data was lost before a frame
  input: InputBadge | null;
  limits: LimitsReport | null;
  ripple: RippleReport | null;
  gated: { start: number; stop: number } | null; // s, null when the gate is off
}

export const no_badges: BadgeState = { overload: false, partial: false, gap: false, input: null, limits: null, ripple: null, gated: null };

/** A flickering flag is still seen. */
export const badge_hold_ms = 1000;

/** A flag stays while the newest frame has it, and the hold starts with the first frame without it. */
function heldUntil(until: number, on: boolean, now: number): number {
  if (on) {
    return Infinity;
  }
  return until === Infinity ? now + badge_hold_ms : until;
}

function sameInput(a: InputBadge | null, b: InputBadge | null): boolean {
  return a === b || (a !== null && b !== null && a.state === b.state && a.level === b.level && a.max === b.max);
}

// Only what the badge's tooltip shows counts, so an unchanged report does not re-emit.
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

function sameGate(a: { start: number; stop: number } | null, b: { start: number; stop: number } | null): boolean {
  return a === b || (a !== null && b !== null && a.start === b.start && a.stop === b.stop);
}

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

  constructor(emit: (state: BadgeState) => void) {
    this.#emit = emit;
  }

  note(header: FrameHeader): void {
    const now = Date.now();
    this.#overloadUntil = heldUntil(this.#overloadUntil, header.overload === true, now);
    this.#partialUntil = heldUntil(this.#partialUntil, header.complete === false && header.swept === undefined, now);
    if (header.gap === true) {
      this.#gapUntil = now + badge_hold_ms;
    }
    const warning = header.input_warning ?? null;
    if (warning !== null) {
      this.#input = { state: warning.state, level: warning.level, max: warning.max };
    }
    this.#inputUntil = heldUntil(this.#inputUntil, warning !== null, now);
    const limits = header.measure?.limits ?? null;
    if (limits !== null) {
      this.#limits = limits; // shown without a hold
    }
    const ripple = header.measure?.ripple ?? null;
    if (ripple !== null) {
      this.#ripple = ripple;
    }
    const { measure } = header;
    if (measure !== undefined) {
      // The server writes `time_gate` only while the gate is on.
      this.#gated = measure.time_gate ?? null;
    }
    this.refresh();
  }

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
    const ahead = [this.#overloadUntil, this.#partialUntil, this.#gapUntil, this.#inputUntil].filter((until) => until > now && until < Infinity);
    if (ahead.length > 0) {
      const deadline = Math.min(...ahead);
      this.#timer = setTimeout(() => {
        this.#timer = null;
        this.refresh();
      }, deadline - now);
    }
  }

  dispose(): void {
    if (this.#timer !== null) {
      clearTimeout(this.#timer);
      this.#timer = null;
    }
  }
}