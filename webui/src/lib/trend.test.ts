import { describe, expect, it } from "vitest";
import type { Readout } from "./measure";
import type { Measurement } from "./measurement";
import { Trend, trendCsv, trendData, trendFacts, trendWindow } from "./trend";

const marker = (id: string, x: number, y: number, found = true): Readout => ({ id, channel: "a", found, unit: "dBm", x, y, warnings: [] });

describe("marker trend", () => {
  it("keeps a sample a sweep, with a gap where a marker was not found", () => {
    const trend = new Trend();
    trend.add(1000, "Hz", [marker("M1", 1e8, -40)], null);
    trend.add(2000, "Hz", [marker("M1", 1e8, -40, false), marker("M2", 2e8, -50)], { id: "obw", label: "OBW", unit: "Hz", value: 5000, warnings: [] } as unknown as Measurement);
    trend.add(3000, "Hz", [marker("M1", 1e8 + 30, -38), marker("M2", 2e8, -51)], null);
    const level = trendData(trend, "level")!;
    expect([...level.x]).toEqual([0, 1, 2, 10]);
    expect(level.series.map((one) => [one.id, one.unit, [...one.values]])).toEqual([
      ["M1", "dBm", [-40, NaN, -38, NaN]],
      ["M2", "dBm", [NaN, -50, -51, NaN]],
    ]);
    expect([...trendData(trend, "x")!.series[0].values]).toEqual([0, NaN, 30, NaN]);
    expect(trendData(trend, "phase")).toBeNull();
    expect(trendFacts(trend, "level")[0]).toEqual({ name: "M1", unit: "dBm", now: -38, drift: 2, spread: 2 });
    expect(trendCsv(trend, ["device=x"]).split("\n").slice(0, 4)).toEqual([
      "# device=x",
      "time,elapsed_s,M1_level_dBm,M1_x_Hz,M2_level_dBm,M2_x_Hz,OBW_Hz",
      "1970-01-01T00:00:01.000Z,0,-40,100000000,,,",
      "1970-01-01T00:00:02.000Z,1,,,-50,200000000,5000",
    ]);
  });

  it("counts a sweep once, however many tiles hand it in", () => {
    const trend = new Trend();
    trend.add(1000, "Hz", [marker("M1", 1e8, -40)], null);
    trend.add(1000, "Hz", [marker("M1", 1e8, -40)], null);
    expect(trend.times).toEqual([1000]);
    trend.clear();
    trend.add(1000, "Hz", [marker("M1", 1e8, -40)], null);
    expect(trend.times).toEqual([1000]);
  });

  it("drops a series that thinning left without a value", () => {
    const trend = new Trend();
    trend.add(0, "Hz", [marker("M1", 1e8, -40)], null);
    trend.add(1, "Hz", [marker("M1", 1e8, -40), marker("M2", 2e8, -50)], null);
    for (let sweep = 2; sweep <= 9000; ++sweep) {
      trend.add(sweep, "Hz", [marker("M1", 1e8, -40)], null);
    }
    expect(trend.series.every((one) => one.values.some(Number.isFinite))).toBe(true);
    expect(trendFacts(trend, "level").map((fact) => fact.name)).toEqual(["M1"]);
  });

  it("states the facts of the series that are drawn, those of the newest unit", () => {
    const trend = new Trend();
    trend.add(0, "Hz", [marker("M1", 1e8, -40)], null);
    trend.add(1, "Hz", [{ ...marker("M2", 1e8, 1), unit: "V" }], null);
    expect(trendFacts(trend, "level").map((fact) => fact.name)).toEqual(["M2"]);
  });

  it("keeps the levels of a receiver under the names of their detectors", () => {
    const trend = new Trend();
    trend.addLevels(0, [{ name: "Peak", unit: "dBµV", value: 60 }, { name: "Quasi-peak", unit: "dBµV", value: 54 }]);
    trend.addLevels(100, [{ name: "Peak", unit: "dBµV", value: 61 }]);
    expect(trendData(trend, "level")!.series.map((one) => [one.id, [...one.values].slice(0, 2)])).toEqual([["Peak", [60, 61]], ["Quasi-peak", [54, NaN]]]);
  });

  it("reads the level and the phase of an S-parameter", () => {
    const trend = new Trend();
    const read = { ...marker("M1", 1e8, 0), unit: "", y: { re: 0, im: 0.1 }, formats: { phase: 90 } } as Readout;
    trend.add(0, "Hz", [read], null);
    trend.add(1, "Hz", [read], null);
    expect(trendData(trend, "level")!.series[0]).toMatchObject({ unit: "dB" });
    expect(trendData(trend, "level")!.series[0].values[0]).toBeCloseTo(-20);
    expect(trendData(trend, "phase")!.series[0]).toMatchObject({ unit: "°" });
  });

  it("thins out a long run and keeps its beginning and the pace", () => {
    const trend = new Trend();
    for (let sweep = 0; sweep < 40000; ++sweep) {
      trend.add(sweep * 100, "Hz", [marker("M1", 1e8, -sweep)], null);
    }
    expect(trend.times.length).toBeLessThanOrEqual(8192);
    expect(trend.times.length).toBeGreaterThan(4000);
    expect(trend.times[0]).toBe(0);
    const steps = new Set(trend.times.slice(1).map((time, index) => time - trend.times[index]));
    expect(steps.size).toBe(1);
    expect(trend.series[0].values.at(-1)).toBe(-trend.times.at(-1)! / 100);
  });

  it("holds the time axis between its steps", () => {
    expect([3, 10, 11, 59, 4000, 100000].map(trendWindow)).toEqual([10, 10, 20, 60, 7200, 172800]);
  });
});
