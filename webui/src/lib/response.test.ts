import { describe, expect, it } from "vitest";
import { hears, referenceGain, responseCsv, responseData, type ResponsePoint } from "./response";

const at = (x: number, input: number, out: number, ...flags: string[]): ResponsePoint => ({ x, in: input, out, flags });

describe("response", () => {
  const reference = [at(1e8, -30, -40), at(2e8, -30, -44)];

  it("interpolates the reference and knows nothing outside it", () => {
    expect(referenceGain(reference, 1.5e8)).toBeCloseTo(-12);
    expect(referenceGain(reference, 1e8)).toBe(-10);
    expect(referenceGain(reference, 2e8)).toBe(-14);
    expect(referenceGain(reference, 3e8)).toBeNaN();
    expect(referenceGain(reference, 5e7)).toBeNaN();
  });

  it("shows the level, or the gain against a reference taken at another level", () => {
    const points = [at(1.5e8, -20, -35)];
    expect(responseData(points, "frequency", "dBFS", null).series[0]).toMatchObject({ unit: "dBFS", values: Float64Array.of(-35) });
    expect(responseData(points, "frequency", "dBFS", { sweep: "frequency", points: reference }).series[0]).toMatchObject({ unit: "dB", values: Float64Array.of(-3) });
    expect(responseData(points, "frequency", "dBFS", { sweep: "level", points: reference }).series[0].unit).toBe("dBFS");
    expect(responseData([at(-20, -20, -35)], "level", "dBFS", null)).toMatchObject({ xUnit: "dBm", series: [{ unit: "dB", values: Float64Array.of(-15) }] });
  });

  it("writes one line a point", () => {
    const text = responseCsv([at(1e8, -30, -45, "weak"), at(3e8, -30, -50)], "frequency", "dBFS", { sweep: "frequency", points: reference }, ["device=a\nb"]);
    expect(text).toBe("# device=a b\nfrequency_Hz,in_dBm,out_dBFS,against_reference_dB,flags\n100000000,-30,-45,-5.000,weak\n300000000,-30,-50,,\n");
  });

  it("is for a spectrum that can be tuned and not for a network analyzer", () => {
    const parameters = ["spectrum.center", "spectrum.span"].map((tag) => ({ id: tag, tag, type: "number" as const }));
    const streams = [{ id: "trace" }];
    expect(hears({ parameters, streams } as never)).toBe(true);
    expect(hears({ parameters: [...parameters, { id: "p", tag: "vna.parameters", type: "string" }], streams } as never)).toBe(false);
    expect(hears({ parameters: parameters.slice(0, 1), streams } as never)).toBe(false);
  });
});
