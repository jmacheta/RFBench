/** What the plot's corner and provenance line say. */

import { formatParts, formatSI, formatValue, levelNumber, levelText, numberText, readoutParts, readoutText } from "./format";
import type { SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";
import { type TraceSetting, type MarkerSetting, type PointFormats, type Readout, type MeasureHeader, measureOfFrame, type MemoryNote, type CornerRow } from "./measure";

/** `T1 average 7/10`, `T2 max hold 12 of 14 sweeps`, `T3 view`, then `on device average`. */
export function measureSegments(measure: MeasureHeader | null, name = (id: number): string => `T${id}`): string[] {
  if (measure === null) {
    return [];
  }
  const segments: string[] = [];
  for (const entry of measure.traces) {
    const missed = entry.sweeps > entry.count;
    switch (entry.mode) {
      case "average": {
        let text = `${name(entry.id)} average ${Math.min(entry.count, entry.average_count)}/${entry.average_count}`;
        if (missed) {
          text += `, ${entry.sweeps - entry.count} sweeps missed`;
        }
        segments.push(text);
        break;
      }
      case "max_hold":
      case "min_hold": {
        const hold = entry.mode === "max_hold" ? "max hold" : "min hold";
        segments.push(
          missed ? `${name(entry.id)} ${hold} ${entry.count} of ${entry.sweeps} sweeps` : `${name(entry.id)} ${hold} ${entry.count} ${entry.count === 1 ? "sweep" : "sweeps"}`,
        );
        break;
      }
      case "view":
        segments.push(`${name(entry.id)} view`);
        break;
      case "clear_write":
      case "blank":
        break; // a clear_write trace does not process and a blank one carries no entry
    }
  }
  if (measure.device_trace_mode !== undefined) {
    segments.push(`on device ${measure.device_trace_mode.replace("_", " ")}`);
  }
  if (measure.level_offset !== undefined) {
    segments.push(`level offset ${numberText(measure.level_offset)} dB`);
  }
  const chain = measure.transducers;
  if (chain !== null && chain !== undefined) {
    segments.push(`transducers ${chain.factors.map((factor) => factor.name).join(", ")}`, ...chain.warnings);
  }
  segments.push(...(measure.deembed?.warnings ?? []));
  return segments;
}

export function calibrationText(frame: DecodedFrame, schema: SchemaJson): string[] {
  const provenance = frame.header.provenance;
  const texts: string[] = [];
  for (const parameter of schema.parameters ?? []) {
    if (parameter.tag === "vna.calibration" && provenance[parameter.id] !== undefined) {
      texts.push(`calibration ${formatValue(provenance[parameter.id])}`);
    }
    if (parameter.tag === "correction.transducer" && parameter.type === "boolean" && provenance[parameter.id] === true) {
      const prefix = parameter.id.slice(0, parameter.id.lastIndexOf("."));
      const select = (schema.parameters ?? []).find((other) => other.tag === "correction.transducer" && other.type === "choice" && other.id.startsWith(`${prefix}.`));
      const chosen = select === undefined ? undefined : provenance[select.id];
      const label = select?.choices?.find((choice) => choice.id === chosen)?.label ?? (chosen === undefined ? "" : formatValue(chosen));
      texts.push(label === "" ? "transducer on" : `transducer ${label}`);
    }
  }
  if (frame.header.uncalibrated) {
    texts.push("uncalibrated");
  }
  return texts;
}

/** `12:03:44`, or "" without a valid time */
export function clockOf(frame: DecodedFrame): string {
  const time = new Date(frame.header.time);
  return Number.isNaN(time.getTime()) ? "" : time.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

/** "" for a device's trace */
function rbwOfFft(frame: DecodedFrame): string {
  const rbw = frame.header.provenance["fft.rbw"];
  if (typeof rbw !== "number") {
    return "";
  }
  const parts = formatSI(rbw, "Hz");
  return `RBW ${parts.mantissa} ${parts.unit}`;
}

export function provenanceLine(frame: DecodedFrame, schema: SchemaJson, memories: MemoryNote[] = [], name?: (id: number) => string): string {
  const sweep = frame.header.device_sweep_count ?? frame.header.sequence;
  const shown = memories.map((memory) => {
    const clock = clockOf(memory.frame);
    return clock === "" ? memory.name : `${memory.name} · ${clock}`;
  });
  return [clockOf(frame), `sweep ${sweep}`, rbwOfFft(frame), ...measureSegments(measureOfFrame(frame), name), ...shown, ...calibrationText(frame, schema)]
    .filter((part) => part !== "")
    .join(" · ");
}

/** the prefixes the plot scales a Hz axis to (lib/plot.ts) */
const x_factors: Record<string, number> = { kHz: 1e3, MHz: 1e6, GHz: 1e9 };

export function plotX(x: number, plotUnit: string): number {
  return x / (x_factors[plotUnit] ?? 1);
}

export function frameX(x: number, plotUnit: string): number {
  return x * (x_factors[plotUnit] ?? 1);
}

/** A complex value reads as its magnitude in dB, as the plot draws it. */
export function plotLevel(y: Readout["y"]): number | null {
  if (y === undefined) {
    return null;
  }
  if (typeof y === "number") {
    return y;
  }
  return 10 * Math.log10(y.re * y.re + y.im * y.im);
}

/** `inf` and `-inf` become the infinities, anything else NaN. */
export function formatNumber(value: number | string | undefined): number {
  if (typeof value === "number") {
    return value;
  }
  return value === "inf" ? Infinity : value === "-inf" ? -Infinity : NaN;
}

export function cornerNumber(value: number, digits = 2): string {
  if (Number.isFinite(value)) {
    return numberText(value.toFixed(digits));
  }
  return value === Infinity ? "∞" : value === -Infinity ? "−∞" : "—";
}

/** R and the L or C in series or in parallel that have the point's impedance. */
function lumped(num: (key: keyof PointFormats) => number, series: boolean, omega: number): { y: string; yu: string } {
  const resistance = series ? num("z_r") : 1 / num("g");
  const reactive = series ? num("z_x") : num("b");
  if (!Number.isFinite(reactive) || !(omega > 0)) {
    return { y: "—", yu: "" };
  }
  const inductive = reactive > 0 === series;
  const part = formatParts(inductive === series ? Math.abs(reactive) / omega : 1 / (omega * Math.abs(reactive)), inductive ? "H" : "F", 4);
  return { y: `${cornerNumber(resistance)} Ω ${series ? "+" : "∥"} ${part.mantissa}`, yu: part.unit };
}

/** The server's `formats` of the point, or those `markersOnChannel` derives for another channel. */
function complexCorner(formats: PointFormats | null | undefined, format: string | undefined, frequency: number): { y: string; yu: string } {
  if (formats === null || formats === undefined) {
    return { y: "—", yu: "" };
  }
  const num = (key: keyof PointFormats): number => formatNumber(formats[key]);
  switch (format) {
    case "phase":
      return { y: cornerNumber(num("phase"), 1), yu: "°" };
    case "vswr":
      return { y: cornerNumber(num("swr")), yu: "" };
    case "returnloss":
      return { y: cornerNumber(num("rl")), yu: "dB" };
    case "delay": {
      const seconds = num("delay");
      if (!Number.isFinite(seconds)) {
        return { y: "—", yu: "" };
      }
      const parts = formatParts(seconds, "s");
      return { y: parts.mantissa, yu: parts.unit };
    }
    case "smith": {
      const z = { r: num("z_r"), x: num("z_x") };
      return Number.isFinite(z.r) && Number.isFinite(z.x)
        ? { y: `${cornerNumber(z.r)} ${z.x < 0 ? "−" : "+"} j${cornerNumber(Math.abs(z.x))}`, yu: "Ω" }
        : { y: "∞", yu: "Ω" };
    }
    case "smith_series":
    case "smith_parallel":
      return lumped(num, format === "smith_series", 2 * Math.PI * frequency);
    case "smith_z_mag":
      return { y: cornerNumber(num("z_mag")), yu: "Ω |Z|" };
    case "smith_y": {
      const y = { g: num("g") * 1000, b: num("b") * 1000 };
      return Number.isFinite(y.g) && Number.isFinite(y.b)
        ? { y: `${cornerNumber(y.g)} ${y.b < 0 ? "−" : "+"} j${cornerNumber(Math.abs(y.b))}`, yu: "mS" }
        : { y: "∞", yu: "mS" };
    }
    case "smith_y_mag":
      return { y: cornerNumber(num("y_mag") * 1000), yu: "mS |Y|" };
    case "polar":
      return { y: cornerNumber(num("mag"), 4), yu: `∠ ${cornerNumber(num("phase"), 1)}°` };
    default:
      return { y: cornerNumber(num("logmag")), yu: `dB ∠ ${cornerNumber(num("phase"), 1)}°` };
  }
}

/** The server's `dy` is a plain difference for a unit without a power scale. */
const deltaUnit = (readout: Readout): string => (typeof readout.y === "object" || /^(dB|[WV]$)/.test(readout.unit) ? "dB" : readout.unit);

export function cornerRows(readouts: Readout[], xUnit: string, activeId: string, step: number, format?: string): CornerRow[] {
  return readouts.map((readout) => {
    const base = { id: readout.id, active: readout.id === activeId, found: readout.found };
    if (!readout.found) {
      const warnings = readout.warnings.join("; ");
      return { ...base, x: "", xu: "", y: "", yu: "", delta: "", extra: "", warn: "", note: warnings === "" ? "not found" : `not found — ${warnings}` };
    }
    const x = readoutParts(readout.x ?? 0, xUnit, step);
    let y = "";
    let yu = readout.unit;
    if (typeof readout.y === "number") {
      y = levelNumber(readout.y, readout.unit);
    } else if (readout.y !== undefined) {
      const complex = complexCorner(readout.formats, format, xUnit === "Hz" ? (readout.x ?? 0) : 0);
      y = complex.y;
      yu = complex.yu;
    }
    const delta =
      readout.dx !== undefined && readout.dy !== undefined
        ? `Δ ${readoutText(readout.dx, xUnit, step)} / ${levelText(readout.dy, deltaUnit(readout))}`
        : "";
    const si = (value: number): string => readoutText(value, xUnit, step);
    const extra =
      readout.left !== undefined && readout.right !== undefined && readout.bandwidth !== undefined
        ? `${si(readout.left)} – ${si(readout.right)}, BW ${si(readout.bandwidth)}`
        : readout.noise !== undefined
          ? levelText(readout.noise, readout.noise_unit ?? "")
          : "";
    return { ...base, x: x.mantissa, xu: x.unit, y, yu, delta, extra, warn: readout.warnings.join("; "), note: "" };
  });
}

/** By `channel`, else the delivered channel of its trace, else the first with the trace's source: a blank trace is not delivered. */
export function readoutChannelIndex(
  readout: Readout,
  setting: MarkerSetting | undefined,
  channelIds: string[],
  header: MeasureHeader | null,
  traces: TraceSetting[],
  firstChannel: string,
): number | null {
  if (!readout.found || (setting?.memory ?? 0) > 0) {
    return null;
  }
  if (setting?.channel !== undefined && setting.channel !== "") {
    return channelIds.includes(setting.channel) ? channelIds.indexOf(setting.channel) : null;
  }
  const traceNo = setting?.trace_no ?? 1;
  const entry = header?.traces.findIndex((candidate) => candidate.id === traceNo) ?? -1;
  if (entry >= 0) {
    return entry;
  }
  const source = traces.find((trace) => trace.id === traceNo)?.source ?? firstChannel;
  return channelIds.includes(source) ? channelIds.indexOf(source) : null;
}
