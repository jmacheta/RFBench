import { describe, expect, it } from "vitest";
import { responseCsv, responseData, type ResponsePoint } from "./response";

// `gain` and `against` are the server's: not what `out - in` would give here
const at = (x: number, input: number, out: number, gain: number, against?: number, ...flags: string[]): ResponsePoint => ({ x, in: input, out, gain, against, flags });

describe("response", () => {
  it("shows the level, or the server's gain, against the reference where there is one", () => {
    const points = [at(1.5e8, -20, -35, -14, -3), at(3e8, -20, -35, -14)];
    expect(responseData(points, "frequency", "dBFS", false).series[0]).toMatchObject({ unit: "dBFS", values: Float64Array.of(-35, -35) });
    expect(responseData(points, "frequency", "dBFS", true).series[0]).toMatchObject({ unit: "dB", values: Float64Array.of(-3, Number.NaN) });
    expect(responseData(points, "level", "dBFS", false)).toMatchObject({ xUnit: "dBm", series: [{ unit: "dB", values: Float64Array.of(-14, -14) }] });
  });

  it("writes one line a point", () => {
    const text = responseCsv([at(1e8, -30, -45, -15, -5, "weak"), at(3e8, -30, -50, -20)], "frequency", "dBFS", true, ["device=a\nb"]);
    expect(text).toBe("# device=a b\nfrequency_Hz,in_dBm,out_dBFS,against_reference_dB,flags\n100000000,-30,-45,-5.000,weak\n300000000,-30,-50,,\n");
  });
});
