import { describe, expect, it } from "vitest";
import { failingOf, limitLevel, lineUnit, addLimitPoint, limitSummary, limitTooltip, newLimit, nextLimitId, nextRippleId, rippleSummary, rippleTooltip, sampleLimitLine, limitPieces, worstLimits, referLimit, windowEdges } from "./limits";
import type { LimitSetting, RippleBandSetting, RippleTableSetting } from "./measure";
import type { SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";

function limit(over: Partial<LimitSetting> = {}): LimitSetting {
  return { id: "L1", kind: "upper", points: [{ x: 1e6, y: -40 }, { x: 2e6, y: -20 }], interp: "lin", unit: "dBm", ...over };
}

describe("limit lines", () => {
  it("names the next line after the highest number in use", () => {
    expect(nextLimitId([])).toBe("L1");
    expect(nextLimitId([limit(), { ...limit(), id: "L3" }])).toBe("L4");
    expect(nextLimitId([{ ...limit(), id: "span" }])).toBe("L1");
  });
  it("makes a new upper line at 0 across the window", () => {
    expect(limitLevel([-80, Number.NaN, -43.2, -71], "dBm")).toBe(-40);
    expect(limitLevel([-40], "dBm")).toBe(-30);
    expect(limitLevel([-3], "dBm", 0)).toBe(-5); // the reference level is the plot's upper edge
    expect(limitLevel([0.1, 0.3], "V")).toBe(0.3);
    expect(limitLevel([], "dBm")).toBe(0);
    expect(newLimit([limit()], 9e6, 1e7, "dBm")).toEqual({ id: "L2", kind: "upper", interp: "lin", unit: "dBm", points: [{ x: 9e6, y: 0 }, { x: 1e7, y: 0 }] });
  });
  it("summarises a line by kind, trace, unit and point count", () => {
    expect(limitSummary(limit())).toBe("Upper · T1 · dBm · 2 points");
    expect(limitSummary(limit({ kind: "lower", trace_no: 3, points: [{ x: 0, y: 0 }, { x: 1, y: 0 }, { x: 2, y: 0 }] }))).toBe("Lower · T3 · dBm · 3 points");
    expect(limitSummary(limit({ relative: true, reference: "ref_level" }))).toBe("Upper · T1 · dBm · 2 points · rel. ref level");
    expect(limitSummary(limit({ relative: true, reference: "M2" }))).toBe("Upper · T1 · dBm · 2 points · rel. M2");
  });
  it("samples a linear line at the frame x and stops at its range", () => {
    expect(sampleLimitLine(limit(), [1, 1.5, 2, 2.5], "MHz")).toEqual([-40, -30, -20, NaN]);
  });
  it("samples a log line in the log of x and refuses x at or below 0", () => {
    const log = limit({ points: [{ x: 1e6, y: -40 }, { x: 1e7, y: -20 }], interp: "log" });
    expect(sampleLimitLine(log, [1, 10], "MHz")).toEqual([-40, -20]);
    expect(sampleLimitLine(log, [1e5, 10], "MHz")).toEqual([NaN, -20]); // outside the line's range
    expect(sampleLimitLine(limit({ points: [{ x: 0, y: -40 }, { x: 1e7, y: -20 }], interp: "log" }), [1], "MHz")).toEqual([NaN]); // a log line cannot start at 0
  });
  it("moves a relative line with its reference", () => {
    const line = limit({ points: [{ x: 0, y: 0 }, { x: 1e6, y: 0 }], relative: true, reference: "M1" });
    expect(sampleLimitLine(line, [1, 2, 0.5], "MHz", 1e6, -10)).toEqual([-10, -10, NaN]);
  });
  it("takes the readout corner's worst margin from the evaluated lines", () => {
    expect(worstLimits(null)).toEqual([]);
    const report = {
      passed: false,
      lines: [
        { id: "L1", name: "", reason: "the line's unit is not the trace's unit" },
        { id: "L2", name: "", reason: "", passed: true, worst_margin: -3, worst_x: 1e6, ranges: [], unit: "dBm" },
        { id: "L3", name: "", reason: "", passed: false, worst_margin: -10, worst_x: 2e6, ranges: [[2e6, 2e6] as [number, number]], unit: "dBm" },
      ],
    };
    expect(worstLimits(report)).toEqual([{ passed: false, worst: -10, unit: "dB" }]);
    expect(worstLimits({ passed: true, lines: [{ id: "L1", name: "", reason: "skipped" }] })).toEqual([]);
    // Margins of different units are not compared.
    const swr = { id: "L4", name: "", reason: "", passed: true, worst_margin: 0.5, worst_x: 0, ranges: [], unit: "" };
    expect(worstLimits({ passed: false, lines: [report.lines[2], swr] })).toEqual([{ passed: false, worst: -10, unit: "dB" }, { passed: true, worst: 0.5, unit: "" }]);
    // An SWR of +∞ against an upper line.
    expect(worstLimits({ passed: false, lines: [{ id: "L1", name: "", reason: "", passed: false, worst_margin: "-inf", worst_x: 0, ranges: [], unit: "" }] })).toEqual([{ passed: false, worst: -Infinity, unit: "" }]);
  });
  it("names the failing lines in the badge's tooltip", () => {
    expect(limitTooltip({ passed: true, lines: [] })).toBe("limit lines pass");
    expect(limitTooltip({ passed: false, lines: [{ id: "L1", name: "", reason: "", passed: false, worst_margin: -10, worst_x: 0, ranges: [], unit: "dBm" }] })).toBe("L1 fails −10.00 dB");
    expect(limitTooltip({ passed: false, lines: [{ id: "L2", name: "mask", reason: "", passed: false, worst_x: 0, ranges: [], unit: "" }] })).toBe("mask fails");
    expect(limitTooltip({ passed: false, lines: [{ id: "L3", name: "", reason: "", passed: false, worst_margin: "-inf", worst_x: 0, ranges: [], unit: "" }] })).toBe("L3 fails −∞");
  });
  it("says what a line is relative to", () => {
    expect(limitSummary(limit({ relative: true }))).toContain("rel. ");
    expect(limitSummary(limit({ kind: "lower", trace_no: 3, relative: true, reference: "ref_level" }))).toBe("Lower · T3 · dBm · 2 points · rel. ref level");
  });
});

// One complex point at 1 GHz, Γ = 0.5·j: −6.02 dB, 90°, SWR 3, Z = 30 + j40 Ω, delay 1 ns.

function band(): RippleBandSetting {
  return { f1: 1e9, f2: 2e9, max: 0.5 };
}

// On trace 1 in log mag with one band.
function rippleTable(over: Partial<RippleTableSetting> = {}): RippleTableSetting {
  return { id: "R1", trace_no: 1, bands: [band()], ...over };
}

describe("ripple tables", () => {
  it("names the next ripple table after the highest number in use", () => {
    expect(nextRippleId([])).toBe("R1");
    expect(nextRippleId([rippleTable(), { ...rippleTable(), id: "R3" }])).toBe("R4");
    expect(nextRippleId([{ ...rippleTable(), id: "band" }])).toBe("R1");
  });
  it("summarises a table by trace, format and band count", () => {
    expect(rippleSummary(rippleTable())).toBe("T1 · Log mag · 1 band");
    expect(rippleSummary(rippleTable({ trace_no: 3, format: "phase", bands: [band(), band()] }))).toBe("T3 · Phase · 2 bands");
  });
  it("names the failing bands in the badge's tooltip", () => {
    expect(rippleTooltip({ passed: true, tables: [] })).toBe("ripple bands pass");
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R1", name: "", reason: "", passed: false, unit: "dB", bands: [{ ...band(), passed: false, reason: "", measured: 0.7 }] }],
      }),
    ).toBe("band 1 of R1 fails 0.70 dB");
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R2", name: "mask", reason: "", bands: [{ ...band(), passed: false, reason: "the band holds no points" }] }],
      }),
    ).toBe("band 1 of mask fails");
    // A band holding an SWR of +∞ measures an infinite ripple.
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R3", name: "", reason: "", passed: false, unit: "", bands: [{ ...band(), passed: false, reason: "", measured: "inf" }] }],
      }),
    ).toBe("band 1 of R3 fails ∞");
  });
});

