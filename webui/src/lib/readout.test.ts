import { describe, expect, it } from "vitest";
import type { Readout } from "./measure";
import { cornerRows } from "./readout";
import { emissionText, type Emission } from "./run";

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
