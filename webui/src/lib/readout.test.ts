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
});
