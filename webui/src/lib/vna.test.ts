import { describe, expect, it } from "vitest";
import type { TimeDomainReadout, ChannelArrays } from "./measure";
import type { SchemaJson } from "./panel";
import {
  all_channels,
  markersOnChannel,
  buildLines,
  curveNotice,
  memoryLines,
  delayRange,
  isTransmission,
  type Format,
  gammaOf,
  impedance,
  impedanceText,
  isSParameterStream,
  magnitudeDb,
  nearestPoint,
  phaseDeg,
  reactanceCircle,
  resistanceCircle,
  returnLossDb,
  roundedRange,
  sParameterChannels,
  shownChannels,
  timeAxis,
  timeBoxRule,
  timeResponse,
  viewFits,
  vswr,
} from "./vna";

const vna: SchemaJson = {
  parameters: [
    {
      id: "select",
      tag: "vna.parameters",
      type: "choice",
      choices: [
        { id: "forward", label: "S11, S21", tag_value: "s11,s21" },
        { id: "full", label: "all", tag_value: "s11,s21,s12,s22" },
      ],
    } as never,
  ],
  streams: [{ id: "s_parameters", kind: "trace", channels: ["s11", "s21"] }],
};

describe("S-parameter streams from the vna.parameters tag", () => {
  it("names the channels of every choice", () => {
    expect([...sParameterChannels(vna)]).toEqual(["s11", "s21", "s12", "s22"]);
    expect(sParameterChannels({}).size).toBe(0);
  });
  it("takes a trace stream whose channels the tag names, and nothing else", () => {
    expect(isSParameterStream(vna, vna.streams![0])).toBe(true);
    expect(isSParameterStream(vna, { id: "spectrum", channels: ["trace[1]"] })).toBe(false);
    expect(isSParameterStream(vna, { id: "raw", kind: "iq", channels: ["s11"] })).toBe(false);
    expect(isSParameterStream({ streams: vna.streams }, vna.streams![0])).toBe(false);
  });
  it("picks a reflection by default, a transmission for a transmission view, and All only where allowed", () => {
    const channels = ["s11", "s21", "s12", "s22"];
    expect(shownChannels({}, channels, false, true)).toEqual(["s11"]);
    expect(shownChannels({}, channels, true, false)).toEqual(["s21"]);
    expect(shownChannels({ channel: "s22" }, channels, false, false)).toEqual(["s22"]);
    expect(shownChannels({ channel: "s33" }, channels, false, false)).toEqual(["s11"]);
    expect(shownChannels({ channel: "all" }, channels, false, true)).toEqual(channels);
    expect(shownChannels({ channel: "all" }, channels, true, false)).toEqual(["s21"]);
  });
  it("takes the time boxes' unit from the view's Distance switch and the rule from the shown channel's kind", () => {
    expect(timeBoxRule(false, "s11")).toEqual({ unit: "s", reflection: true });
    expect(timeBoxRule(false, "s21")).toEqual({ unit: "s", reflection: false });
    expect(timeBoxRule(true, "s11")).toEqual({ unit: "m", reflection: true });
    expect(timeBoxRule(true, "s21")).toEqual({ unit: "m", reflection: false });
    // As the view resolves it: All and unset take the first channel.
    const channels = ["s11", "s21"];
    expect(timeBoxRule(true, shownChannels({ channel: "all" }, channels, false, true)[0] ?? "")).toEqual({ unit: "m", reflection: true });
    expect(timeBoxRule(true, shownChannels({}, channels, false, true)[0] ?? "")).toEqual({ unit: "m", reflection: true });
    expect(timeBoxRule(true, shownChannels({ channel: "s21" }, channels, false, true)[0] ?? "")).toEqual({ unit: "m", reflection: false });
  });
});

