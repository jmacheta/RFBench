/** The files of an emission mask and the offset list of phase noise: pure functions. */

import { parseQuantity } from "./format";
import type { MaskSegment } from "./measure";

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

/**
 * The offsets of the phase noise's box: quantities in Hz separated by spaces or semicolons.
 *
 * @param text the box's text
 *
 * @return the offsets, or null when one is no frequency above 0
 */
export function parseOffsets(text: string): number[] | null {
  const offsets: number[] = [];
  for (const word of text.split(/[;\s]+/).filter((part) => part !== "")) {
    const parsed = parseQuantity(word, "Hz");
    if (!parsed.ok || !(parsed.value > 0)) {
      return null;
    }
    offsets.push(parsed.value);
  }
  return offsets;
}
