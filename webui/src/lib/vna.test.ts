import { describe, expect, it } from "vitest";
import type { SchemaJson } from "./panel";
import {
  delayRange,
  gammaOf,
  groupDelay,
  impedance,
  isSParameterStream,
  magnitudeDb,
  nearestPoint,
  phaseDeg,
  reactanceCircle,
  resistanceCircle,
  roundedRange,
  sParameterChannels,
  shownChannels,
  unwrapDeg,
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
});

describe("formats", () => {
  it("gives magnitude in dB and the wrapped phase in degrees", () => {
    expect(Array.from(magnitudeDb([0.1, 0, 0, 1, 0.5, 0.5]))).toEqual([-20, 0, expect.closeTo(-3.0103, 4)]);
    expect(Array.from(phaseDeg([0, 1, -1, 0, 1, -1]))).toEqual([90, 180, -45]);
  });
  it("unwraps a phase that crosses ±180° either way", () => {
    expect(Array.from(unwrapDeg([170, -170, -150]))).toEqual([170, 190, 210]);
    expect(Array.from(unwrapDeg([-170, 170, 150]))).toEqual([-170, -190, -210]);
    expect(Array.from(unwrapDeg([10, 20, 30]))).toEqual([10, 20, 30]);
  });
  it("gives the group delay of a linear phase from its unwrapped slope", () => {
    const frequencies = Array.from({ length: 11 }, (_, index) => 1e9 + index * 1e7);
    const phase = frequencies.map((frequency) => -360 * frequency * 1e-9); // a 1 ns delay
    const wrapped = phase.map((value) => ((((value + 180) % 360) + 360) % 360) - 180);
    for (const delay of groupDelay(unwrapDeg(wrapped), frequencies)) {
      expect(delay).toBeCloseTo(1e-9, 15);
    }
    expect(Number.isNaN(groupDelay([0], [1e9])[0])).toBe(true);
  });
  it("gives the VSWR of |Γ|", () => {
    expect(Array.from(vswr([0, 0, 0.5, 0, 0, -0.5, 1, 0]))).toEqual([1, 3, 3, Infinity]);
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
