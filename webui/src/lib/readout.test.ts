import type { CornerForm } from "./vna";
import { describe, expect, it } from "vitest";
import { addMarker } from "./markers";
import { calibrationText, cornerRows, measureSegments, frameX, plotLevel, plotX, provenanceLine, readoutChannelIndex } from "./readout";
import { measureOfFrame, newTransducer, sameAxis, type MeasureHeader, type PointFormats, type Readout, type TraceEntry, type TraceSetting } from "./measure";
import type { SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";
import { emissionText, type Emission } from "./run";

function frame(extra: Record<string, unknown> = {}): DecodedFrame {
  return {
    header: {
      device: "d1",
      stream: "spectrum",
      sequence: 7,
      settings_sequence: 1,
      time_start: "2026-12-13T10:00:00.000000Z",
      time: "2026-12-13T10:00:01.000000Z",
      device_sweep_count: null,
      x: { start: 0, stop: 1, count: 2, unit: "Hz" },
      y: null,
      channels: [],
      provenance: {},
      info: {},
      complete: true,
      gap: false,
      uncalibrated: false,
      overload: false,
      ...extra,
    },
    channels: [],
  } as DecodedFrame;
}

/** The defaults under a patch. */
function entry(patch: Partial<TraceEntry>): TraceEntry {
  return { id: 1, source: "t", mode: "average", average_count: 10, count: 1, sweeps: 1, ...patch };
}

function header(patch: Partial<MeasureHeader>): MeasureHeader {
  return { traces: [entry({})], markers: [], ...patch };
}

describe("measure header texts", () => {
  it("numbers the layer-2 state per trace", () => {
    expect(measureSegments(null)).toEqual([]);
    expect(measureSegments(header({ traces: [entry({ mode: "clear_write" })] }))).toEqual([]);
    expect(measureSegments(header({ traces: [entry({ count: 7, sweeps: 7 })] }))).toEqual(["T1 average 7/10"]);
    expect(measureSegments(header({ traces: [entry({ count: 30, sweeps: 30 })] }))).toEqual(["T1 average 10/10"]);
    expect(measureSegments(header({ traces: [entry({ count: 7, sweeps: 9 })] }))).toEqual(["T1 average 7/10, 2 sweeps missed"]);
    expect(measureSegments(header({ traces: [entry({ mode: "max_hold", count: 12, sweeps: 14 })] }))).toEqual(["T1 max hold 12 of 14 sweeps"]);
    expect(
      measureSegments(
        header({ traces: [entry({ mode: "min_hold", count: 3, sweeps: 3 }), entry({ id: 2, source: "u", mode: "view", count: 5, sweeps: 5 })], device_trace_mode: "max_hold" }),
      ),
    ).toEqual(["T1 min hold 3 sweeps", "T2 view", "on device max hold"]);
  });
  it("names the transducer chain and its warnings after the traces", () => {
    expect(
      measureSegments(header({ traces: [], transducers: { factors: [{ name: "cable", kind: "loss" }, { name: "horn", kind: "antenna" }], warnings: ["points outside the transducer tables have no value"] } })),
    ).toEqual(["transducers cable, horn", "points outside the transducer tables have no value"]);
  });
  it("adds a factor as a 0 dB loss across the window under the lowest free name, above 0 Hz", () => {
    expect(newTransducer([{ name: "T1", kind: "loss", points: [] }], 0, 3e9)).toEqual({ name: "T2", enabled: true, kind: "loss", points: [[1, 0], [3e9, 0]] });
  });
  it("builds the provenance line from the sweep, the layer-2 state and the calibration", () => {
    const schema: SchemaJson = { parameters: [{ id: "calibration.active", tag: "vna.calibration", type: "text" }] } as SchemaJson;
    const line = provenanceLine(
      frame({ device_sweep_count: 42, provenance: { "calibration.active": "SOLT" }, measure: header({ traces: [entry({ mode: "max_hold", count: 2, sweeps: 2 })] }) }),
      schema,
    );
    expect(line).toMatch(/^\d\d:\d\d:\d\d · sweep 42 · T1 max hold 2 sweeps · calibration SOLT$/);
    expect(provenanceLine(frame({ uncalibrated: true }), {} as SchemaJson)).toMatch(/· sweep 7 · uncalibrated$/);
  });
  it("names a transducer that is on by its selected factor", () => {
    const schema = {
      parameters: [
        { id: "correction.transducer[1].state", tag: "correction.transducer", type: "boolean" },
        { id: "correction.transducer[1].select", tag: "correction.transducer", type: "choice", choices: [{ id: "a", label: "HL223" }] },
      ],
    } as SchemaJson;
    expect(calibrationText(frame({ provenance: { "correction.transducer[1].state": true, "correction.transducer[1].select": "a" } }), schema)).toEqual(["transducer HL223"]);
    expect(calibrationText(frame({ provenance: { "correction.transducer[1].state": false } }), schema)).toEqual([]);
  });
  it("puts markers on the plot's scaled axis, complex values at their magnitude in dB", () => {
    expect(plotX(100e6, "MHz")).toBe(100);
    expect(plotX(5, "s")).toBe(5);
    expect(plotLevel(-40)).toBe(-40);
    expect(plotLevel({ re: 0.1, im: 0 })).toBeCloseTo(-20);
    expect(plotLevel(undefined)).toBeNull();
  });
  it("formats the readout corner lines: level, complex value, delta, active and not found", () => {
    const rows = cornerRows(
      [
        { id: "M1", channel: "t", found: true, unit: "dBm", x: 870.2e6, y: -24.04, warnings: [] },
        { id: "M2", channel: "t", found: true, unit: "dBm", x: 97.5e6, y: -112, dx: -2.5e6, dy: -71.96, warnings: ["point spacing above RBW / 2"] },
        { id: "M3", channel: "s21", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats: server_formats, warnings: [] },
        { id: "M4", channel: "t", found: false, unit: "dBm", warnings: ["out of window"] },
        { id: "M5", channel: "t", found: false, unit: "dBm", warnings: [] },
      ],
      "Hz",
      "M2",
      1e5,
    );
    expect(rows[0]).toMatchObject({ id: "M1", active: false, found: true, x: "870.2", xu: "MHz", y: "−24.0", yu: "dBm", delta: "", note: "" });
    expect(rows[1]).toMatchObject({ id: "M2", active: true, x: "97.5", xu: "MHz", y: "−112.0" });
    expect(rows[1].delta).toBe("Δ −2.5 MHz / −71.96 dB");
    expect(rows[2]).toMatchObject({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(rows[3]).toMatchObject({ found: false, note: "not found — out of window" });
    expect(rows[4]).toMatchObject({ found: false, note: "not found" });
  });
  it("writes a delta of a unit without a power scale in that unit", () => {
    const delta = (unit: string): string => cornerRows([{ id: "M2", channel: "t", found: true, unit, x: 1, y: 6000, dx: 0, dy: 5000, dy_unit: unit === "Hz" || unit === "%" ? unit : "dB", warnings: [] }], "s", "", 1)[0].delta;
    expect(delta("Hz")).toMatch(/ 5.000 kHz$/);
    expect(delta("Hz")).not.toContain("dB");
    for (const unit of ["dBm", "W", "V"]) {
      expect(delta(unit)).toMatch(/ dB$/);
    }
  });
  it("shows interpolated marker positions in the prefix unit, not raw Hz", () => {
    const rows = cornerRows([{ id: "M2", channel: "t", found: true, unit: "dBm", x: 100678300, y: -50, dx: -3260650, dy: -1, warnings: [] }],
      "Hz",
      "",
      1e4,
    );
    expect(rows[0]).toMatchObject({ x: "100.68", xu: "MHz" });
    expect(rows[0].delta).toBe("Δ −3.26 MHz / −1.00 dB");
  });
  it("formats the corner's x in the frame's unit: seconds keep their SI form", () => {
    const rows = cornerRows([{ id: "M1", channel: "t", found: true, unit: "dBm", x: 0.012, y: -30, warnings: [] }], "s", "", 1e-3);
    expect(rows[0]).toMatchObject({ x: "12", xu: "ms" });
  });
  it("carries a noise marker's density and a found marker's warnings", () => {
    const rows = cornerRows([{ id: "M1", channel: "t", found: true, unit: "dBm", x: 100e6, y: -163.7, noise: -163.7, noise_unit: "dBm/Hz", warnings: ["ENBW correction"] }],
      "Hz",
      "M1",
      1e4,
    );
    expect(rows[0]).toMatchObject({ extra: "−163.7 dBm/Hz", warn: "ENBW correction", note: "" });
  });
});

describe("markers and frames", () => {
  it("inherits the active marker's trace number and channel in a relative addition", () => {
    const markers = [{ id: "M1", kind: "peak" as const, trace_no: 3, channel: "trace[2]" }];
    expect(addMarker(markers, "next_peak", undefined, "M1")[1]).toEqual({ id: "M2", kind: "next_peak", trace_no: 3, channel: "trace[2]", of: "M1" });
    expect(addMarker(markers, "ndb", 6, "M1")[1]).toEqual({ id: "M2", kind: "ndb", trace_no: 3, channel: "trace[2]", of: "M1", db: 6 });
    // An absolute addition sits on the stream's default trace.
    expect(addMarker(markers, "peak")[1]).toEqual({ id: "M2", kind: "peak" });
  });
  it("resolves a readout to its frame channel: the setting's channel, its trace's, or its source's first", () => {
    const traces: TraceSetting[] = [
      { id: 1, source: "t1", mode: "max_hold", count: 10 },
      { id: 2, source: "t2", mode: "average", count: 10 },
      { id: 3, source: "u", mode: "blank", count: 10 },
    ];
    const headerWith = (ids: number[]) => header({ traces: ids.map((id) => entry({ id, source: `t${id}` })) });
    const channelIds = ["t1", "t2", "u"];
    // A blank trace reads the first channel with its source.
    expect(readoutChannelIndex({ id: "M1", channel: "t1", found: true, unit: "dBm", warnings: [] }, { id: "M1", kind: "peak", trace_no: 1 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(0);
    expect(readoutChannelIndex({ id: "M2", channel: "t2", found: true, unit: "dBm", warnings: [] }, { id: "M2", kind: "peak", trace_no: 2 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(1);
    expect(readoutChannelIndex({ id: "M3", channel: "u", found: true, unit: "dBm", warnings: [] }, { id: "M3", kind: "peak", trace_no: 3 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(2);
    // A channel setting wins over the trace, and a memory marker resolves to none.
    expect(readoutChannelIndex({ id: "M4", channel: "u", found: true, unit: "dBm", warnings: [] }, { id: "M4", kind: "peak", trace_no: 1, channel: "u" }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(2);
    expect(readoutChannelIndex({ id: "M5", channel: "t1", found: true, unit: "dBm", warnings: [] }, { id: "M5", kind: "peak", memory: 1 }, channelIds, headerWith([1, 2]), traces, "t1")).toBeNull();
  });
  it("matches x axes the way the trace math does: the unit and the points form", () => {
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 1, count: 2, unit: "Hz" })).toBe(true);
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 2, count: 2, unit: "Hz" })).toBe(false);
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 1, count: 2, unit: "s" })).toBe(false);
    expect(sameAxis({ points: [1, 2], unit: "Hz" }, { points: [1, 2], unit: "Hz" })).toBe(true);
    expect(sameAxis({ points: [1, 2], unit: "Hz" }, { points: [1, 3], unit: "Hz" })).toBe(false);
    expect(sameAxis({ points: [], unit: "Hz" }, { start: 0, stop: 1, count: 0, unit: "Hz" })).toBe(false); // a grid never equals a points axis
  });
  it("names each shown memory with its time in the provenance line", () => {
    const line = provenanceLine(frame(), {} as SchemaJson, [{ name: "S11 mem", frame: frame({ time: "2026-12-13T12:03:44.000000Z" }) }]);
    expect(line).toMatch(/· S11 mem · \d\d:\d\d:\d\d/); // the clock is the local time of the stored frame's UTC
    expect(provenanceLine(frame(), {} as SchemaJson)).not.toContain("mem");
  });
});

describe("measure header", () => {
  it("carries a frame's measurement and per-trace math reasons", () => {
    const measurement = { id: "channel_power", label: "Channel power", value: -20, unit: "dBm", warnings: [], rows: [], art: {} };
    const parsed = measureOfFrame(frame({ measure: header({ measurement, traces: [entry({ math_reason: "the math names its own trace" })] }) }));
    expect(parsed?.measurement).toEqual(measurement);
    expect(parsed?.traces[0].math_reason).toBe("the math names its own trace");
  });
});

const server_formats: PointFormats = {
  logmag: -6.0206,
  mag: 0.5,
  phase: 90,
  unwrap: 90,
  re: 0,
  im: 0.5,
  swr: 3,
  rl: 6.0206,
  z_r: 30,
  z_x: 40,
  z_mag: 50,
  g: 0.012,
  b: -0.016,
  y_mag: 0.02,
  delay: 1e-9,
};

// 1–2 GHz with a 0.5 limit.

describe("S-parameter formats", () => {
  function row(format: CornerForm | undefined, over: Partial<PointFormats> = {}): { y: string; yu: string } {
    const rows = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats: { ...server_formats, ...over }, warnings: [] }],
      "Hz",
      "",
      1e4,
      format,
    );
    return { y: rows[0].y, yu: rows[0].yu };
  }
  it("shows the complex marker in the tile's format", () => {
    expect(row(undefined)).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("logmag")).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("magphase")).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("phase")).toEqual({ y: "90.0", yu: "°" });
    expect(row("vswr")).toEqual({ y: "3.00", yu: "" });
    expect(row("returnloss")).toEqual({ y: "6.02", yu: "dB" });
    expect(row("delay")).toEqual({ y: "1", yu: "ns" });
    expect(row("smith")).toEqual({ y: "30.00 + j40.00", yu: "Ω" });
    expect(row("polar")).toEqual({ y: "0.5000", yu: "∠ 90.0°" });
  });
  it("shows the infinities and NaN as symbols and a dash", () => {
    expect(row("smith", { z_r: "inf", z_x: "inf" })).toEqual({ y: "∞", yu: "Ω" });
    expect(row("vswr", { swr: "inf" })).toEqual({ y: "∞", yu: "" });
    expect(row("delay", { delay: "nan" })).toEqual({ y: "—", yu: "" });
    expect(row(undefined, { logmag: "-inf" })).toEqual({ y: "−∞", yu: "dB ∠ 90.0°" });
  });
  it("shows a dash for a complex marker whose frame carries no formats", () => {
    // The browser computes no format: without the server's `formats` the corner shows a dash.
    const bare = (format: CornerForm | undefined): { y: string; yu: string } => {
      const rows = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, warnings: [] }], "Hz", "", 1e4, format);
      return { y: rows[0].y, yu: rows[0].yu };
    };
    expect(bare("smith")).toEqual({ y: "—", yu: "" });
    expect(bare("vswr")).toEqual({ y: "—", yu: "" });
    expect(bare("returnloss")).toEqual({ y: "—", yu: "" });
    expect(bare("phase")).toEqual({ y: "—", yu: "" });
    expect(bare("delay")).toEqual({ y: "—", yu: "" });
    expect(bare(undefined)).toEqual({ y: "—", yu: "" });
  });
});