describe("formats", () => {
  it("gives magnitude in dB and the wrapped phase in degrees", () => {
    expect(Array.from(magnitudeDb([0.1, 0, 0, 1, 0.5, 0.5]))).toEqual([-20, 0, expect.closeTo(-3.0103, 4)]);
    expect(Array.from(phaseDeg([0, 1, -1, 0, 1, -1]))).toEqual([90, 180, -45]);
  });
  it("gives the VSWR of |Γ|", () => {
    expect(Array.from(vswr([0, 0, 0.5, 0, 0, -0.5, 1, 0]))).toEqual([1, 3, 3, Infinity]);
  });
  it("gives the return loss of |Γ| as the magnitude in dB flipped", () => {
    expect(Array.from(returnLossDb([0.1, 0, 0, 1, 0.5, 0.5]))).toEqual([
      20,
      expect.closeTo(0, 4),
      expect.closeTo(3.0103, 4),
    ]);
    expect(Array.from(returnLossDb([0, 0]))).toEqual([Infinity]);
  });
});

describe("the Smith chart", () => {
  it("maps Γ to the impedance normalised to 50 Ω", () => {
    expect(impedance(0, 0)).toEqual({ r: 50, x: 0 });
    expect(impedance(0.5, 0)).toEqual({ r: 150, x: 0 });
    expect(impedance(-1, 0)).toEqual({ r: 0, x: 0 });
    const inductive = impedance(0, 1); // Γ = j is a pure reactance of +j50 Ω
    expect(inductive.r).toBeCloseTo(0, 12);
    expect(inductive.x).toBeCloseTo(50, 12);
    expect(impedance(1, 0).r).toBe(Infinity);
  });
  it("maps a normalised impedance back to Γ", () => {
    for (const [r, x] of [[1, 0], [0.5, 2], [2, -0.5], [0, 1]]) {
      const g = gammaOf(r, x);
      const z = impedance(g.re, g.im, 1);
      expect(z.r).toBeCloseTo(r, 12);
      expect(z.x).toBeCloseTo(x, 12);
    }
  });
  it("puts every point of constant R on its resistance circle and of constant X on its reactance circle", () => {
    expect(resistanceCircle(1)).toEqual({ cx: 0.5, cy: 0, radius: 0.5 });
    expect(reactanceCircle(-2)).toEqual({ cx: 1, cy: -0.5, radius: 0.5 });
    for (const value of [0.2, 1, 5]) {
      for (const other of [-3, -0.5, 0, 0.7, 4]) {
        const onR = gammaOf(value, other);
        const rc = resistanceCircle(value);
        expect(Math.hypot(onR.re - rc.cx, onR.im - rc.cy)).toBeCloseTo(rc.radius, 12);
        const onX = gammaOf(Math.abs(other), value);
        const xc = reactanceCircle(value);
        expect(Math.hypot(onX.re - xc.cx, onX.im - xc.cy)).toBeCloseTo(xc.radius, 12);
      }
    }
  });
  it("finds the point of a trace nearest to the cursor", () => {
    expect(nearestPoint([0, 0, 0.5, 0.5, -0.5, 0], 0.4, 0.4)).toBe(1);
    expect(nearestPoint([], 0, 0)).toBe(-1);
  });
});

describe("axis ranges", () => {
  it("rounds out to whole steps and ignores what is not finite", () => {
    expect(roundedRange([Float64Array.from([-23, -4, Infinity])], 10)).toEqual({ min: -30, max: 0 });
    expect(roundedRange([Float64Array.from([NaN])], 10)).toBeNull();
    expect(roundedRange([Float64Array.from([20, 20])], 10)).toEqual({ min: 20, max: 30 });
  });
  it("takes the group delay range from the points within 30 dB of the peak", () => {
    const delays = [500, 2, 3, -400];
    const magnitudes = [-80, -1, -2, -70];
    expect(delayRange(delays, magnitudes)).toEqual({ min: 0, max: expect.closeTo(3.3, 9) });
    expect(delayRange([], [])).toBeNull();
  });
});

