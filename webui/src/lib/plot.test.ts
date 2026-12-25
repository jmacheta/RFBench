import { describe, expect, it } from "vitest";
import { axisScale, failingPoints, axisValues, scaleFrequency, overlaySelection, defaultLevelAxis, drawFailing, tickTexts, frameToPlotData, isStale, levelAxis, plotProvenance, stableLevelAxis, type PlotData } from "./plot";
import type { DecodedFrame } from "./protocol";
import type { SchemaJson } from "./panel";

/**
 * Builds a decoded frame as the sim's spectrum frames carry it: one channel, a grid x axis.
 *
 * @param header the header fields that differ from the defaults below
 * @param channels the channels of the frame
 *
 * @return the decoded frame
 */
function frame(header: Partial<DecodedFrame["header"]> = {}, channels: DecodedFrame["channels"] = []): DecodedFrame {
  return {
    header: {
      device: "d1",
      stream: "spectrum",
      sequence: 1,
      settings_sequence: 1,
      time_start: "2026-12-10T00:00:00.000000Z",
      time: "2026-12-10T00:00:00.001000Z",
      device_sweep_count: 1,
      x: { start: 0, stop: 1, count: 3, unit: "s" },
      y: null,
      channels: [],
      provenance: {},
      info: {},
      complete: true,
      gap: false,
      uncalibrated: false,
      overload: false,
      ...header,
    },
    channels,
  };
}

const spectrumSchema: SchemaJson = {
  device_label: "Simulated analyzer (sim)",
  parameters: [
    { id: "sweep.start", label: "Start", unit: "Hz" },
    { id: "sweep.span", label: "Span", unit: "Hz" },
    { id: "rbw", label: "RBW", unit: "Hz" },
    { id: "detector", label: "Detector" },
  ],
  streams: [{ id: "spectrum", label: "Spectrum", kind: "trace", channels: ["trace[1]"] }],
};

describe("frameToPlotData", () => {
  it("takes the x values of a frame from its start, stop and count", () => {
    const data = frameToPlotData(frame({ x: { start: 0, stop: 2, count: 3, unit: "s" } }));
    expect(Array.from(data?.x ?? [])).toEqual([0, 1, 2]);
    expect(data?.xUnit).toBe("s");
    expect(data?.series).toEqual([]);
  });

  it("takes the x values of a frame from its points", () => {
    const data = frameToPlotData(frame({ x: { points: [0, 0.5, 1], unit: "s" } }));
    expect(Array.from(data?.x ?? [])).toEqual([0, 0.5, 1]);
  });

  it.each([
    ["999 Hz stays Hz", { start: 0, stop: 999, count: 2, unit: "Hz" }, "Hz", [0, 999]],
    ["1.5 kHz scales to kHz", { start: 0, stop: 1500, count: 2, unit: "Hz" }, "kHz", [0, 1.5]],
    ["433.92 MHz scales to MHz", { start: 0, stop: 433.92e6, count: 2, unit: "Hz" }, "MHz", [0, 433.92]],
    ["2.4 GHz scales to GHz", { start: 0, stop: 2.4e9, count: 2, unit: "Hz" }, "GHz", [0, 2.4]],
  ])("scales the Hz axis: %s", (_name, x, unit, values) => {
    const data = frameToPlotData(frame({ x }));
    expect(data?.xUnit).toBe(unit);
    expect(Array.from(data?.x ?? [])).toEqual(values);
  });

  it("turns a complex channel into its magnitude in dB", () => {
    const data = frameToPlotData(
      frame(
        { x: { start: 0, stop: 1, count: 2, unit: "s" } },
        [{ id: "rx[1]", unit: "", complex: true, values: new Float32Array([3, 4, 6, 8]) }],
      ),
    );
    // re 3, im 4 is a magnitude of 5, so 10 log10 25 dB; re 6, im 8 is a magnitude of 10, so 20 dB.
    expect(Array.from(data?.series[0]?.values ?? [])).toEqual([10 * Math.log10(25), 20]);
    expect(data?.series[0]?.unit).toBe("");
  });

  it("keeps one series per channel with its unit", () => {
    const data = frameToPlotData(
      frame(
        { x: { start: 88e6, stop: 108e6, count: 2, unit: "Hz" } },
        [
          { id: "trace[1]", unit: "dBm", complex: false, values: new Float32Array([-40, -35]) },
          { id: "trace[2]", unit: "dBm", complex: false, values: new Float32Array([-50, -45]) },
        ],
      ),
    );
    expect(data?.series.map((series) => series.id)).toEqual(["trace[1]", "trace[2]"]);
    expect(data?.series.map((series) => series.unit)).toEqual(["dBm", "dBm"]);
    expect(data?.xUnit).toBe("MHz");
  });

  it("does not plot a 2-D frame", () => {
    const data = frameToPlotData(
      frame({ x: { start: 0, stop: 1, count: 2, unit: "s" }, y: { start: 0, stop: 1, count: 2, unit: "" } }),
    );
    expect(data).toBeNull();
  });
});