describe("the Smith chart's marker readouts", () => {
  const formats = { z_r: 30, z_x: 40, z_mag: 50, g: 0.012, b: -0.016, y_mag: 0.02 } as unknown as PointFormats;
  const corner = (format: CornerForm) => {
    const [line] = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats, warnings: [] }], "Hz", "", 1e4, format);
    return `${line.y} ${line.yu}`;
  };

  it("reads |Z|, the admittance and |Y| from the server's formats", () => {
    expect(corner("smith_z_mag")).toBe("50.00 Ω |Z|");
    expect(corner("smith_y")).toBe("12.00 − j16.00 mS");
    expect(corner("smith_y_mag")).toBe("20.00 mS |Y|");
    expect(corner("smith_series")).toBe("30.00 Ω + 6.366 nH"); // 40 / 2π·1 GHz
    expect(corner("smith_parallel")).toBe("83.33 Ω ∥ 9.947 nH"); // 1 / (2π·1 GHz · 16 mS)
    Object.assign(formats, { z_x: -40, b: 0.016 });
    expect(corner("smith_series")).toBe("30.00 Ω + 3.979 pF");
    expect(corner("smith_parallel")).toBe("83.33 Ω ∥ 2.546 pF");
  });
});

describe("frame texts", () => {
  it("scales x to the plot and back, and reads a complex level in dB", () => {
    expect(plotX(2e6, "MHz")).toBe(2);
    expect(frameX(2, "MHz")).toBe(2e6);
    expect(frameX(2, "s")).toBe(2);
    expect(plotLevel(undefined)).toBeNull();
    expect(plotLevel(-3)).toBe(-3);
    expect(plotLevel({ re: 3, im: 4 })).toBeCloseTo(13.979, 3);
  });
  it("names the transducers that are on, with their chosen factor", () => {
    const schema: SchemaJson = {
      parameters: [
        { id: "cal", tag: "vna.calibration" },
        { id: "a.state", tag: "correction.transducer", type: "boolean" },
        { id: "a.select", tag: "correction.transducer", type: "choice", choices: [{ id: "h", label: "Horn", tag_value: "" }] },
        { id: "b.state", tag: "correction.transducer", type: "boolean" },
      ],
    };
    const texts = (provenance: Record<string, unknown>) => calibrationText(frame({ provenance }), schema);
    expect(texts({})).toEqual([]);
    expect(texts({ cal: "SOL 1.5", "a.state": true, "a.select": "h", "b.state": true })).toEqual(["calibration SOL 1.5", "transducer Horn", "transducer on"]);
    expect(texts({ "a.state": true, "a.select": "other" })).toEqual(["transducer other"]);
    expect(texts({ "a.state": false })).toEqual([]);
  });
  it("shows the bin bandwidth of a computed spectrum and the clock of a stored memory", () => {
    const line = provenanceLine(frame({ provenance: { "fft.rbw": 1000 }, time: "x" }), {}, [{ name: "T1 mem", frame: frame({ time: "x" }) }]);
    expect(line).toBe("sweep 7 · RBW 1 kHz · T1 mem");
  });
  it("tells axes apart by unit, form, points and grid", () => {
    const grid = { unit: "Hz", start: 0, stop: 1, count: 2 };
    expect(sameAxis(grid, { ...grid })).toBe(true);
    for (const other of [{ ...grid, unit: "s" }, { ...grid, start: 1 }, { ...grid, stop: 2 }, { ...grid, count: 3 }, { unit: "Hz", points: [0, 1] }]) {
      expect(sameAxis(grid, other), JSON.stringify(other)).toBe(false);
    }
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0, 1] })).toBe(true);
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0, 2] })).toBe(false);
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0] })).toBe(false);
    expect(sameAxis(undefined, undefined)).toBe(true);
    expect(sameAxis(grid, undefined)).toBe(false);
    expect(sameAxis(undefined, grid)).toBe(false);
  });
  it("counts which channel a marker reads", () => {
    const found = { id: "M1", found: true, warnings: [], unit: "dBm" };
    const index = (setting: object | undefined, channels = ["a", "b"], header: MeasureHeader | null = null, traces: TraceSetting[] = []) =>
      readoutChannelIndex(found as never, setting as never, channels, header, traces, "b");
    expect(index(undefined)).toBe(1);
    expect(index({ memory: 0 })).toBe(1);
    expect(index({ memory: 4 })).toBeNull();
    expect(index({ channel: "a" })).toBe(0);
    expect(index({ channel: "c" })).toBeNull();
    expect(index({ trace_no: 2 }, ["a", "b"], null, [{ id: 1, source: "b" } as TraceSetting, { id: 2, source: "a" } as TraceSetting])).toBe(0);
    expect(index({ trace_no: 2 }, ["a"], null, [])).toBeNull();
    expect(readoutChannelIndex({ ...found, found: false } as never, undefined, ["b"], null, [], "b")).toBeNull();
  });
  it("adds a segment per processing trace, then the device's average and the corrections", () => {
    const entries = [
      entry({ id: 1, mode: "average", count: 12, sweeps: 12, average_count: 10 }),
      entry({ id: 2, mode: "max_hold", count: 1, sweeps: 1 }),
      entry({ id: 3, mode: "min_hold", count: 3, sweeps: 5 }),
      entry({ id: 4, mode: "min_hold", count: 2, sweeps: 2 }),
      entry({ id: 5, mode: "clear_write" }),
    ];
    expect(measureSegments(header({ traces: entries, device_trace_mode: "max_hold", transducers: { factors: [{ name: "T1" } as never, { name: "T2" } as never], warnings: ["w"] }, deembed: { warnings: ["d"] } as never }))).toEqual([
      "T1 average 10/10", "T2 max hold 1 sweep", "T3 min hold 3 of 5 sweeps", "T4 min hold 2 sweeps", "on device max hold", "transducers T1, T2", "w", "d",
    ]);
    expect(measureSegments(null)).toEqual([]);
  });
});