describe("a skipped limit line", () => {
  it("is neither pass nor fail and says why", () => {
    const report = { lines: [{ id: "L1", name: "", reason: "the line's unit is not the trace's unit" }] };
    expect(limitTooltip(report)).toBe("L1 not evaluated: the line's unit is not the trace's unit");
  });
});

describe("limitPieces", () => {
  const line = { id: "l1", name: "", kind: "upper", unit: "dBm", points: [{ x: 1e6, y: -40 }, { x: 2e6, y: -20 }, { x: 3e6, y: -20 }] } as LimitSetting;
  const entry = { id: "l1", name: "", reason: "", passed: false, segments: [{ state: "close" as const, margin: 2 }, { state: "fail" as const, margin: -1 }] };

  it("has one piece per pair of points, moved with a relative line", () => {
    expect(limitPieces(line, entry, "MHz", 1e6)).toEqual([{ from: 2, to: 3, state: "close" }, { from: 3, to: 4, state: "fail" }]);
  });

  it("is open without a verdict", () => {
    expect(limitPieces(line, undefined, "MHz").map((piece) => piece.state)).toEqual([null, null]);
    expect(limitPieces(line, { id: "l1", name: "", reason: "no point in range" }, "MHz").map((piece) => piece.state)).toEqual([null, null]);
  });
});

