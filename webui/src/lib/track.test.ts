import { describe, expect, it } from "vitest";

import { measureOf } from "./measure.svelte";
import type { DecodedFrame, ProtocolClient } from "./protocol";
import { SessionPool, type DeviceSession } from "./session.svelte";
import { trackedCentre } from "./track";

/** 101 points of 1 MHz around `centre` with a signal at `at`, which marker M1 reads. */
function sweep(centre: number, at: number, level = -20): DecodedFrame {
  const start = centre - 50e6;
  const values = Float32Array.from({ length: 101 }, (_, index) => (Math.abs(start + index * 1e6 - at) < 1 ? level : -90 + (index % 7)));
  return {
    header: { settings_sequence: 0, x: { unit: "Hz", start, stop: centre + 50e6, count: 101 }, measure: { markers: [{ id: "M1", channel: "t", found: true, x: at, y: level, unit: "dBm", warnings: [] }] } },
    channels: [{ id: "t", unit: "dBm", complex: false, values }],
  } as unknown as DecodedFrame;
}

describe("trackedCentre", () => {
  it("is the marker's frequency, and null near the middle, on noise and for another marker", () => {
    expect(trackedCentre(sweep(500e6, 520e6), "M1")).toBe(520e6);
    expect(trackedCentre(sweep(500e6, 480e6), "M1")).toBe(480e6);
    expect(trackedCentre(sweep(500e6, 501e6), "M1")).toBeNull();
    expect(trackedCentre(sweep(500e6, 520e6, -80), "M1")).toBeNull();
    expect(trackedCentre(sweep(500e6, 520e6), "M2")).toBeNull();
  });
});

describe("signal track", () => {
  function tracking(refuse = false) {
    const writes: unknown[] = [];
    let session: DeviceSession;
    const client = {
      on: () => () => undefined,
      request: (method: string, params: { changes?: [string, number][] }) => {
        if (method === "device.write") {
          writes.push(params.changes![0][1]);
          session.values = { ...session.values, centre: Math.min(params.changes![0][1], 1e9) };
          return refuse ? Promise.reject(new Error("no")) : Promise.resolve({ results: [] });
        }
        return Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    session = new SessionPool(client).acquire("d1");
    session.schema = { parameters: [{ id: "centre", tag: "spectrum.center", type: "real", access: "read_write" }], streams: [{ id: "spectrum", channels: ["t"] }] };
    session.values = { centre: 500e6 };
    let push: (frame: DecodedFrame) => void = () => undefined;
    session.onFrame = (_stream, listener) => {
      push = listener;
      return () => (push = () => undefined);
    };
    const state = measureOf(session);
    const feed = async (frame: DecodedFrame): Promise<void> => {
      push(frame);
      await new Promise((done) => setTimeout(done));
    };
    return { writes, state, feed, session };
  }

  it("writes the centre once per move, also back to the same signal after the user moved the window", async () => {
    const { writes, state, feed, session } = tracking();
    state.track("spectrum");
    expect(state.of("spectrum").markers).toMatchObject([{ id: "M1", kind: "peak" }]);
    await feed(sweep(500e6, 520e6));
    await feed(sweep(520e6, 520e6));
    expect(writes).toEqual([520e6]);
    session.values = { centre: 490e6 };
    await feed(sweep(490e6, 520e6));
    expect(writes).toEqual([520e6, 520e6]);
    state.track("");
    await feed(sweep(520e6, 540e6));
    expect(writes).toHaveLength(2);
  });

  it("asks once for a centre past the device's limit", async () => {
    const { writes, state, feed } = tracking();
    state.track("spectrum");
    await feed(sweep(1e9, 1.02e9));
    await feed(sweep(1e9, 1.02e9));
    expect(writes).toEqual([1.02e9]);
  });

  it("ends with the reason when the device refuses", async () => {
    const { state, feed } = tracking(true);
    state.track("spectrum");
    await feed(sweep(500e6, 520e6));
    expect(state.tracked).toBe("");
    expect(state.error).toBe("no");
  });

  it("turns a fixed marker into a peak marker", async () => {
    const { state } = tracking();
    await state.update("spectrum", { markers: [{ id: "M1", kind: "x", x: 5e8 }] });
    state.track("spectrum");
    expect(state.of("spectrum").markers).toMatchObject([{ id: "M1", kind: "peak", track: true }]);
  });
});
