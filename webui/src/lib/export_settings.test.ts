import { describe, expect, it } from "vitest";
import { export_defaults, justified, loadExportSettings } from "./export_settings";
import { withResolution } from "./png";

describe("justified", () => {
  const wide = { aspect: 2, bar: 0 };

  it("fills the width with rows of one height and keeps the aspects", () => {
    const [row, ...more] = justified([wide, { aspect: 1, bar: 78 }], 852, 24, 0);
    expect(more).toEqual([]);
    expect(row.widths[0] / row.height).toBeCloseTo(2);
    expect((row.widths[1] - 78) / row.height).toBeCloseTo(1);
    expect(row.widths[0] + row.widths[1] + 24).toBeCloseTo(852);
  });

  it("starts a row where the plots would get too low, or after the columns asked for", () => {
    const four = [wide, wide, wide, wide];
    expect(justified(four, 852, 24, 0).map((row) => row.widths.length)).toEqual([2, 2]);
    expect(justified(four, 852, 24, 1).map((row) => row.widths.length)).toEqual([1, 1, 1, 1]);
    expect(justified(four, 852, 24, 3).map((row) => row.widths.length)).toEqual([3, 1]);
  });

  it("caps the height of a square one", () => {
    expect(justified([{ aspect: 1, bar: 0 }], 852, 24, 0)).toEqual([{ height: 460, widths: [460] }]);
  });
});

it("a kept setting that makes no sense falls back to the default", () => {
  const load = (text: string | null) => loadExportSettings({ getItem: () => text });
  expect(load(null)).toEqual(export_defaults);
  expect(load("nonsense")).toEqual(export_defaults);
  expect(load('{"width":1e9,"dpi":7,"aspect":"4:3","markers":false}')).toEqual({ ...export_defaults, aspect: "4:3", markers: false });
});

it("the resolution goes behind the PNG's header", () => {
  const out = withResolution(Uint8Array.from({ length: 40 }, (_, at) => at), 300);
  expect([...out.slice(0, 33)]).toEqual(Array.from({ length: 33 }, (_, at) => at));
  // length, pHYs, 11811 per metre twice, the unit, and the CRC every encoder writes for 300 dpi
  expect(Buffer.from(out.slice(33, 54)).toString("hex")).toBe("000000097048597300002e2300002e230178a53f76");
  expect([...out.slice(54)]).toEqual([33, 34, 35, 36, 37, 38, 39]);
});
