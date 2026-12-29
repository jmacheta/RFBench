import { describe, expect, it } from "vitest";
import methodList from "./fixtures/methods.json";
import { newSetting, type Field, type MeasurementMethod, type TableRow } from "./measurement";
import { parseTable, tableText } from "./table";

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
