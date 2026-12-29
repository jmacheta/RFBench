import { describe, expect, it } from "vitest";
import methodList from "./fixtures/methods.json";
import { newSetting, type Field, type MeasurementMethod, type TableRow } from "./measurement";
import { parseTable, spurCsv, tableText, type SpurRunResult } from "./table";

const tables = (methodList.methods as MeasurementMethod[]).flatMap((method) => {
  const rows = newSetting(method, { start: 90e6, stop: 110e6 }).fields;
  return method.fields.filter((field) => field.kind === "table").map((field): [string, Field, TableRow[]] => [`${method.id} ${field.id}`, field, rows[field.id] as TableRow[]]);
});

describe.each(tables)("the table %s", (_name, field, rows) => {
  it("comes back from its own JSON and CSV", () => {
    expect(parseTable(field, tableText(field, rows, "json"))).toEqual(rows);
    expect(parseTable(field, tableText(field, rows, "csv"))).toEqual(rows);
  });

  it("says why a file is none", () => {
    expect(parseTable(field, "[")).toBe("the file is not JSON");
    expect(parseTable(field, "a,b\n1,2")).toMatch(/^the first line is not /);
    expect(parseTable(field, '[{"nope":1}]')).toMatch(/^row 1 is not /);
    expect(parseTable(field, JSON.stringify(Array.from({ length: field.max_rows! + 1 }, () => rows[0])))).toBe(`the table has ${field.min_rows} to ${field.max_rows} rows`);
  });
});

it("writes a spurious run's result as CSV", () => {
  const result: SpurRunResult = {
    unit: "dBm",
    passed: false,
    found: 1,
    spurs: [{ x: 103e6, level: -38, limit: -40, margin: -2, range: 1, harmonic: 2 }],
    ranges: [
      { start: 90e6, stop: 110e6, limit: -40, sweeps: 1, found: 1, passed: false },
      { start: 1e9, stop: 2e9, limit: -30, rbw: 1e5, sweeps: 2, found: 0, passed: null },
    ],
    warnings: ["a\nb"],
  };
  expect(spurCsv(result, "sim", "now").split("\n")).toEqual([
    "# device=sim",
    "# time=now",
    "# unit=dBm",
    "# verdict=FAIL",
    "# warning=a b",
    "range,start_Hz,stop_Hz,limit,rbw_Hz,attenuation_dB,ref_level,verdict,spur_Hz,level,margin_dB,harmonic",
    "1,90000000,110000000,-40,,,,FAIL,103000000,-38,-2,2",
    "2,1000000000,2000000000,-30,100000,,,no verdict,,,,",
    "",
  ]);
});