describe("the time domain view", () => {
  // A band-pass on a reflection and a transmission, one point a NaN the server wrote.
  const readout: TimeDomainReadout = {
    mode: "bandpass",
    reason: "",
    warnings: [],
    time: [0, 1e-9, 2e-9],
    distance: { reflection: [0, 0.1499, 0.2998], transmission: [0, 0.2998, 0.5996] },
    channels: [[0.1, "nan", 0], [0.2, 0.4, 0.6], null],
    faults: [[{ distance: 0.2998, level_db: -20 }], [], []],
  };

  it("takes the x grid from the server: the seconds, or the drawn channel's own distance grid", () => {
    expect(timeAxis(readout, "s11", false)).toEqual(readout.time);
    expect(timeAxis(readout, "s11", true)).toEqual(readout.distance.reflection);
    expect(timeAxis(readout, "s21", true)).toEqual(readout.distance.transmission);
  });

  it("reads the response linear, or in dB re full reflection for a band-pass", () => {
    expect(Array.from(timeResponse(readout, 1, false))).toEqual([0.2, 0.4, 0.6]);
    expect(Array.from(timeResponse(readout, 1, true))).toEqual([
      expect.closeTo(20 * Math.log10(0.2), 12),
      expect.closeTo(20 * Math.log10(0.4), 12),
      expect.closeTo(20 * Math.log10(0.6), 12),
    ]);
  });

  it("reads a NaN point as NaN and a non-positive one in dB as −∞, so neither reaches the plot as a number", () => {
    expect(Array.from(timeResponse(readout, 0, false))[1]).toBeNaN();
    expect(Array.from(timeResponse(readout, 0, true))[2]).toBe(-Infinity);
    expect(Array.from(timeResponse(readout, 2, false))).toEqual([]);
  });
});

describe("the lines of a format", () => {
  const current = {
    header: {} as never,
    channels: [
      { id: "s11", unit: "", complex: true, values: Float32Array.from([0.5, 0, 0, 0.5, -0.5, 0]) },
      { id: "power", unit: "dB", complex: false, values: Float32Array.from([1, 2, 3]) },
    ],
  };
  const lines = (format: Format, unwrapped = false, delays: ChannelArrays | null = null, unwraps: ChannelArrays | null = null) =>
    buildLines(current, format, [{ id: 1, name: "S11", index: 0 }, { id: 2, name: "P", index: 1 }, { id: 3, name: "S21", index: 2 }], unwrapped, delays, unwraps);
  const heads = (format: Format) => lines(format).map((line) => [line.name, line.label, line.scale, line.unit]);

  it("names each line with its scale and unit, and skips a channel that is missing or not complex", () => {
    expect(heads("logmag")).toEqual([["S11", "S11", "y", "dB"]]);
    expect(heads("phase")).toEqual([["S11", "S11", "y", "°"]]);
    expect(heads("magphase")).toEqual([
      ["S11", "S11 mag", "y", "dB"],
      ["S11", "S11 phase", "y2", "°"],
    ]);
    expect(heads("vswr")).toEqual([["S11", "S11", "y", ""]]);
    expect(heads("returnloss")).toEqual([["S11", "S11", "y", "dB"]]);
    expect(lines("delay", false, [[1e-9, 2e-9, 3e-9], null]).map((line) => [line.name, line.scale, line.unit])).toEqual([["S11", "y", "ns"]]);
    expect(lines("vswr")[0].values[0]).toBe(3);
    expect(lines("returnloss")[0].values[0]).toBeCloseTo(6.02, 2);
    expect(lines("logmag")[0].values[0]).toBeCloseTo(-6.02, 2);
  });

  it("draws only the frame's own unwrapped phase and group delay", () => {
    expect([...lines("phase")[0].values]).toEqual([0, 90, 180]);
    expect([...lines("phase", false, null, [[360, "nan", 540], null])[0].values]).toEqual([0, 90, 180]); // a wrapped tile
    expect([...lines("phase", true, null, [[360, "nan", 540], null])[0].values]).toEqual([360, Number.NaN, 540]);
    expect([...lines("delay", false, [[1e-9, "nan", 3e-9], null])[0].values]).toEqual([1, Number.NaN, 3]);
    expect(lines("delay")).toEqual([]);
    expect(lines("phase", true)).toEqual([]);
    expect(lines("magphase", true).map((line) => line.label)).toEqual(["S11 mag"]);
  });

  it("says which traces have no curve, as a memory of an old file without delay", () => {
    const memory = { id: 1, slot: 1, source: "s11", name: "M1", frame: current };
    expect(memoryLines(memory, "delay", false)).toEqual([]);
    expect(curveNotice([{ name: "S11", values: [1] }, { name: "M1", values: undefined }], true)).toBe("M1: no group delay");
    expect(curveNotice([{ name: "S11", values: null }, { name: "M1", values: undefined }], false)).toBe("S11, M1: no unwrapped phase");
    expect(curveNotice([{ name: "S11", values: [1] }], true)).toBe("");
  });

  it("holds its edges: no channels, a |Γ| of 1, no frequency step, a flat range", () => {
    expect(shownChannels({}, [], false, false)).toEqual([]);
    expect(isSParameterStream(vna, { id: "a", channels: [] })).toBe(false);
    expect(isSParameterStream(vna, { id: "a", channels: ["s11"] })).toBe(true); // a stream is a trace unless it says else
    expect(isTransmission("s211")).toBe(false);
    expect(vswr([1, 0])[0]).toBe(Infinity);
    expect(roundedRange([[5, 5]], 5)).toEqual({ min: 5, max: 10 });
    // of 100 points the two highest are left out of the range, a third one sets it
    const delays = (high: number) => Array.from({ length: 100 }, (_, index) => (index < 100 - high ? 10 : 1000));
    expect(delayRange(delays(2), new Array(100).fill(0))).toEqual({ min: 0, max: 11 });
    expect(delayRange(delays(3), new Array(100).fill(0))).toEqual({ min: 0, max: 1100 });
  });
});