it("says the level offset in the trace line", () => {
  expect(measureSegments({ traces: [], markers: [], level_offset: -20 })).toEqual(["level offset −20 dB"]);
  expect(measureSegments({ traces: [], markers: [] })).toEqual([]);
});

describe("cornerRows", () => {
  it("writes a linear level with its prefix, not to one decimal", () => {
    const rows = [
      { unit: "W", y: 1e-9 },
      { unit: "V", y: 2.2e-4 },
      { unit: "Hz", y: 5012 },
      { unit: "dBm", y: -30.04 },
    ].map((level, at) => ({ id: `M${at}`, found: true, x: 1e6, warnings: [], ...level }) as unknown as Readout);
    expect(cornerRows(rows, "Hz", "", 1000).map((row) => `${row.y} ${row.yu}`)).toEqual(["1.000 nW", "220.0 µV", "5.012 kHz", "−30.0 dBm"]);
  });

  it("writes an emission's level in the run's linear unit", () => {
    expect(emissionText({ x: 1e8, level: 2e-6, margin: 3, harmonic: 0 } as unknown as Emission, "W").level).toBe("2.000 µW");
  });
  it("names no L or C for a point without reactance", () => {
    const rows = [{ id: "M1", found: true, x: 1e9, y: [0, 0], unit: "", channel: "s11", warnings: [], formats: { z_r: 50, z_x: 0, g: 0.02, b: 0 } }] as never;
    expect(cornerRows(rows, "Hz", "", 0, "smith_series").map((row) => `${row.y}|${row.yu}`)).toEqual(["50.00|Ω"]);
    expect(cornerRows(rows, "Hz", "", 0, "smith_parallel").map((row) => `${row.y}|${row.yu}`)).toEqual(["50.00|Ω"]);
  });
});
