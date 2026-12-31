import { axisValues, axisScale, magnitudeDb, roundedRange, scaleFrequency, type Failing, type LimitPiece } from "./plot";
import { levelRange, niceRange, type Range } from "./axis";
import { formatQuantity } from "./format";
import { failingOf, limitPieces, lineShift, sampleLimitLine } from "./limits";
import { measureOfFrame, speed_of_light, type MeasureHeader, type StreamSettings, type Readout, type TimeDomainReadout } from "./measure";
import type { DecodedFrame } from "./protocol";
import { plotX } from "./readout";
import { drawnMemories, drawnTraces, holds, type DrawnMemory } from "./traces";
import { buildLines, curveNotice, delayRange, isTransmission, memoryLines as linesOfMemory, timeAxis, timeResponse, type Format, type Line } from "./vna";

export interface VnaInput {
  frame: DecodedFrame;
  format: Format;
  unwrap: boolean;
  timeDistance: boolean;
  timeDb: boolean;
  channels: string[];
  shown: string[]; // the channels of this tile
  settings: StreamSettings;
  hidden: number[];
  memories: Parameters<typeof drawnMemories>[0];
  lineShown: (id: string) => boolean;
  readouts: Readout[];
}

export interface GateArt {
  start: number;
  stop: number;
  notch: boolean;
}

export interface FaultArt {
  x: number;
  label: string;
}

export interface LimitArt {
  id: string;
  values: number[];
  pieces: LimitPiece[];
  failing?: Failing;
}

export interface RippleArt {
  id: string;
  label: string;
  bands: { from: number; to: number; passed: boolean | null }[];
}

export interface VnaScene {
  xValues: Float64Array;
  xUnit: string;
  /** The values stay in s or m; only the ticks and the label take the prefix. */
  timeAxisScale: { factor: number; unit: string };
  lines: Line[];
  memoryLines: Line[];
  memories: string[]; // the drawn memory traces' names
  memoryNames: { name: string; x: number; y: number }[]; // where a memory's line ends
  units: { y: string; y2: string };
  missing: string;
  markerPoints: { id: string; x: number }[];
  limitArt: LimitArt[];
  rippleArt: RippleArt[];
  gateArt: GateArt | null;
  faultArt: FaultArt[];
  fit: () => { y: Range | null; y2: Range | null };
}

/** t·vf·c/2 for a reflection, t·vf·c for a transmission */
function distanceFactor(input: VnaInput): number {
  if (!input.timeDistance) {
    return 1;
  }
  const vf = input.settings.time_domain?.velocity_factor ?? 1;
  return (vf * speed_of_light) / (isTransmission(input.shown[0] ?? "") ? 1 : 2);
}

function gateArtOf(input: VnaInput, header: MeasureHeader | null): GateArt | null {
  const gate = header?.time_gate;
  if (gate === null || gate === undefined) {
    return null;
  }
  return { start: gate.start * distanceFactor(input), stop: gate.stop * distanceFactor(input), notch: input.settings.time_domain?.gate?.type === "notch" };
}

function faultArtOf(input: VnaInput, xUnit: string, time: TimeDomainReadout, live: { source: string; index: number }[]): FaultArt[] {
  const marks: FaultArt[] = [];
  const vf = input.settings.time_domain?.velocity_factor ?? 1;
  for (const { source: id, index } of live) {
    const list = time.faults[index] ?? [];
    // The server's fault distance is t·vf·c/2; distanceFactor is 1 in time mode, so it cannot serve here.
    const rule = (vf * speed_of_light) / (isTransmission(id) ? 1 : 2);
    for (const fault of list) {
      const x = input.timeDistance ? fault.distance : fault.distance / rule;
      marks.push({ x, label: formatQuantity(x, xUnit, 4) });
    }
  }
  return marks;
}

/** The same resolution as the server's `read_channel`. */
function ruleChannel({ settings, channels }: VnaInput, channel: string | undefined, traceNo: number | undefined): string {
  if (channel !== undefined && channel !== "") {
    return channel;
  }
  const source = settings.traces.find((candidate) => candidate.id === (traceNo ?? 1))?.source ?? "";
  return source === "" ? (channels[0] ?? "") : source;
}