describe("failingOf", () => {
  const entry = { id: "L1", name: "", passed: false, ranges: [[1e6, 2e6]] as [number, number][], worst_x: 1.5e6, reason: "" };

  it("gives a failing line's ranges and worst x in the plot's unit, and nothing for a passing one", () => {
    expect(failingOf(entry, "MHz")).toEqual({ ranges: [[1, 2]], worst: 1.5 });
    expect(failingOf({ ...entry, passed: true }, "MHz")).toBeUndefined();
  });
});

describe("addLimitPoint", () => {
  it("adds a tenth of the window further, not beyond its end", () => {
    expect(addLimitPoint([{ x: 0, y: 1 }, { x: 95, y: 2 }], 0, 100).at(-1)).toEqual({ x: 100, y: 2 });
    expect(addLimitPoint([{ x: 0, y: 1 }, { x: 50, y: 2 }], 0, 100).at(-1)).toEqual({ x: 60, y: 2 });
  });

  it("splits the last segment of a line that reaches the window's end", () => {
    expect(addLimitPoint([{ x: 0, y: -60 }, { x: 100, y: -40 }], 0, 100)).toEqual([{ x: 0, y: -60 }, { x: 50, y: -50 }, { x: 100, y: -40 }]);
  });
});

describe("limit line sampling and verdict texts", () => {
  it("takes a line's unit from its reference and the trace, and starts its values anew", () => {
    const line = limit({ points: [{ x: 1, y: -50 }, { x: 2, y: -40 }], unit: "dBm" });
    const real = { unit: "dBm", complex: false, values: new Float32Array([-63]) };
    const relative = { ...line, ...referLimit(line, { reference: "ref_level" }, real) };
    expect(relative).toMatchObject({ relative: true, reference: "ref_level", unit: "dB", points: [{ x: 1, y: 0 }, { x: 2, y: 0 }] });
    const offset = { ...relative, points: [{ x: 1, y: -10 }, { x: 2, y: -10 }] };
    expect(referLimit(offset, { reference: "M1" }, real)).toEqual({ relative: true, reference: "M1", unit: "dB" });
    expect(referLimit(offset, { reference: "" }, real)).toMatchObject({ relative: undefined, reference: undefined, unit: "dBm", points: [{ x: 1, y: -60 }, { x: 2, y: -60 }] });
    const complex = { unit: "", complex: true, values: new Float32Array([0, 1]) };
    expect(referLimit(line, { format: "swr" }, complex)).toEqual({ format: "swr", unit: "" });
    expect(referLimit(offset, { reference: "" }, complex)).toMatchObject({ unit: "dB", points: [{ x: 1, y: 0 }, { x: 2, y: 0 }] });
    // Without a frame the format tells the unit; else it stays.
    expect(referLimit(line, { trace_no: 2 }, undefined)).toEqual({ trace_no: 2, unit: "dBm" });
    const reflection = { ...line, unit: "dB" };
    expect(referLimit(reflection, { format: "phase" }, undefined)).toEqual({ format: "phase", unit: "°" });
    expect(referLimit({ ...reflection, format: "phase", relative: true }, { reference: "" }, undefined)).toMatchObject({ unit: "°" });
  });
  it("follows the middle segments, linearly or on a log axis, shifted", () => {
    const line = limit({ points: [{ x: 1, y: 0 }, { x: 10, y: 10 }, { x: 100, y: 30 }, { x: 1000, y: 0 }] });
    expect(sampleLimitLine(line, [0, 1, 5.5, 10, 55, 100, 550, 1000, 1001], "Hz")).toEqual([NaN, 0, 5, 10, 20, 30, 15, 0, NaN]);
    const log = sampleLimitLine({ ...line, interp: "log" }, [Math.sqrt(10), Math.sqrt(1000)], "Hz");
    expect(log[0]).toBeCloseTo(5);
    expect(log[1]).toBeCloseTo(20);
    expect(sampleLimitLine(line, [105.5], "Hz", 100, 3)).toEqual([8]);
    expect(sampleLimitLine(limit({ points: [{ x: 5, y: 1 }, { x: 5, y: 2 }] }), [5], "Hz", 0, 1)).toEqual([2]);
    expect(sampleLimitLine({ ...limit({ points: [{ x: 0, y: 1 }, { x: 5, y: 2 }] }), interp: "log" }, [2], "Hz")).toEqual([NaN]);
  });
  it("takes the smallest evaluated margin", () => {
    const line = (worst_margin: number | string | undefined, unit?: string) => ({ id: "L", name: "", reason: "", passed: false, worst_margin, unit, ranges: [] });
    expect(worstLimits(null)).toEqual([]);
    expect(worstLimits(undefined)).toEqual([]);
    expect(worstLimits({ passed: false, lines: [line("nan"), line(undefined)] })).toEqual([]);
    expect(worstLimits({ passed: false, lines: [line(2, "dB"), line("-inf", "dBm"), line(-5)] })).toEqual([{ passed: false, worst: -Infinity, unit: "dB" }, { passed: false, worst: -5, unit: "" }]);
    expect(worstLimits({ passed: true, lines: [line(2), line(3, "V")] })).toEqual([{ passed: false, worst: 2, unit: "" }, { passed: false, worst: 3, unit: "V" }]);
  });
  it("words failing lines and bands with what they measured", () => {
    const line = { id: "L1", name: "", reason: "", passed: false, worst_margin: "nan", ranges: [] };
    expect(limitTooltip({ passed: false, lines: [line, { ...line, id: "L2", name: "mask", worst_margin: -1, unit: "dB" }] })).toBe("L1 fails; mask fails −1.00 dB");
    expect(limitTooltip({ lines: [{ ...line, passed: undefined, reason: "no points" }] })).toBe("L1 not evaluated: no points");
    const band = (measured: number | string | undefined) => ({ f1: 0, f2: 1, max: 1, passed: false, reason: "", measured });
    const table = { id: "R1", name: "", reason: "", passed: false, unit: "dB", bands: [band(1.234), band("inf"), band("-inf"), band("nan"), band(undefined)] };
    expect(rippleTooltip({ passed: false, tables: [table] })).toBe(
      "band 1 of R1 fails 1.23 dB; band 2 of R1 fails ∞ dB; band 3 of R1 fails −∞ dB; band 4 of R1 fails — dB; band 5 of R1 fails",
    );
    expect(rippleTooltip({ passed: false, tables: [{ ...table, name: "flat", unit: "", bands: [band(2)] }] })).toBe("band 1 of flat fails 2.00");
    expect(rippleTooltip({ passed: true, tables: [{ ...table, bands: [{ ...band(1), passed: true }] }] })).toBe("ripple bands pass");
  });
});

describe("windowEdges", () => {
  const schema = { parameters: [{ id: "a", tag: "spectrum.start" }, { id: "b", tag: "spectrum.stop" }] } as unknown as SchemaJson;
  const frame = { header: { x: { points: [5, 9] } } } as unknown as DecodedFrame;

  it("takes the frame's axis before the schema's window", () => {
    expect(windowEdges(schema, { a: 1, b: 2 }, frame)).toEqual([5, 9]);
    expect(windowEdges(schema, { a: 1, b: 2 }, null)).toEqual([1, 2]);
  });
});

describe("the unit of a new limit line", () => {
  it("is known before the first frame", () => {
    expect(lineUnit(undefined, true, undefined)).toBe("dB");
    expect(lineUnit(undefined, false, "dBµV")).toBe("dBµV");
    expect(lineUnit(undefined, false, undefined)).toBe("dBm");
    expect(lineUnit({ unit: "", complex: true }, false, "dBm")).toBe("dB");
    expect(lineUnit({ unit: "dBmV", complex: false }, true, "dBm")).toBe("dBmV");
  });
});
