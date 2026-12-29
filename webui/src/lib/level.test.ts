// Hand-computed values.

import { describe, expect, it } from "vitest";
import { flaggedLines, inputLimit, levelBadge, levelCalibratable, levelInput, levelLine, levelOffset, levelView, sharedRange, timeLeft, type LevelState } from "./level";
import type { SchemaJson } from "./panel";

const schema: SchemaJson = {
  streams: [{ id: "iq", kind: "iq" }],
  parameters: [
    { id: "center", tag: "spectrum.center", access: "read_write" },
    { id: "lo", tag: "iq.center", access: "read" },
    { id: "rate", tag: "iq.sample_rate" },
    { id: "ref", tag: "spectrum.ref_level", unit: "dBFS", access: "read_write", ranges: [{ min: -100, max: 0, step: 1 }] },
  ],
} as SchemaJson;

const state = (covered: boolean, why?: string): LevelState => ({
  calibration: { name: "bench", curves: [{ receiver: "rx1", antenna: "lnaw", start_hz: 12e6, stop_hz: 8e8, points: 26, flagged: 0 }] },
  streams: { trace: [{ channel: "trace[1]", covered, ...(covered ? { offset_db: -30.5 } : { why }) }] },
});

describe("level calibration", () => {
  it("finds the receiver choice and the antenna by their tags", () => {
    const schema = { parameters: [{ id: "path", tag: "iq.receiver", choices: [{ id: "all", tag_value: "both" }, { id: "one" }] }, { id: "port", tag: "iq.antenna" }] } as SchemaJson;
    expect(levelInput(schema, { path: "all", port: "a" })).toEqual({ receiver: "all", antenna: "a", both: true });
    expect(levelInput(schema, { path: "one" }).both).toBe(false);
    expect(levelInput(null, {}).both).toBe(false);
  });

  it("is offered to a receiver that reads dBFS and tunes its IQ stream", () => {
    expect(levelCalibratable(schema)).toBe(true);
    expect(levelCalibratable({ ...schema, parameters: schema.parameters!.map((entry) => (entry.id === "ref" ? { ...entry, unit: "dBm" } : entry)) })).toBe(false);
    expect(levelCalibratable({ ...schema, streams: [] })).toBe(false);
  });

  it("says the unit, the calibration and why not", () => {
    expect(levelLine(null, null, {})).toBe("dBFS, not calibrated");
    expect(levelLine(state(true), { parameters: [{ id: "path", tag: "iq.receiver" }, { id: "port", tag: "iq.antenna" }] } as SchemaJson, { path: "rx1", port: "lnaw" })).toBe("dBm, calibration bench (12 MHz – 800 MHz)");
    expect(levelLine(state(false, "5 MHz is below the calibrated range (12.26 MHz to 800 MHz)"), null, {})).toBe("dBFS: 5 MHz is below the calibrated range (12.26 MHz to 800 MHz)");
    expect([levelBadge(state(true), "trace"), levelBadge(state(false, "x"), "trace"), levelBadge(null, "trace")]).toEqual(["calibrated", "outside", null]);
    expect([levelOffset(state(true)), levelOffset(state(false, "x"))]).toEqual([-30.5, null]);
  });

  it("shows the reference level in dBm only while calibrated", () => {
    const shown = levelView(schema, { ref: -20 }, -30.5);
    expect(shown.values.ref).toBe(-50.5);
    expect(shown.schema.parameters![3]).toMatchObject({ unit: "dBm", ranges: [{ min: -130.5, max: -30.5, step: 1 }] });
    expect(levelView(schema, { ref: -20 }, null).values.ref).toBe(-20);
  });

  it("limits the input, shares the range and words the flags", () => {
    expect([inputLimit(undefined), inputLimit(-10), inputLimit(10)]).toEqual([-20, -30, -20]);
    expect(sharedRange({ id: "a", ranges: [{ min: 1e5, max: 3.8e9 }] } as never, { id: "b", ranges: [{ min: 1e5, max: 8e8 }] } as never)).toEqual({ start: 1e6, stop: 8e8 });
    expect(flaggedLines([{ hz: 5e6, k_db: 1, flags: ["nonlinear"] }], [{ hz: 1e6, why: "weak" }, { hz: 2e6, why: "weak" }])).toEqual([
      "Not used at 1 MHz, 2 MHz: the tone was too weak at this input.",
      "Not used at 5 MHz: no level step read right (compression or a spur).",
    ]);
    expect([timeLeft(0.01, 1), timeLeft(0.5, 30), timeLeft(0.25, 100)]).toEqual(["", "about 30 s left", "about 5 min left"]);
  });
});
