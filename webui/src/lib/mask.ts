/** The files of an emission mask and the rows of the measurement's table: pure functions. */

import { parseQuantity } from "./format";
import type { MaskSegment, MeasurementSetting, SpurRange, SpurRunResult } from "./measure";

const columns = ["start", "stop", "side", "dbc", "dbm", "ibw"] as const;

/**
 * A mask as a file.
 *
 * @param segments the mask
 * @param format "json" or "csv"
 *
 * @return the file's text
 */
export function maskText(segments: MaskSegment[], format: "json" | "csv"): string {
  if (format === "json") {
    return JSON.stringify(segments, null, 2) + "\n";
  }
  const rows = segments.map((segment) => columns.map((column) => segment[column] ?? (column === "side" ? "both" : "")).join(","));
  return [columns.join(","), ...rows].join("\n") + "\n";
}

/**
 * The mask of a file: a JSON array of segments, or CSV with the header `start,stop,side,dbc,dbm,ibw`.
 *
 * @param text the file's text
 *
 * @return the segments, or why the file is not a mask
 */
export function parseMask(text: string): MaskSegment[] | string {
  let entries: unknown[];
  if (text.trim().startsWith("[")) {
    try {
      entries = JSON.parse(text) as unknown[];
    } catch {
      return "the file is not JSON";
    }
  } else {
    const [head, ...lines] = text.split(/\r?\n/).filter((line) => line.trim() !== "");
    if (head?.trim() !== columns.join(",")) {
      return `the first line is not ${columns.join(",")}`;
    }
    entries = lines.map((line) => {
      const cells = line.split(",");
      return Object.fromEntries(
        columns.flatMap((column, at) => {
          const cell = (cells[at] ?? "").trim();
          return cell === "" ? [] : [[column, column === "side" ? cell : Number(cell)]];
        }),
      );
    });
  }
  const segments: MaskSegment[] = [];
  for (const [index, entry] of entries.entries()) {
    const segment = (entry ?? {}) as Record<string, unknown>;
    const numbers = columns.filter((column) => column !== "side" && segment[column] !== undefined);
    const side = segment.side ?? "both";
    if (
      !numbers.every((column) => Number.isFinite(segment[column])) ||
      !numbers.includes("start") ||
      !numbers.includes("stop") ||
      !(numbers.includes("dbc") || numbers.includes("dbm")) ||
      (side !== "both" && side !== "lower" && side !== "upper")
    ) {
      return `segment ${index + 1} is not start, stop, side and a limit`;
    }
    segments.push({ ...Object.fromEntries(numbers.map((column) => [column, segment[column]])), side } as MaskSegment);
  }
  return segments.length >= 1 && segments.length <= 16 ? segments : "a mask has 1 to 16 segments";
}

/** A row of the table: a mask segment, a spurious range or a phase noise offset. */
export type TableRow = Partial<MaskSegment> & Partial<SpurRange> & { offset?: number };

// The offsets the server takes where a phase noise measurement names none, Hz.
const default_offsets = [1e3, 1e4, 1e5, 1e6];

/** The rows of a measurement that has a table. */
export function tableRows(setting: MeasurementSetting): TableRow[] {
  if (setting.id === "phase_noise") {
    return (setting.offsets ?? default_offsets).map((offset, at) => {
      const limit = setting.offset_limits?.[at];
      return limit === null || limit === undefined ? { offset } : { offset, limit };
    });
  }
  return (setting.id === "sem" ? setting.segments : setting.ranges) ?? [];
}

/** The settings with their table's rows replaced. */
export function withRows(setting: MeasurementSetting, rows: TableRow[]): MeasurementSetting {
  if (setting.id === "phase_noise") {
    const limits = rows.map((row) => row.limit ?? null);
    return { ...setting, offsets: rows.map((row) => row.offset!), offset_limits: limits.some((limit) => limit !== null) ? limits : undefined };
  }
  return setting.id === "sem" ? { ...setting, segments: rows as MaskSegment[] } : { ...setting, ranges: rows as SpurRange[] };
}

/** The row "Add" appends: a mask goes on outwards at the last segment's width, an offset a decade further. */
export function nextRow(setting: MeasurementSetting): TableRow {
  const last = tableRows(setting).at(-1) ?? {};
  if (setting.id === "phase_noise") {
    return { offset: (last.offset ?? 100) * 10 };
  }
  if (setting.id !== "sem") {
    return { ...last };
  }
  const stop = last.stop ?? 0;
  return { ...last, start: stop, stop: stop + (stop - (last.start ?? 0)) };
}

/**
 * The CSV of a run over all ranges: comment lines for the device, the time, the overall verdict and the warnings, then
 * one row per listed spur with its range's settings, and one row for a range without any.
 *
 * @param result the run's result
 * @param device the device's display name
 * @param time when the run ended, ISO 8601
 *
 * @return the CSV text
 */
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

/** PASS, FAIL, or what a verdict without either reads. */
export function verdictText(passed: boolean | null): string {
  return passed === null ? "no verdict" : passed ? "PASS" : "FAIL";
}
