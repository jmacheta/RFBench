import { xHeader } from "./export";
import type { SchemaJson } from "./panel";
import type { PlotData } from "./plot";
import { levelCalibratable } from "./level";

/** `x` in Hz or dBm, `in` what the generator gave in dBm. */
export interface ResponsePoint {
  x: number;
  in: number;
  out: number;
  flags: string[];
}

export interface ResponseResult {
  sweep: "frequency" | "level";
  unit: string;
  floor: number;
  points: ResponsePoint[];
  compression: { db: number; gain_db: number; in: number; out: number } | null;
}

export interface ResponseReference {
  sweep: "frequency" | "level";
  points: ResponsePoint[];
}

/** A spectrum whose center can be set; a network analyzer has its own source. */
export function hears(schema: SchemaJson | null): boolean {
  const settable = (tag: string): boolean => (schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access !== "read");
  const swept =
    settable("spectrum.center") &&
    settable("spectrum.span") &&
    (schema?.streams ?? []).some((stream) => (stream.kind ?? "trace") === "trace" && stream.source === undefined) &&
    !(schema?.parameters ?? []).some((parameter) => parameter.tag === "vna.parameters");
  return swept || levelCalibratable(schema);
}

const gain = (point: ResponsePoint): number => point.out - point.in;

/** NaN outside the reference. */
export function referenceGain(reference: ResponsePoint[], x: number): number {
  const after = reference.findIndex((point) => point.x >= x);
  if (after < 0 || (after === 0 && reference[0].x !== x)) {
    return Number.NaN;
  }
  const right = reference[after];
  const left = reference[Math.max(after - 1, 0)];
  const share = right.x === left.x ? 0 : (x - left.x) / (right.x - left.x);
  return gain(left) + share * (gain(right) - gain(left));
}

/** The level over the frequency, the gain over the level; with a reference the gain against it. */
export function responseData(points: ResponsePoint[], sweep: "frequency" | "level", unit: string, reference: ResponseReference | null): PlotData {
  const held = reference?.sweep === sweep ? reference.points : null;
  const absolute = held === null && sweep === "frequency";
  const values = points.map((point) => (absolute ? point.out : held === null ? gain(point) : gain(point) - referenceGain(held, point.x)));
  return {
    x: Float64Array.from(points, (point) => point.x),
    xUnit: sweep === "frequency" ? "Hz" : "dBm",
    series: [{ id: absolute ? "Response" : held === null ? "Gain" : "Against the reference", unit: absolute ? unit : "dB", values: Float64Array.from(values) }],
  };
}

export function responseCsv(points: ResponsePoint[], sweep: "frequency" | "level", unit: string, reference: ResponseReference | null, about: string[]): string {
  const held = reference?.sweep === sweep ? reference.points : null;
  const x = sweep === "frequency" ? xHeader("Hz") : "level_dBm";
  const lines = [...about.map((line) => `# ${line.replace(/[\r\n]+/g, " ")}`), `${x},in_dBm,out_${unit}${held === null ? "" : ",against_reference_dB"},flags`];
  for (const point of points) {
    const against = held === null ? [] : [referenceGain(held, point.x)].map((value) => (Number.isNaN(value) ? "" : (gain(point) - value).toFixed(3)));
    lines.push([point.x, point.in, point.out, ...against, point.flags.join(" ")].join(","));
  }
  return lines.join("\n") + "\n";
}
