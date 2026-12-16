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