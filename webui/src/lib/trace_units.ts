import type { Range } from "./axis";
import { axisSetting } from "./axis";
import { failingOf, limitPieces, sampleLimitLine } from "./limits";
import { measureOfFrame, type LimitSetting, type MarkerSetting, type Readout, type StreamSettings } from "./measure";
import { artOf, measurementOf, type MeasurementArt } from "./measurement";
import type { JsonValue, SchemaJson, TableValue } from "./panel";
import { axisValues, channelValues, defaultLevelAxis, frameToPlotData, tablePoints, type PlotData, type PlotMarker, type PlotPoint, type PlotSeries, type PlotUnit } from "./plot";
import type { DecodedFrame } from "./protocol";
import { plotLevel, plotX, readoutChannelIndex } from "./readout";
import { runArt, runPoints, type RunStatus } from "./run";
import { drawnMemories, drawnTraces, holds, mathApplied, memoryDash, type DrawnMemory } from "./traces";

export interface TraceInput {
  frame: DecodedFrame;
  schema: SchemaJson;
  values: Record<string, JsonValue | undefined>;
  settings: Record<string, JsonValue>; // the tile's
  traceSettings: StreamSettings;
  hidden: number[];
  memories: Parameters<typeof drawnMemories>[0];
  channels: string[];
  frameXUnit: string;
  run: RunStatus | null;
  logFrequency: boolean;
  peakTables: (TableValue & { final: boolean })[];
  displayLine: number | undefined;
  lineShown: (id: string) => boolean;
  levelOffset: number | null;
  deviceLevel: Range | null;
  underlayAxis: Range | null;
  hold: (key: string, shown: string, complete: boolean, fit: () => Range | null) => Range | null;
  /** The level axis of a run, held over its sweeps. */
  runRange: (values: number[]) => Range | null;
}