describe("plotProvenance", () => {
  it("writes label value unit entries with the labels and units of the schema", () => {
    const line = plotProvenance({ "sweep.start": 88e6, "sweep.span": 20e6, rbw: 3000, detector: "peak" }, spectrumSchema);
    expect(line).toBe("Start 88 MHz, Span 20 MHz, RBW 3 kHz, Detector peak");
  });

  it("shows an id the schema does not hold as its id without a unit", () => {
    const line = plotProvenance({ unknown_id: 5 }, spectrumSchema);
    expect(line).toBe("unknown_id 5");
  });

  it("is empty for an empty provenance", () => {
    expect(plotProvenance({}, spectrumSchema)).toBe("");
  });
});

describe("isStale", () => {
  it.each([
    [5, 6, true],
    [6, 5, false],
    [5, 5, false],
  ])("frame sequence %i against last write %i is stale %s", (frameSequence, writeSequence, stale) => {
    expect(isStale(frameSequence, writeSequence)).toBe(stale);
  });
});

describe("levelAxis", () => {
  // A schema with both tags, and one that names its reference level differently: the values are found by tag, never by id.
  const tagged: SchemaJson = {
    device_label: "An analyzer",
    parameters: [
      { id: "ref_level", label: "Reference level", unit: "dBm", tag: "spectrum.ref_level" },
      { id: "display.range", label: "Display range", unit: "dB", tag: "spectrum.display_range" },
    ],
  };
  const odd_id: SchemaJson = {
    device_label: "An analyzer",
    parameters: [{ id: "level", unit: "dBm", tag: "spectrum.ref_level" }, { id: "display.range", unit: "dB", tag: "spectrum.display_range" }],
  };
  const no_range: SchemaJson = {
    device_label: "A device without the tag",
    parameters: [{ id: "ref_level", unit: "dBm", tag: "spectrum.ref_level" }],
  };

  it("spans ref_level minus display_range up to ref_level", () => {
    expect(levelAxis({ ref_level: -30, "display.range": 100 }, tagged)).toEqual({ min: -130, max: -30 });
  });

  it("finds the values by tag, never by id", () => {
    expect(levelAxis({ level: -20, "display.range": 80 }, odd_id)).toEqual({ min: -100, max: -20 });
  });

  it("returns null when the device does not carry both tags", () => {
    expect(levelAxis({ ref_level: -30 }, no_range)).toBeNull();
  });

  it("returns null when a value is missing or no number", () => {
    expect(levelAxis({}, tagged)).toBeNull();
    expect(levelAxis({ ref_level: -30 }, tagged)).toBeNull();
    expect(levelAxis({ ref_level: "x", "display.range": 100 }, tagged)).toBeNull();
    expect(levelAxis({ ref_level: null, "display.range": 100 }, tagged)).toBeNull();
  });
});

