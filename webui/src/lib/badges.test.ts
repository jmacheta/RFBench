import { afterEach, describe, expect, it, vi } from "vitest";
import { BadgeHold, badge_hold_ms, no_badges, type BadgeState } from "./badges";
import type { FrameHeader, InputWarning } from "./protocol";

// A frame header carrying only the fields the hold reads.
function header(overload: boolean, input: InputWarning | null = null): FrameHeader {
  return { overload, input_warning: input } as FrameHeader;
}

// A hold and the states it emitted, in order.
function tracked(): { hold: BadgeHold; states: BadgeState[] } {
  const states: BadgeState[] = [];
  const hold = new BadgeHold((next) => states.push(next));
  return { hold, states };
}

afterEach(() => {
  vi.useRealTimers();
});

describe("BadgeHold", () => {
  it("shows OVLD while the newest frame is overloaded and for 1 s after", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    hold.note(header(true));
    expect(hold.state().overload).toBe(true);
    hold.note(header(false)); // a clean frame does not cut the hold short
    expect(hold.state().overload).toBe(true);
    vi.advanceTimersByTime(badge_hold_ms - 1);
    expect(hold.state().overload).toBe(true);
    vi.advanceTimersByTime(1);
    expect(hold.state().overload).toBe(false);
    expect(states.at(-1)).toEqual(no_badges);
  });

  it("keeps the badge on while a flickering overload keeps arriving", () => {
    vi.useFakeTimers();
    const { hold } = tracked();
    hold.note(header(true));
    vi.advanceTimersByTime(800);
    hold.note(header(true)); // the hold extends from the newest overloaded frame
    vi.advanceTimersByTime(900);
    expect(hold.state().overload).toBe(true);
    vi.advanceTimersByTime(101);
    expect(hold.state().overload).toBe(false);
  });

  it("shows the input badge with its level and maximum and holds it 1 s", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    hold.note(header(false, { state: "near", level: 12, max: 20 }));
    expect(hold.state().input).toEqual({ state: "near", level: 12, max: 20 });
    hold.note(header(false));
    expect(hold.state().input?.state).toBe("near");
    vi.advanceTimersByTime(badge_hold_ms);
    expect(hold.state().input).toBe(null);
    expect(states.at(-1)).toEqual(no_badges);
  });

  it("follows a new input warning and emits only when the state changes", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    hold.note(header(false, { state: "near", level: 12, max: 20 }));
    hold.note(header(false, { state: "near", level: 12, max: 20 })); // the same warning: no new emission
    hold.note(header(false, { state: "over", level: 25, max: 20 }));
    expect(states).toHaveLength(2);
    expect(hold.state().input).toEqual({ state: "over", level: 25, max: 20 });
    hold.dispose();
  });

  it("shows the limit verdict without a hold and emits only when its numbers change", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    const failing = { passed: false, lines: [{ id: "L1", name: "", reason: "", passed: false, worst_margin: -10, worst_x: 0, ranges: [], unit: "dBm" }] };
    hold.note({ ...header(false), measure: { limits: failing } } as FrameHeader);
    expect(hold.state().limits).toEqual(failing);
    expect(states).toHaveLength(1);
    hold.note({ ...header(false), measure: { limits: { ...failing, lines: [{ ...failing.lines[0], worst_margin: -11 }] } } } as FrameHeader); // the margin moves: the tooltip follows
    expect(states).toHaveLength(2);
    hold.note(header(false)); // a frame without verdicts keeps the newest one on screen
    expect(hold.state().limits?.lines[0].worst_margin).toBe(-11);
    expect(states).toHaveLength(2);
    hold.note({ ...header(false), measure: { limits: { passed: true, lines: [] } } } as FrameHeader);
    expect(states).toHaveLength(3);
    expect(hold.state().limits?.passed).toBe(true);
    hold.dispose();
  });

  it("shows the ripple verdict without a hold and emits only when its bands change", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    const failing = {
      passed: false,
      tables: [{ id: "R1", name: "", reason: "", passed: false, unit: "dB", bands: [{ f1: 1e9, f2: 2e9, max: 0.5, passed: false, reason: "", measured: 0.7 }] }],
    };
    hold.note({ ...header(false), measure: { ripple: failing } } as FrameHeader);
    expect(hold.state().ripple).toEqual(failing);
    expect(states).toHaveLength(1);
    const moved = { ...failing.tables[0].bands[0], measured: 0.8 };
    hold.note({ ...header(false), measure: { ripple: { ...failing, tables: [{ ...failing.tables[0], bands: [moved] }] } } } as FrameHeader); // the measurement moves: the badge follows
    expect(states).toHaveLength(2);
    hold.note(header(false)); // a frame without a verdict keeps the newest one on screen
    expect(hold.state().ripple?.tables[0].bands?.[0].measured).toBe(0.8);
    expect(states).toHaveLength(2);
    hold.dispose();
  });

  it("shows the gate's interval without a hold, follows it, and turns off with the frame that has no gate", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    hold.note({ ...header(false), measure: { time_gate: { start: 2e-9, stop: 6e-9 } } } as FrameHeader);
    expect(hold.state().gated).toEqual({ start: 2e-9, stop: 6e-9 });
    expect(states).toHaveLength(1);
    hold.note({ ...header(false), measure: { time_gate: { start: 2e-9, stop: 8e-9 } } } as FrameHeader); // the edge moves
    expect(states).toHaveLength(2);
    hold.note({ ...header(false), measure: {} } as FrameHeader); // the gate is off: the badge clears
    expect(hold.state().gated).toBe(null);
    expect(states).toHaveLength(3);
    hold.note(header(false)); // a frame without a measure header keeps the last state
    expect(hold.state().gated).toBe(null);
    hold.dispose();
  });

  it("stays silent without flags and stops emitting once disposed", () => {
    vi.useFakeTimers();
    const { hold, states } = tracked();
    hold.note(header(false));
    expect(states).toHaveLength(0);
    hold.note(header(true));
    expect(states).toHaveLength(1);
    hold.dispose();
    vi.advanceTimersByTime(badge_hold_ms * 2);
    expect(states).toHaveLength(1); // the timer is gone: no emission after dispose
  });
});