import { describe, expect, it } from "vitest";
import { maskText, parseMask, parseOffsets } from "./mask";
import { defaultMeasurement, measurementArt, measurementRows, type MaskSegment, type MeasurementReadout } from "./measure";

const mask: MaskSegment[] = [
  { start: 1e5, stop: 5e5, side: "both", dbc: -30 },
  { start: 5e5, stop: 1e6, side: "upper", dbm: -50, ibw: 3e4 },
];

describe("mask files", () => {
  it("round-trips through JSON and CSV", () => {
    expect(parseMask(maskText(mask, "json"))).toEqual(mask);
    expect(parseMask(maskText(mask, "csv"))).toEqual(mask);
  });
  it("refuses a file that is no mask", () => {
    expect(parseMask("[1")).toBe("the file is not JSON");
    expect(parseMask("a,b\n1,2\n")).toBe("the first line is not start,stop,side,dbc,dbm,ibw");
    expect(parseMask("start,stop,side,dbc,dbm,ibw\n1,2,both,,,\n")).toBe("segment 1 is not start, stop, side and a limit");
    expect(parseMask("[]")).toBe("a mask has 1 to 16 segments");
  });
  it("reads offsets with SI prefixes", () => {
    expect(parseOffsets("1k; 10k 1M")).toEqual([1e3, 1e4, 1e6]);
    expect(parseOffsets("1k; -2")).toBeNull();
  });
});

describe("transmitter measurements", () => {
  const readout = (fields: Partial<MeasurementReadout>): MeasurementReadout => ({ id: "sem", unit: "dB", warnings: [], ...fields });

  it("lays a neutral mask out inside the span", () => {
    const setting = defaultMeasurement("sem", 90e6, 110e6);
    expect([setting.start, setting.stop]).toEqual([98e6, 102e6]);
    expect(setting.segments?.map((segment) => [segment.start, segment.stop])).toEqual([
      [2.4e6, 5e6],
      [5e6, 9e6],
    ]);
  });
  it("draws each segment's limit on its sides", () => {
    const art = measurementArt(
      readout({ fundamental_x: 100, segments: [{ limit: -30, reason: "" }, { limit: -50, reason: "" }] }),
      { id: "sem", start: 99, stop: 101, segments: [{ start: 2, stop: 3 }, { start: 5, stop: 6, side: "upper" }] },
    );
    expect(art?.segments).toEqual([
      { from: 97, to: 98, y: -30 },
      { from: 102, to: 103, y: -30 },
      { from: 105, to: 106, y: -50 },
    ]);
  });
  it("says at most where the floor is near", () => {
    const rows = measurementRows(
      readout({ id: "phase_noise", noise_points: [{ offset: 1000, level: -90, at_most: true, reason: "" }, { offset: 10, at_most: false, reason: "below 3 RBW" }] }),
      "Hz",
      "dBm",
    );
    expect(rows.map((row) => row.value)).toEqual(["at most −90,00 dBc/Hz", "below 3 RBW"]);
  });
});
