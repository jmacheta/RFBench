import { describe, expect, it } from "vitest";
import { maskText, nextRow, parseMask, tableRows, withRows } from "./mask";
import { defaultMeasurement, limitLines, measurementArt, measurementRows, type MaskSegment, type MeasurementReadout } from "./measure";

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
  it("says an upper bound where the floor is near, one line per offset", () => {
    const fields = readout({ id: "phase_noise", noise_points: [{ offset: 1000, level: -90, at_most: true, reason: "" }, { offset: 10, at_most: false, reason: "below 3 RBW" }] });
    expect(limitLines(fields, { id: "phase_noise" }, "Hz", "dBm").map((line) => `${line.name}|${line.value}`)).toEqual(["1 kHz|≤ −90,00 dBc/Hz", "10 Hz|below 3 RBW"]);
    expect(measurementRows(fields, "Hz", "dBm")).toEqual([]);
  });
  it("orders mask segments worst first, each with its place, limit, margin and verdict", () => {
    const setting = { id: "sem", segments: [{ start: 2.4e6, stop: 5e6, dbc: -30 }, { start: 5e5, stop: 2e6, side: "upper" as const, dbm: -50 }, { start: 6e6, stop: 7e6, dbc: -40 }] };
    const fields = readout({ segments: [{ margin: 4, reason: "" }, { margin: -12.3, reason: "" }, { reason: "outside span" }] });
    expect(limitLines(fields, setting, "Hz", "dBm")).toEqual([
      { name: "+500 kHz–2 MHz", value: "−50 dBm", margin: "margin −12,30 dB", verdict: "FAIL", worst: -12.3 },
      { name: "±2,4–5 MHz", value: "−30 dBc", margin: "margin 4,00 dB", verdict: "PASS", worst: 4 },
      { name: "±6–7 MHz", value: "−40 dBc", margin: "outside span", verdict: "", worst: Infinity },
    ]);
  });
  it("judges a spurious range by its worst spur, and one without a spur only when all spurs are listed", () => {
    const setting = { id: "spurious", ranges: [{ start: 1e6, stop: 2e6, limit: -40 }, { start: 3e6, stop: 4e6, limit: -60 }] };
    const spur = { x: 3.5e6, level: -40, limit: -60, margin: -20, range: 2, harmonic: 0 };
    const all = limitLines(readout({ id: "spurious", spurs: [spur], found: 1 }), setting, "Hz", "dBm");
    expect(all.map((line) => `${line.name}|${line.margin}|${line.verdict}`)).toEqual(["3–4 MHz|margin −20,00 dB|FAIL", "1–2 MHz|margin > 6,00 dB|PASS"]);
    const cut = limitLines(readout({ id: "spurious", spurs: [spur], found: 3 }), setting, "Hz", "dBm");
    expect(cut[1]).toMatchObject({ margin: "not listed", verdict: "" });
    const outside = limitLines(readout({ id: "spurious", spurs: [], found: 0, warnings: ["range 1 is partly outside span"] }), setting, "Hz", "dBm");
    expect(outside.map((line) => line.margin)).toEqual(["margin > 6,00 dB", "partly outside span"]);
    const overlap = { ...setting, ranges: [...setting.ranges, { start: 3.2e6, stop: 5e6, limit: -90 }] };
    const third = limitLines(readout({ id: "spurious", spurs: [spur], found: 1 }), overlap, "Hz", "dBm").find((line) => line.name === "3,2–5 MHz");
    expect(third).toMatchObject({ margin: "see range 2", verdict: "" });
  });
  it("edits the rows of each table", () => {
    expect(tableRows({ id: "phase_noise" }).map((row) => row.offset)).toEqual([1e3, 1e4, 1e5, 1e6]);
    expect(withRows({ id: "phase_noise" }, [{ offset: 5 }]).offsets).toEqual([5]);
    expect(nextRow({ id: "phase_noise", offsets: [2e3] })).toEqual({ offset: 2e4 });
    expect(nextRow({ id: "sem", segments: [{ start: 1, stop: 3, dbc: -30 }] })).toEqual({ start: 3, stop: 5, dbc: -30 });
    expect(nextRow({ id: "spurious", ranges: [{ start: 1, stop: 3, limit: -40 }] })).toEqual({ start: 1, stop: 3, limit: -40 });
  });
});
