/** Import and export of a measurement's table, and the CSV of a spurious run. */

import type { Field, TableRow } from "./measurement";

const ids = (table: Field): string[] => (table.columns ?? []).map((column) => column.id);

export function tableText(table: Field, rows: TableRow[], format: "json" | "csv"): string {
  if (format === "json") {
    return JSON.stringify(rows, null, 2) + "\n";
  }
  return [ids(table).join(","), ...rows.map((row) => ids(table).map((id) => row[id] ?? "").join(","))].join("\n") + "\n";
}

/** A JSON array of rows, or CSV with the column ids as its header; a string is why it is none. */
export function parseTable(table: Field, text: string): TableRow[] | string {
  let entries: unknown[];
  if (text.trim().startsWith("[")) {
    try {
      entries = JSON.parse(text) as unknown[];
    } catch {
      return "the file is not JSON";
    }
  } else {
    const [head, ...lines] = text.split(/\r?\n/).filter((line) => line.trim() !== "");
    if (head?.trim() !== ids(table).join(",")) {
      return `the first line is not ${ids(table).join(",")}`;
    }
    entries = lines.map((line) => {
      const cells = line.split(",");
      return Object.fromEntries(
        (table.columns ?? []).flatMap((column, at) => {
          const cell = (cells[at] ?? "").trim();
          return cell === "" ? [] : [[column.id, column.kind === "number" || column.kind === "integer" ? Number(cell) : cell]];
        }),
      );
    });
  }
  const bad = entries.findIndex((entry) => {
    const row = (entry ?? {}) as Record<string, unknown>;
    return (
      Object.keys(row).some((key) => !ids(table).includes(key)) ||
      (table.columns ?? []).some((column) => {
        const value = row[column.id];
        if (value === undefined) {
          return column.optional !== true && column.kind !== "choice" && column.default === undefined;
        }
        return column.kind === "choice" ? !column.options?.some((option) => option.value === value) : !Number.isFinite(value);
      })
    );
  });
  if (bad >= 0) {
    return `row ${bad + 1} is not ${ids(table).join(", ")}`;
  }
  const [least, most] = [table.min_rows ?? 0, table.max_rows ?? Infinity];
  return entries.length >= least && entries.length <= most ? (entries as TableRow[]) : `the table has ${least} to ${most} rows`;
}

/** The result of `spurious.run`. */
export interface SpurRunResult {
  unit: string;
  passed: boolean | null; // null: no verdict
  found: number; // how many there are; `spurs` holds the listed ones
  spurs: { x: number; level: number; limit: number; margin: number; range: number; harmonic: number }[];
  ranges: { start: number; stop: number; limit: number; rbw?: number; attenuation?: number; ref_level?: number; sweeps: number; found: number; passed: boolean | null }[];
  warnings: string[];
}

export const verdictText = (passed: boolean | null): string => (passed === null ? "no verdict" : passed ? "PASS" : "FAIL");

/** One row per listed spur with its range's settings, and one for a range without any. */
export function spurCsv(result: SpurRunResult, device: string, time: string): string {
  const line = (text: string): string => text.replace(/[\r\n]+/g, " ");
  const lines = [`# device=${line(device)}`, `# time=${time}`, `# unit=${result.unit}`, `# verdict=${verdictText(result.passed)}`];
  lines.push(...result.warnings.map((warning) => `# warning=${line(warning)}`));
  lines.push("range,start_Hz,stop_Hz,limit,rbw_Hz,attenuation_dB,ref_level,verdict,spur_Hz,level,margin_dB,harmonic");
  for (const [index, range] of result.ranges.entries()) {
    const head = [index + 1, range.start, range.stop, range.limit, range.rbw ?? "", range.attenuation ?? "", range.ref_level ?? "", verdictText(range.passed)];
    const spurs = result.spurs.filter((spur) => spur.range === index + 1);
    for (const spur of spurs) {
      lines.push([...head, spur.x, spur.level, spur.margin, spur.harmonic || ""].join(","));
    }
    if (spurs.length === 0) {
      lines.push([...head, "", "", "", ""].join(","));
    }
  }
  return lines.join("\n") + "\n";
}
