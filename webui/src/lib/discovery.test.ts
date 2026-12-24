import { afterEach, describe, expect, it, vi } from "vitest";
import { discover_interval_ms, scheduleDiscovery } from "./discovery";

/**
 * A `discover` whose calls end when the test says so, so that a test can tell a second call from a waiting one.
 *
 * @return the call, the function that ends the newest call, and how many calls started
 */
function controlledDiscover(): {
  discover: () => Promise<void>;
  finish: () => void;
  started: () => number;
} {
  let resolve: (() => void) | null = null;
  let calls = 0;
  return {
    discover: () => {
      calls += 1;
      return new Promise<void>((done) => {
        resolve = done;
      });
    },
    finish: () => {
      resolve?.();
      resolve = null;
    },
    started: () => calls,
  };
}

afterEach(() => {
  vi.useRealTimers();
});

describe("scheduleDiscovery", () => {
  it("calls discovery at once and then every interval after the previous call ended", async () => {
    vi.useFakeTimers();
    const control = controlledDiscover();
    const rounds: number[] = [];
    const stop = scheduleDiscovery(control.discover, () => rounds.push(1), () => {});
    await Promise.resolve();
    expect(control.started()).toBe(1);

    // One call runs: the interval counts from its end, not from its start.
    await vi.advanceTimersByTimeAsync(discover_interval_ms * 2);
    expect(control.started()).toBe(1);
    expect(rounds).toHaveLength(0);

    control.finish();
    await vi.advanceTimersByTimeAsync(0);
    expect(rounds).toHaveLength(1);
    await vi.advanceTimersByTimeAsync(discover_interval_ms - 1);
    expect(control.started()).toBe(1);
    await vi.advanceTimersByTimeAsync(1);
    expect(control.started()).toBe(2);
    stop();
  });

  it("never runs two calls at the same time", async () => {
    vi.useFakeTimers();
    const control = controlledDiscover();
    const stop = scheduleDiscovery(control.discover, () => {}, () => {});
    await Promise.resolve();

    control.finish();
    await vi.advanceTimersByTimeAsync(discover_interval_ms);
    expect(control.started()).toBe(2);
    // The second call runs longer than the interval: nothing else starts while it does.
    await vi.advanceTimersByTimeAsync(discover_interval_ms * 3);
    expect(control.started()).toBe(2);
    control.finish();
    await vi.advanceTimersByTimeAsync(0);
    expect(control.started()).toBe(2);
    stop();
  });

  it("keeps the schedule going after a failed call and reports the error", async () => {
    vi.useFakeTimers();
    const errors: unknown[] = [];
    let calls = 0;
    const stop = scheduleDiscovery(
      () => {
        calls += 1;
        return Promise.reject(new Error("no plugins answer"));
      },
      () => {},
      (error) => errors.push(error),
    );
    await vi.advanceTimersByTimeAsync(0);
    expect(calls).toBe(1);
    expect(errors).toHaveLength(1);

    await vi.advanceTimersByTimeAsync(discover_interval_ms);
    expect(calls).toBe(2);
    expect(errors).toHaveLength(2);
    stop();
  });

  it("stops when the list page is left: no call after the running one ends", async () => {
    vi.useFakeTimers();
    const control = controlledDiscover();
    const rounds: number[] = [];
    const stop = scheduleDiscovery(control.discover, () => rounds.push(1), () => {});
    await Promise.resolve();

    stop();
    control.finish();
    await vi.advanceTimersByTimeAsync(discover_interval_ms * 5);
    expect(control.started()).toBe(1);
    expect(rounds).toHaveLength(0);
  });
});
describe("scheduleDiscovery once stopped", () => {
  it("reports neither the round nor the failure of the call under way, and schedules none", async () => {
    vi.useFakeTimers();
    for (const ends of ["well", "badly"]) {
      let end: () => void = () => {};
      const reported: string[] = [];
      let calls = 0;
      const stop = scheduleDiscovery(
        () => {
          ++calls;
          return new Promise<void>((done, fail) => {
            end = () => (ends === "well" ? done() : fail(new Error("no")));
          });
        },
        () => reported.push("round"),
        () => reported.push("error"),
      );
      stop();
      end();
      await vi.advanceTimersByTimeAsync(discover_interval_ms * 3);
      expect(reported, ends).toEqual([]);
      expect(calls).toBe(1);
    }
  });
  it("cancels the wait for the next call", async () => {
    vi.useFakeTimers();
    let calls = 0;
    const stop = scheduleDiscovery(async () => void ++calls, () => {}, () => {});
    await vi.advanceTimersByTimeAsync(0);
    stop();
    expect(vi.getTimerCount()).toBe(0);
    await vi.advanceTimersByTimeAsync(discover_interval_ms * 3);
    expect(calls).toBe(1);
  });
});
