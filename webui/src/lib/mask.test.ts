import { describe, expect, it } from "vitest";
import { maskText, nextRow, parseMask, spurCsv, tableRows, withRows } from "./mask";
import { defaultMeasurement, limitLines, measurementArt, measurementHeadline, measurementRows, noiseLimitLine, type MaskSegment, type MeasurementReadout } from "./measure";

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
  it("says each offset's margin and verdict, and the overall one with its worst margin", () => {
    const point = { at_most: false, reason: "" };
    const fields = readout({
      id: "phase_noise",
      unit: "dBc/Hz",
      passed: false,
      worst_margin: -3.2,
      worst_offset: 199526,
      noise_points: [
        { ...point, offset: 1e3, level: -90, limit: -80, margin: 10, passed: true },
        { ...point, offset: 1e4, level: -90, limit: -95, margin: -5, passed: false },
        { ...point, offset: 1e5, level: -120, at_most: true, limit: -130, margin: -10 },
        { ...point, offset: 1e6, level: -120 },
      ],
    });
    expect(limitLines(fields, { id: "phase_noise" }, "Hz", "dBm").map((line) => `${line.margin}|${line.verdict}`)).toEqual([
      "10,00 dB|PASS",
      "−5,00 dB|FAIL",
      "no verdict|",
      "|",
    ]);
    expect(measurementRows(fields, "Hz", "dBm")).toEqual([
      { label: "Verdict", value: "FAIL" },
      { label: "Worst margin", value: "−3,20 dB at 200 kHz" },
    ]);
    expect(measurementHeadline(fields)?.verdict).toEqual({ text: "FAIL, −3,20 dB at 200 kHz", fail: true });
    expect(measurementHeadline(readout({ id: "phase_noise", noise_points: [{ ...point, offset: 1e3 }] }))?.verdict).toBeUndefined();
  });
  it("draws the limit line between the limited offsets only", () => {
    const point = { at_most: false, reason: "" };
    const points = [{ ...point, offset: 1e6, limit: -110 }, { ...point, offset: 1e5 }, { ...point, offset: 1e4, limit: -70 }, { ...point, offset: 1e4, limit: -60 }];
    expect(noiseLimitLine(points)).toEqual([{ from: 1e4, to: 1e6, y: -70, y2: -110, dashed: true, label: "Limit" }]);
    expect(noiseLimitLine([{ ...point, offset: 100, limit: -50 }])).toMatchObject([{ from: 80, to: 125, y: -50, y2: -50 }]);
    expect(noiseLimitLine([{ ...point, offset: 100 }])).toEqual([]);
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
    expect(withRows({ id: "phase_noise", offset_limits: [-80] }, [{ offset: 5 }]).offset_limits).toBeUndefined();
    expect(withRows({ id: "phase_noise" }, [{ offset: 5 }, { offset: 50, limit: -90 }]).offset_limits).toEqual([null, -90]);
    expect(tableRows({ id: "phase_noise", offsets: [5, 50], offset_limits: [null, -90] })).toEqual([{ offset: 5 }, { offset: 50, limit: -90 }]);
    expect(nextRow({ id: "phase_noise", offsets: [2e3] })).toEqual({ offset: 2e4 });
    expect(nextRow({ id: "sem", segments: [{ start: 1, stop: 3, dbc: -30 }] })).toEqual({ start: 3, stop: 5, dbc: -30 });
    expect(nextRow({ id: "spurious", ranges: [{ start: 1, stop: 3, limit: -40 }] })).toEqual({ start: 1, stop: 3, limit: -40 });
  });
});

describe("the CSV of a spurious run", () => {
  it("names each spur with its range's settings and a range without spurs once", () => {
    const csv = spurCsv(
      {
        passed: false,
        unit: "dBm",
        carrier: 100e6,
        found: 1,
        warnings: ["range 2: input overload, the ADC clipped"],
        ranges: [
          { start: 1e6, stop: 2e6, limit: -40, rbw: 1e3, passed: false, found: 1, sweeps: 1 },
          { start: 3e6, stop: 4e6, limit: -60, passed: null, found: 0, sweeps: 1 },
        ],
        spurs: [{ x: 1.5e6, level: -30, limit: -40, margin: -10, range: 1, harmonic: 2 }],
      },
      "sim",
      "2026-01-02T03:04:05Z",
    );
    expect(csv.split("\n")).toEqual([
      "# device=sim",
      "# time=2026-01-02T03:04:05Z",
      "# unit=dBm",
      "# verdict=FAIL",
      "# warning=range 2: input overload, the ADC clipped",
      "range,start_Hz,stop_Hz,limit,rbw_Hz,attenuation_dB,ref_level,verdict,spur_Hz,level,margin_dB,harmonic",
      "1,1000000,2000000,-40,1000,,,FAIL,1500000,-30,-10,2",
      "2,3000000,4000000,-60,,,,no verdict,,,,",
      "",
    ]);
  });
});