/** Stable from frame to frame; the group delay reads only the points within 30 dB of the peak. */
function rangesOf({ frame, format: shownFormat, unwrap: unwrapped, timeDb, channels, settings }: VnaInput, drawn: Line[]): ReturnType<VnaScene["fit"]> {
  // A drawn limit line has trace 0, so it finds none.
  const live = drawnTraces(frame, settings.traces, [], channels);
  const magnitudesOf = (line: Line | undefined): Float64Array | null => {
    const index = live.find((trace) => trace.id === line?.trace)?.index;
    return index === undefined ? null : magnitudeDb(frame.channels[index].values);
  };
  const on = (scale: "y" | "y2"): Float64Array[] => drawn.filter((line) => line.scale === scale).map((line) => line.values);
  // An unwrapped phase walks wherever noise takes it: only the points near the peak count.
  const phaseRange = (values: Float64Array[]) => (unwrapped ? atLeast(roundedRange(values.map((line, index) => overNoise(line, index)), 90), 180) : { min: -180, max: 180 });
  const overNoise = (values: Float64Array, index: number): Float64Array => {
    const magnitudes = magnitudesOf(drawn.filter((line) => line.unit === "°")[index]);
    if (magnitudes === null) {
      return values;
    }
    const peak = magnitudes.reduce((top, value) => Math.max(top, value), -Infinity);
    return values.map((value, at) => (magnitudes[at] >= peak - 30 ? value : Number.NaN));
  };
  // At least 40 dB, so a flat trace does not fill the plot with its ripple.
  const decibels = (values: Float64Array[]): Range | null => {
    const range = roundedRange(values, 10);
    return range === null ? null : levelRange(range.min, range.max, 40);
  };
  switch (shownFormat) {
    case "logmag":
    case "returnloss":
      return { y: decibels(on("y")), y2: null };
    case "magphase":
      return { y: decibels(on("y")), y2: phaseRange(on("y2")) };
    case "phase":
      return { y: phaseRange(on("y")), y2: null };
    case "vswr": {
      const top = roundedRange(on("y"), 1)?.max ?? 2;
      return { y: { min: 1, max: Math.min(Math.max(top, 2), 10) }, y2: null };
    }
    case "delay": {
      let range: { min: number; max: number } | null = null;
      drawn.forEach((line) => {
        const magnitudes = magnitudesOf(line);
        const own = magnitudes === null ? null : delayRange(line.values, magnitudes);
        if (own !== null) {
          range = range === null ? own : { min: Math.min(range.min, own.min), max: Math.max(range.max, own.max) };
          return;
        }
        for (const value of line.values) {
          if (Number.isFinite(value)) {
            range = range === null ? { min: value, max: value } : { min: Math.min(range.min, value), max: Math.max(range.max, value) };
          }
        }
      });
      return { y: range === null ? null : niceRange(atLeast(range, 10)), y2: null }; // at least 10 ns
    }
    case "time": {
      // The margin keeps the axis still on a noisy trace.
      let range: { min: number; max: number } | null = null;
      for (const values of on("y")) {
        for (const value of values) {
          if (Number.isFinite(value)) {
            range = range === null ? { min: value, max: value } : { min: Math.min(range.min, value), max: Math.max(range.max, value) };
          }
        }
      }
      if (range === null) {
        return { y: null, y2: null };
      }
      const margin = (range.max - range.min) * 0.1 || 1;
      const fitted = { min: Math.min(range.min, 0), max: range.max + margin };
      return { y: niceRange(atLeast(fitted, timeDb ? 40 : 0.1)), y2: null };
    }
  }
}

function atLeast<R extends Range | null>(range: R, span: number): R {
  if (range === null || range.max - range.min >= span) {
    return range;
  }
  const middle = (range.min + range.max) / 2;
  return { min: middle - span / 2, max: middle + span / 2 } as R;
}


/** "" for magnitude with phase: it mixes two scales. */
function limitFormatOf(shownFormat: Format): string {
  if (shownFormat === "magphase") {
    return "";
  }
  return shownFormat === "vswr" ? "swr" : shownFormat;
}

/** A delay line is in seconds, the view in nanoseconds. */
function limitArtOf(input: VnaInput, xValues: Float64Array, xUnit: string): LimitArt[] {
  const { frame: current, format, settings, shown } = input;
  const wanted = limitFormatOf(format);
  if (wanted === "") {
    return [];
  }
  const header = measureOfFrame(current);
  const out: LimitArt[] = [];
  for (const line of settings.limits ?? []) {
    if ((line.format ?? "logmag") !== wanted || !input.lineShown(line.id)) {
      continue;
    }
    if (!shown.includes(ruleChannel(input, line.channel, line.trace_no))) {
      continue;
    }
    const entry = header?.limits?.lines.find((candidate) => candidate.id === line.id);
    const shift = lineShift(line, entry);
    if (shift === null) {
      continue;
    }
    const values = sampleLimitLine(line, xValues, xUnit, ...shift);
    out.push({
      id: line.id,
      failing: failingOf(entry, xUnit),
      values: format === "delay" ? values.map((value) => value * 1e9) : values,
      pieces: limitPieces(line, entry, xUnit, shift[0]),
    });
  }
  return out;
}

function rippleArtOf(input: VnaInput, xUnit: string): RippleArt[] {
  const { frame: current, format, settings, shown } = input;
  const wanted = limitFormatOf(format);
  if (wanted === "") {
    return [];
  }
  const header = measureOfFrame(current);
  return (settings.ripple ?? []).flatMap((table) => {
    if ((table.format ?? "logmag") !== wanted) {
      return [];
    }
    if (!shown.includes(ruleChannel(input, undefined, table.trace_no))) {
      return [];
    }
    const result = header?.ripple?.tables.find((candidate) => candidate.id === table.id);
    return [{
      id: table.id,
      label: table.name === undefined || table.name === "" ? table.id : table.name,
      bands: table.bands.map((band, index) => ({ from: plotX(band.f1, xUnit), to: plotX(band.f2, xUnit), passed: result?.bands?.[index]?.passed ?? null })),
    }];
  });
}

