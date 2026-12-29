/** Import and export of a table dialog's rows. */

import type { Field, TableRow } from "./measurement";

const ids = (table: Field): string[] => (table.columns ?? []).map((column) => column.id);

export function tableText(table: Field, rows: TableRow[], format: "json" | "csv"): string {
  if (format === "json") {
    // A row may hold more than its columns, e.g. the id of a profile's step.
    return JSON.stringify(rows, [...ids(table)], 2) + "\n";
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
        if (column.kind === "text") {
          return typeof value !== "string";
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