/** The plots of one trace frame, and the memory traces in them. */
export function traceUnits(input: TraceInput): { units: PlotUnit[]; memories: DrawnMemory[] } {
  const { frame: current, schema, settings, traceSettings, channels, frameXUnit, run, peakTables } = input;
  const data = frameToPlotData(current);
  if (data === null) {
    return { units: [], memories: [] };
  }
  const layout = settings.trace_layout === "split" ? "split" : "overlay";
  const firstChannel = channels[0] ?? "";
  const header = measureOfFrame(current);
  const drawn = drawnMemories(input.memories, current, traceSettings.traces, channels);
  const entries = header?.traces ?? [];
  const channelIds = data.series.map((series) => series.id);
  const live = drawnTraces(current, traceSettings.traces, input.hidden, channels);
  const readouts = header?.markers ?? [];
  const markerSettings = traceSettings.markers;
  const xs = axisValues(current.header.x);
  // A split plot draws it only at the trace the measurement reads: the lowest-numbered one not blank.
  const art = run === null ? artOf(measurementOf(header)) : runArt(run);
  const marks = run === null ? null : runPoints(run);
  const firstTrace = header?.traces[0]?.id;
  const displayLine = input.displayLine;
  const plotArt = (drawn: boolean): MeasurementArt | null => {
    if (art === null || !drawn) {
      return null;
    }
    return {
      bands: art.bands.map((band) => ({ from: plotX(band.from, data.xUnit), to: plotX(band.to, data.xUnit) })),
      lines: art.lines.map((line) => ({ x: plotX(line.x, data.xUnit) })),
      hlines: art.hlines?.map((hline) => ({ y: hline.y, dashed: hline.dashed })),
      segments: art.segments?.map((segment) => ({ ...segment, from: plotX(segment.from, data.xUnit), to: plotX(segment.to, data.xUnit) })),
      marks: art.marks.map((mark) => ({ x: plotX(mark.x, data.xUnit), y: mark.y, label: mark.label })),
    };
  };

  const logX = input.logFrequency ? ("window" as const) : undefined;
  const peaksOn = (lines: typeof live): PlotPoint[] =>
    frameXUnit !== "Hz" ? [] : (marks ?? tablePoints(peakTables, channels, lines.map((line) => line.source))).map((point) => ({ ...point, x: plotX(point.x, data.xUnit) }));

  const points = (keeps: (readout: Readout, setting: MarkerSetting | undefined, channelIndex: number | null) => boolean): PlotMarker[] =>
    readouts.flatMap((readout) => {
      const setting = markerSettings.find((marker) => marker.id === readout.id);
      if (!readout.found || readout.x === undefined) {
        return [];
      }
      const y = plotLevel(readout.y);
      if (y === null) {
        return [];
      }
      const channelIndex = readoutChannelIndex(readout, setting, channelIds, header, traceSettings.traces, firstChannel);
      if (!keeps(readout, setting, channelIndex)) {
        return [];
      }
      const ends = readout.left !== undefined && readout.right !== undefined ? { left: plotX(readout.left, data.xUnit), right: plotX(readout.right, data.xUnit) } : {};
      return [{ id: readout.id, x: plotX(readout.x, data.xUnit), y, noise: readout.noise, noise_unit: readout.noise_unit, ...ends }];
    });

  const memoryDrawn = (readout: Readout, setting: MarkerSetting | undefined): boolean =>
    readout.memory === undefined || drawn.some((memory) => holds(memory, setting, channels));

  const liveSeries = (lines: typeof live): PlotSeries[] =>
    lines.flatMap(({ id, name, index }) => (data.series[index] === undefined ? [] : [{ ...data.series[index], color: id, name }]));

  const memorySeries = (memories: DrawnMemory[]): PlotSeries[] =>
    memories.map(({ id, slot, name, frame: file }) => ({ id: name, unit: file.channels[0].unit, values: channelValues(file.channels[0]), dash: memoryDash(slot), color: id }));

  /** null when the reference is missing: the line is not drawn then */
  const referenceShift = (line: LimitSetting): { x: number; y: number } | null => {
    if (line.relative !== true) {
      return { x: 0, y: 0 };
    }
    if (line.reference === "ref_level") {
      if ((header?.transducers ?? null) !== null) {
        return null; // the reference level does not include the transducers
      }
      const parameter = (schema.parameters ?? []).find((candidate) => candidate.tag === "spectrum.ref_level");
      const value = parameter === undefined ? undefined : input.values[parameter.id];
      return typeof value === "number" ? { x: 0, y: value + (input.levelOffset ?? 0) + (header?.level_offset ?? 0) } : null;
    }
    // The server skips a marker on another channel than the line's target.
    const target = line.channel ?? entries.find((entry) => entry.id === (line.trace_no ?? 1))?.source ?? "";
    const readout = readouts.find((candidate) => candidate.id === line.reference && candidate.found && candidate.channel === target);
    const level = readout === undefined || readout.x === undefined ? null : plotLevel(readout.y);
    return level === null ? null : { x: readout?.x ?? 0, y: level };
  };

  /** The verdict is the server's. */
  const limitSeries = (keeps: (line: LimitSetting) => boolean): PlotSeries[] =>
    (traceSettings.limits ?? []).flatMap((line) => {
      if (!input.lineShown(line.id) || !keeps(line)) {
        return [];
      }
      const shift = referenceShift(line);
      if (shift === null) {
        return [];
      }
      const entry = header?.limits?.lines.find((candidate) => candidate.id === line.id);
      const failing = failingOf(entry, data.xUnit);
      return [{ id: `line:${line.id}`, unit: data.series[0]?.unit ?? "", values: Float64Array.from(sampleLimitLine(line, data.x, data.xUnit, shift.x, shift.y)), dash: [6, 4], pieces: limitPieces(line, entry, data.xUnit, shift.x), failing }];
    });

  const names = (unitData: PlotData): { name: string; x: number; y: number }[] =>
    drawn.flatMap((memory) => {
      const series = unitData.series.find((candidate) => candidate.id === memory.name);
      if (series === undefined) {
        return [];
      }
      const last = series.values.length - 1;
      return [{ name: memory.name, x: unitData.x[last] ?? 0, y: series.values[last] ?? 0 }];
    });

  // The first complete sweep's range is held, so the axis does not move from sweep to sweep.
  const axisFor = (key: string, unitData: PlotData, lines: typeof live): Range | null => {
    const unit = unitData.series[0]?.unit ?? "";
    const own = axisSetting(settings, key, unit);
    if (own !== null && own !== "auto") {
      return own;
    }
    if (settings.autoscale === true) {
      return null;
    }
    if (run !== null) {
      return input.runRange(unitData.series.flatMap((series) => Array.from(series.values)));
    }
    if (input.underlayAxis !== null) {
      return input.underlayAxis;
    }
    // Corrected values and a math result have a unit and a level of their own.
    const maths = traceSettings.traces.filter((trace) => lines.some((line) => line.id === trace.id) && mathApplied(trace, header)).map((trace) => `${trace.id}${trace.math}`);
    const chain = header?.transducers ?? null;
    if (input.deviceLevel !== null && chain === null && maths.length === 0) {
      // the reference level is in dBFS: a calibrated trace stands `levelOffset` above it
      const moved = (unit === "dBm" ? (input.levelOffset ?? 0) : 0) + (header?.level_offset ?? 0);
      return { min: input.deviceLevel.min + moved, max: input.deviceLevel.max + moved };
    }
    const shownWindow = [unit, unitData.xUnit, unitData.x[0], unitData.x[unitData.x.length - 1], chain?.revision, header?.level_offset, ...maths].join(":");
    return input.hold(key, shownWindow, current.header.complete !== false, () => defaultLevelAxis(unitData));
  };

  const overlayUnit = (): PlotUnit => {
    const unitData: PlotData = { x: data.x, xUnit: data.xUnit, series: [...liveSeries(live), ...memorySeries(drawn), ...limitSeries(() => true)] };
    return { key: "overlay", noDots: run !== null, data: unitData, axis: axisFor("overlay", unitData, live), markers: points(memoryDrawn), displayLine, art: plotArt(true), memoryNames: names(unitData), xs, readouts, logX, points: peaksOn(live) };
  };

  if (layout === "overlay" || live.length === 0) {
    return { units: [overlayUnit()], memories: drawn };
  }
  const units = live.map((line) => {
    const limits = limitSeries((limit) => (limit.channel === undefined || limit.channel === "" ? (limit.trace_no ?? 1) === line.id : limit.channel === line.source));
    const unitData: PlotData = { x: data.x, xUnit: data.xUnit, series: [...liveSeries([line]), ...memorySeries(drawn.filter((memory) => memory.id === line.id)), ...limits] };
    return {
      key: `split-${line.id}`,
      noDots: run !== null,
      trace: line.id,
      data: unitData,
      axis: axisFor(`split-${line.id}`, unitData, [line]),
      markers: points((readout, setting, channelIndex) =>
        readout.memory !== undefined ? drawn.some((memory) => memory.id === line.id && holds(memory, setting, channels)) : channelIndex === line.index,
      ),
      displayLine,
      art: plotArt(firstTrace === undefined ? line === live[0] : line.id === firstTrace),
      memoryNames: names(unitData),
      xs,
      readouts,
      logX,
      points: peaksOn([line]),
    };
  });
  return { units, memories: drawn };
}