/** Only the server computes a delay or an unwrapped phase. */
function curveNoticeOf({ format, unwrap }: VnaInput, header: MeasureHeader | null, live: { name: string; index: number }[], drawn: DrawnMemory[]): string {
  const delay = format === "delay";
  if (!delay && !(unwrap && (format === "phase" || format === "magphase"))) {
    return "";
  }
  const key = delay ? "delay" : "unwrap";
  const traces = [...live.map(({ name, index }) => ({ name, values: header?.[key]?.[index] })), ...drawn.map((memory) => ({ name: memory.name, values: measureOfFrame(memory.frame)?.[key]?.[0] }))];
  return curveNotice(traces, delay);
}

type Drawn = Omit<VnaScene, "units" | "fit">;

/** Markers, memories, limit lines and ripple bands live on the frequency axis. */
function timeScene(input: VnaInput, header: MeasureHeader | null, time: TimeDomainReadout, live: { id: number; name: string; index: number; source: string }[]): Drawn {
  const { timeDistance, timeDb } = input;
  const xValues = Float64Array.from(timeAxis(time, input.shown[0] ?? "", timeDistance), (value) => (typeof value === "number" ? value : Number.NaN));
  const xUnit = timeDistance ? "m" : "s";
  return {
    xValues,
    xUnit,
    timeAxisScale: axisScale(xValues, xUnit),
    lines: live.flatMap(({ id, name, index }) =>
      time.channels[index] == null ? [] : [{ trace: id, color: id, name, label: name, scale: "y" as const, unit: timeDb ? "dB" : "", values: timeResponse(time, index, timeDb) }],
    ),
    memoryLines: [],
    memories: [],
    memoryNames: [],
    missing: "",
    markerPoints: [],
    limitArt: [],
    rippleArt: [],
    gateArt: gateArtOf(input, header),
    faultArt: faultArtOf(input, xUnit, time, live),
  };
}

function frequencyScene(input: VnaInput, header: MeasureHeader | null, live: { id: number; name: string; index: number }[]): Drawn {
  const { frame, format, unwrap, channels, shown, settings } = input;
  const scaled = scaleFrequency(axisValues(frame.header.x), frame.header.x.unit ?? "");
  const xValues = Float64Array.from(scaled.values);
  const xUnit = scaled.unit;
  const drawn = drawnMemories(input.memories, frame, settings.traces, channels).filter((memory) => shown.includes(memory.source));
  const memoryLines = drawn.flatMap((memory) => linesOfMemory(memory, format, unwrap));
  return {
    xValues,
    xUnit,
    timeAxisScale: { factor: 1, unit: "" },
    lines: buildLines(frame, format, live, unwrap, header?.delay ?? null, header?.unwrap ?? null),
    memoryLines,
    memories: drawn.map((memory) => memory.name),
    memoryNames: drawn.flatMap((memory) => {
      const line = memoryLines.find((candidate) => candidate.memory === memory);
      return line === undefined ? [] : [{ name: memory.name, x: xValues[line.values.length - 1] ?? 0, y: line.values[line.values.length - 1] ?? 0 }];
    }),
    missing: curveNoticeOf(input, header, live, drawn),
    markerPoints: input.readouts.flatMap((readout) => {
      if (!readout.found || readout.x === undefined || !shown.includes(readout.channel)) {
        return [];
      }
      const setting = settings.markers.find((marker) => marker.id === readout.id);
      if (readout.memory !== undefined && !drawn.some((memory) => holds(memory, setting, channels))) {
        return [];
      }
      return [{ id: readout.id, x: plotX(readout.x, xUnit) }];
    }),
    limitArt: limitArtOf(input, xValues, xUnit),
    rippleArt: rippleArtOf(input, xUnit),
    gateArt: null,
    faultArt: [],
  };
}

/** What an S-parameter plot shows of one frame. */
export function vnaScene(input: VnaInput): VnaScene {
  const { frame, format, channels, shown } = input;
  const header = measureOfFrame(frame);
  const live = drawnTraces(frame, input.settings.traces, input.hidden, channels).filter((trace) => shown.includes(trace.source));
  const time = format === "time" ? (header?.time_domain ?? null) : null;
  const drawn = time === null ? frequencyScene(input, header, live) : timeScene(input, header, time, live);
  // A line above the trace still shows.
  const ranged: Line[] = [...drawn.lines, ...drawn.limitArt.map((line) => ({ trace: 0, color: 0, name: line.id, label: line.id, scale: "y" as const, unit: "", values: Float64Array.from(line.values) }))];
  return {
    ...drawn,
    units: {
      y: ranged.find((line) => line.scale === "y")?.unit || (format === "time" ? (input.timeDb ? "dB" : "") : (ranged[0]?.unit ?? "")),
      y2: ranged.find((line) => line.scale === "y2")?.unit ?? "",
    },
    fit: () => rangesOf(input, ranged),
  };
}
