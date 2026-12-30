import { describe, expect, it } from "vitest";
import type { StreamSettings } from "./measure";
import type { DecodedFrame } from "./protocol";
import { traceUnits, type TraceInput } from "./trace_units";

const frame = {
  header: { x: { unit: "Hz", start: 1e6, stop: 3e6, count: 3 }, y: null, channels: [], info: {}, provenance: {}, complete: true },
  channels: [
    { id: "trace[1]", unit: "dBm", complex: false, values: Float32Array.from([-90, -20, -90]) },
    { id: "trace[2]", unit: "dBm", complex: false, values: Float32Array.from([-80, -30, -80]) },
  ],
} as unknown as DecodedFrame;

const input: TraceInput = {
  frame,
  schema: {},
  values: {},
  settings: {},
  traceSettings: { traces: [{ id: 1, source: "trace[1]" }, { id: 2, source: "trace[2]" }], markers: [] } as unknown as StreamSettings,
  hidden: [],
  memories: [],
  channels: ["trace[1]", "trace[2]"],
  frameXUnit: "Hz",
  run: null,
  logFrequency: false,
  peakTables: [],
  displayLine: -50,
  lineShown: () => true,
  levelOffset: null,
  deviceLevel: null,
  underlayAxis: null,
  hold: (_key, _shown, _complete, fit) => fit(),
  runRange: () => null,
};

describe("the plots of a trace frame", () => {
  it("overlays the traces on one level axis", () => {
    const { units } = traceUnits(input);
    expect(units.map((unit) => [unit.key, unit.data.series.length, unit.displayLine])).toEqual([["overlay", 2, -50]]);
    expect(units[0].axis).not.toBeNull();
  });
  it("splits them into one plot a trace, and Autoscale holds no axis", () => {
    const { units } = traceUnits({ ...input, settings: { trace_layout: "split", autoscale: true } });
    expect(units.map((unit) => [unit.key, unit.axis])).toEqual([["split-1", null], ["split-2", null]]);
  });
});
