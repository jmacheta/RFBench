/** What an exported picture looks like; kept in the browser. */

import { browserStorage } from "./storage";

export const aspects = { "2:1": 2, "16:9": 16 / 9, "3:2": 3 / 2, "4:3": 4 / 3 };
export const resolutions = [96, 150, 300, 600];
export const width_limits = { min: 60, max: 1000 };

export interface ExportSettings {
  width: number; // mm
  unit: "mm" | "px"; // of the width's input
  dpi: number;
  aspect: "screen" | keyof typeof aspects;
  columns: number; // 0: as many as fit
  colors: "light" | "dark";
  settings: boolean;
  traces: boolean;
  markers: boolean;
  results: boolean;
}

export const export_defaults: ExportSettings = { width: 180, unit: "mm", dpi: 300, aspect: "screen", columns: 0, colors: "light", settings: true, traces: true, markers: true, results: true };

const key = "rfb:export";

export function loadExportSettings(storage: Pick<Storage, "getItem"> = browserStorage("localStorage")): ExportSettings {
  let kept: Partial<Record<keyof ExportSettings, unknown>> = {};
  try {
    kept = (JSON.parse(storage.getItem(key) ?? "{}") ?? {}) as typeof kept;
  } catch {
    // written by something else
  }
  const one = <T>(value: unknown, of: readonly T[], fallback: T): T => (of.includes(value as T) ? (value as T) : fallback);
  const known = export_defaults;
  return {
    width: typeof kept.width === "number" && kept.width >= width_limits.min && kept.width <= width_limits.max ? kept.width : known.width,
    unit: one(kept.unit, ["mm", "px"] as const, known.unit),
    dpi: one(kept.dpi, resolutions, known.dpi),
    aspect: one(kept.aspect, ["screen", ...(Object.keys(aspects) as (keyof typeof aspects)[])] as const, known.aspect),
    columns: one(kept.columns, [0, 1, 2, 3], known.columns),
    colors: one(kept.colors, ["light", "dark"] as const, known.colors),
    settings: one(kept.settings, [true, false], known.settings),
    traces: one(kept.traces, [true, false], known.traces),
    markers: one(kept.markers, [true, false], known.markers),
    results: one(kept.results, [true, false], known.results),
  };
}

export const saveExportSettings = (settings: ExportSettings, storage: Pick<Storage, "setItem"> = browserStorage("localStorage")): void => storage.setItem(key, JSON.stringify(settings));

const lowest = 200; // a plot in a row of several
const highest = 460;

/** Rows of one height that fill the width and keep each plot's aspect; `bar` is a room beside the plot. */
export function justified(parts: { aspect: number; bar: number }[], width: number, gap: number, columns: number): { height: number; widths: number[] }[] {
  const heightOf = (row: typeof parts): number => (width - gap * (row.length - 1) - row.reduce((sum, part) => sum + part.bar, 0)) / row.reduce((sum, part) => sum + part.aspect, 0);
  const rows: (typeof parts)[] = [];
  for (const part of parts) {
    const last = rows.at(-1);
    if (last !== undefined && (columns === 0 ? heightOf([...last, part]) >= lowest : last.length < columns)) {
      last.push(part);
    } else {
      rows.push([part]);
    }
  }
  return rows.map((row) => {
    const height = Math.min(highest, heightOf(row));
    return { height, widths: row.map((part) => height * part.aspect + part.bar) };
  });
}