describe("markers on a tile of one S-parameter", () => {
  const readouts = [
    { id: "M1", channel: "s11", found: true, unit: "", x: 1, y: { re: 1, im: 0 }, warnings: [] },
    { id: "M2", channel: "s11", found: true, unit: "", x: 2, y: { re: 1, im: 0 }, dx: 1, dy: 0, left: 1, right: 2, warnings: [] },
  ];
  const trace = { xs: [1, 2], values: [0.1, 0, 0, 0.01], delay: [1e-9, 2e-9], unwrap: [360, "nan"] };

  it("reads no admittance at an open and an infinite one at a short", () => {
    const at = (re: number) => markersOnChannel([readouts[0]], "s21", () => undefined, () => ({ xs: [1], values: [re, 0] }))[0].formats!;
    expect([at(1).g, at(1).b].map((value) => Math.abs(value as number))).toEqual([0, 0]);
    expect(at(-1).g).toBe(Infinity);
  });

  it("reads each marker and its delta on the tile's channel", () => {
    const read = markersOnChannel(readouts, "s21", (id) => (id === "M2" ? "M1" : undefined), () => trace);
    expect(read[0]).toMatchObject({ channel: "s21", y: { re: 0.1, im: 0 } });
    expect(read[0].formats?.logmag).toBeCloseTo(-20);
    expect([read[0].formats?.unwrap, read[1].formats?.unwrap]).toEqual([360, Number.NaN]); // the header's
    expect(read[1]).toMatchObject({ dx: 1, formats: { delay: 2e-9 } });
    expect(read[1].dy).toBeCloseTo(-20);
    expect(read[1].left).toBeUndefined();
  });

  it("keeps the server's readout on the marker's own channel and says where the data lacks one", () => {
    expect(markersOnChannel(readouts, "s11", () => undefined, () => trace)).toEqual(readouts);
    expect(markersOnChannel(readouts, "s21", () => undefined, () => null)[0]).toMatchObject({ found: false, warnings: ["no S21"] });
  });
});

describe("viewFits", () => {
  it("keeps the reflection views to a reflection and the views of one trace to one", () => {
    const views = ["vna_logmag", "vna_phase", "vna_vswr", "vna_smith", "vna_polar", "vna_magphase"];
    const fitting = (channel: string) => views.filter((view) => viewFits(view, channel));
    expect(fitting("s11")).toEqual(views);
    expect(fitting("s21")).toEqual(["vna_logmag", "vna_phase", "vna_polar", "vna_magphase"]);
    expect(fitting(all_channels)).toEqual(["vna_logmag", "vna_phase"]);
  });
});

describe("the chart cursor's impedance", () => {
  it("reads ∞ at an open, not the words of a number", () => {
    expect(impedanceText({ r: 50, x: -25.5 })).toBe("Z 50.00 − j25.50 Ω");
    expect(impedanceText({ r: Infinity, x: Infinity })).toBe("Z ∞ Ω");
  });
});