describe("stableLevelAxis", () => {
  /** One frame's plot data: the series values of the fallback axis. */
  function data(values: number[]): PlotData {
    return {
      x: Float64Array.from(values.map((_, index) => 96e6 + index)),
      xUnit: "Hz",
      series: [{ id: "trace[1]", unit: "dBFS", values: Float64Array.from(values) }],
    };
  }

  it("rounds the frame's range out to whole 10 dB steps", () => {
    // −88.9 … −7.1 rounds out to −90 … 0
    expect(stableLevelAxis(data([-42.3, -7.1, -88.9]))).toEqual({ min: -90, max: 0 });
    expect(stableLevelAxis(data([-30, -25]))).toEqual({ min: -30, max: -20 });
    expect(stableLevelAxis(data([0.5, -0.5]))).toEqual({ min: -10, max: 10 });
  });

  it("leaves the points without a value out of the range", () => {
    expect(stableLevelAxis(data([Number.NaN, -30, -25, Number.NaN]))).toEqual({ min: -30, max: -20 });
    expect(stableLevelAxis(data([Number.NaN]))).toBeNull();
  });

  it("takes every series into the range", () => {
    const two: PlotData = {
      x: Float64Array.from([96e6, 97e6]),
      xUnit: "Hz",
      series: [
        { id: "trace[1]", unit: "dBFS", values: Float64Array.from([-50]) },
        { id: "trace[2]", unit: "dBFS", values: Float64Array.from([-12.5]) },
      ],
    };
    expect(stableLevelAxis(two)).toEqual({ min: -50, max: -10 });
  });

  it("is null for a frame that holds no values", () => {
    expect(stableLevelAxis(data([]))).toBeNull();
    expect(stableLevelAxis({ x: Float64Array.from([96e6]), xUnit: "Hz", series: [] })).toBeNull();
  });
});

describe("axisScale", () => {
  // A 501-point grid over 10 MHz…5.01 GHz has a 10 MHz step, so the time axis spans the 100 ns alias-free range.
  const grid_100ns = Float64Array.from({ length: 501 }, (_, index) => index * 2e-10);

  it("scales a nanosecond seconds axis so its ticks read 0…100 under ns, not 0 under a raw s", () => {
    expect(axisScale(grid_100ns, "s")).toEqual({ factor: 1e-9, unit: "ns" });
  });

  it("picks the prefix that keeps the largest mantissa at least 1", () => {
    expect(axisScale(Float64Array.from([0, 2e-6]), "s")).toEqual({ factor: 1e-6, unit: "µs" }); // 2 µs
    expect(axisScale(Float64Array.from([0, 1e-3]), "s")).toEqual({ factor: 1e-3, unit: "ms" }); // 1 ms
    expect(axisScale(Float64Array.from([0, 5e-11]), "s")).toEqual({ factor: 1e-12, unit: "ps" }); // 50 ps
    expect(axisScale(Float64Array.from([0, 15]), "m")).toEqual({ factor: 1, unit: "m" }); // 15 m of cable
    expect(axisScale(Float64Array.from([0, 0.005]), "m")).toEqual({ factor: 1e-3, unit: "mm" }); // 5 mm
  });

  it("passes any other unit through unscaled", () => {
    expect(axisScale(Float64Array.from([0, 2.45e9]), "Hz")).toEqual({ factor: 1, unit: "Hz" });
  });
});

describe("tickTexts", () => {
  it("shows the decimals the step needs, so neighbouring ticks differ", () => {
    expect(tickTexts([0.998, 0.9985, 0.999], 0.0005)).toEqual(["0.9980", "0.9985", "0.9990"]);
    expect(tickTexts([-100, -80], 20)).toEqual(["-100", "-80"].map((text) => text.replace("-", "−")));
    expect(tickTexts([0, 0.25], 0.25)).toEqual(["0.00", "0.25"]);
  });
});

describe("failingPoints", () => {
  const xs = [0, 1, 2, 3, 4];
  const line = [NaN, -10, -10, -10, -10];

  it("takes the points of each failing range and the point at the worst margin", () => {
    expect(failingPoints(xs, line, { ranges: [[2, 3]], worst: 3.2 })).toEqual({ runs: [[2, 3]], worst: 3 });
  });

  it("marks the nearest drawn point of a range that holds none", () => {
    expect(failingPoints(xs, line, { ranges: [[1.4, 1.4], [0, 0]], worst: null })).toEqual({ runs: [[1], [1]], worst: null });
  });
});

