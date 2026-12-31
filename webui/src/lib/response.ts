import { xHeader } from "./export";
import type { PlotData } from "./plot";

/** `x` in Hz or dBm, `in` what the generator gave in dBm; `against` in dB above the reference, absent outside it. */
export interface ResponsePoint {
  x: number;
  in: number;
  out: number;
  gain: number;
  against?: number;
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

/** The level over the frequency, the gain over the level; the gain against the reference of a run that had one. */
export function responseData(points: ResponsePoint[], sweep: "frequency" | "level", unit: string, against: boolean): PlotData {
  const absolute = !against && sweep === "frequency";
  const values = points.map((point) => (absolute ? point.out : against ? (point.against ?? Number.NaN) : point.gain));
  return {
    x: Float64Array.from(points, (point) => point.x),
    xUnit: sweep === "frequency" ? "Hz" : "dBm",
    series: [{ id: absolute ? "Response" : against ? "Against the reference" : "Gain", unit: absolute ? unit : "dB", values: Float64Array.from(values) }],
  };
}

export function responseCsv(points: ResponsePoint[], sweep: "frequency" | "level", unit: string, against: boolean, about: string[]): string {
  const x = sweep === "frequency" ? xHeader("Hz") : "level_dBm";
  const lines = [...about.map((line) => `# ${line.replace(/[\r\n]+/g, " ")}`), `${x},in_dBm,out_${unit}${against ? ",against_reference_dB" : ""},flags`];
  for (const point of points) {
    const column = against ? [point.against?.toFixed(3) ?? ""] : [];
    lines.push([point.x, point.in, point.out, ...column, point.flags.join(" ")].join(","));
  }
  return lines.join("\n") + "\n";
}