describe("the edges of the plot's numbers", () => {
  it("gives an axis its values and the unit that keeps them below 1000", () => {
    expect(axisValues({ count: 0, start: 1, stop: 2 })).toEqual([]);
    expect(axisValues({ count: 1, start: 5, stop: 9 })).toEqual([5]);
    expect(axisValues({ count: 3, start: 0, stop: 2 })).toEqual([0, 1, 2]);
    expect(scaleFrequency([1000, -2000], "Hz")).toEqual({ values: [1, -2], unit: "kHz" });
    expect(scaleFrequency([2e12], "Hz")).toEqual({ values: [2000], unit: "GHz" }); // nothing above GHz
    expect(scaleFrequency([2000], "s")).toEqual({ values: [2000], unit: "s" });
  });

  it("keeps the shown traces' colours, cycles the raw channels' and leaves hidden ones out", () => {
    const one = (id: string) => ({ id, unit: "dBm", values: new Float64Array(1) });
    const data: PlotData = { x: new Float64Array(1), xUnit: "Hz", series: ["t1", "t2", "a", "b", "c"].map(one) };
    const header = { traces: [{ id: 1 }, { id: 2 }] } as never;
    const picked = overlaySelection(data, header, [2, 3], new Set(["b"]), 6);
    expect(picked.series.map((series) => [series.id, series.color])).toEqual([
      ["t2", 2],
      ["a", 6],
      ["c", 1],
    ]);
    expect(picked.traceIds).toEqual([2]);
    expect(picked.next).toBe(2);
    const bare = overlaySelection(data, null, [1], new Set(["a"]), 3);
    expect(bare.series.map((series) => series.id)).toEqual(["t1", "t2", "b", "c"]);
    expect([bare.traceIds, bare.next]).toEqual([[], 3]);
  });

  it("starts a level axis by the values' unit", () => {
    const data = (unit: string, ...values: number[]): PlotData => ({ x: new Float64Array(values.length), xUnit: "Hz", series: [{ id: "a", unit, values: Float64Array.from(values) }] });
    expect(defaultLevelAxis(data("dBm", Number.NaN))).toBeNull();
    const power = defaultLevelAxis(data("dBm", -95, -90));
    expect(power!.max - power!.min).toBe(100);
    const ratio = defaultLevelAxis(data("dB", -3, -1));
    expect(ratio!.max - ratio!.min).toBe(40);
    const linear = defaultLevelAxis(data("V", 1, 2));
    expect(linear!.max - linear!.min).toBeLessThan(5);
    expect(defaultLevelAxis(data("V", 2, 2))).not.toBeNull(); // one value is a range too
  });

  it("takes the failing run nearest to a range between two points, and paints the runs and the worst point", () => {
    const failing = failingPoints([0, 10, 20], [1, 1, 1], { ranges: [[11, 13]], worst: null });
    expect(failing).toEqual({ runs: [[1]], worst: null });
    const drawn: string[] = [];
    const ctx = new Proxy({} as Record<string, unknown>, {
      get: (target, name: string) => target[name] ?? ((...args: unknown[]) => drawn.push(`${name} ${args.join(" ")}`)),
    }) as unknown as CanvasRenderingContext2D;
    drawFailing(ctx, (index) => [index * 100, 50], { runs: [[], [0, 1]], worst: 2 }, 2);
    expect(drawn).toEqual([
      "save ",
      "setLineDash ",
      "beginPath ",
      "moveTo 0 50",
      "lineTo 0 50",
      "lineTo 100 50",
      "stroke ",
      "beginPath ",
      "moveTo 200 38",
      "lineTo 212 50",
      "lineTo 200 62",
      "lineTo 188 50",
      "fill ",
      "restore ",
    ]);
  });
});
