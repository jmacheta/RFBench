<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import uPlot from "uplot";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { axisValues, channelValues, frameToPlotData, isStale, levelAxis, plotProvenance, stableLevelAxis, defaultLevelAxis, type PlotData, type PlotMarker, type PlotPoint, type PlotSeries, type PlotUnit, frameStep, tablePoints } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { cornerRows, plotLevel, plotX, readoutChannelIndex } from "./lib/readout";
  import { measureOfFrame, type LimitCorner, type LimitSetting, type MarkerSetting, type Readout } from "./lib/measure";
  import { failingOf, limitPieces, sampleLimitLine, worstLimit } from "./lib/limits";
  import { placeMarker } from "./lib/markers";
  import { artOf, headlineOf, measurementOf, type MeasurementArt } from "./lib/measurement";
  import { writableParameter } from "./lib/rendered";
  import { measureOf } from "./lib/measure.svelte";
  import type { KeyAction } from "./lib/keys";
  import { applies, dataKind } from "./lib/data_kind";
  import { levelsOfChannel, type Levels, type MenuItem } from "./lib/menu";
  import PlotMenu from "./PlotMenu.svelte";
  import TracePlot from "./TracePlot.svelte";
  import { plannedRun, resultFrame, resultRange, runArt, runPoints, runSpan, underWay } from "./lib/run";
  import type { Underlay } from "./lib/spectral2d";
  import Divider from "./Divider.svelte";
  import { partSizes } from "./lib/layout";
  import TraceReadout from "./TraceReadout.svelte";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream, TableValue } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import { seriesColor, seriesName } from "./lib/plot";
  import { drawnMemories, drawnTraces, holds, markerTraceNo, mathApplied, memoryDash, memoryName, nameOf, type DrawnMemory } from "./lib/traces";
  import { channelLabel, isRunStream } from "./lib/views";

  let {
    session,
    stream,
    settings,
    onSettings,
    scheme,
    underlay = undefined,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
    scheme: "light" | "dark";
    underlay?: Underlay; // painted under the traces, with the level axis it calls for
  } = $props();
  const schema = $derived(session.schema as SchemaJson);
  const values = $derived(session.values);
  const lastWriteSequence = $derived(session.lastWriteSequence);
  let showProvenance = $state(false);

  let frame = $state<DecodedFrame | null>(null);
  // A stream's run, on its result stream alone.
  const run = $derived(isRunStream(schema, stream.id) ? (session.runStatus ?? (session.runPlan === null ? null : plannedRun(session.runPlan, session.runFields?.steps))) : null);
  // Before the first sweep of a run the last frame is the run's before.
  const shown = $derived(run === null ? frame : resultFrame(run.unit === "" ? null : frame, run, session.deviceId, stream.id, stream.channels?.[0] ?? "trace[1]"));
  const frameXUnit = $derived(shown?.header.x.unit ?? "");
  const stale = $derived(!isRunStream(schema, stream.id) && isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  let heldLevels: { key: string; range: Range | null } = { key: "", range: null };
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  const limitCorner = $derived(worstLimit(measureOfFrame(frame)?.limits));
  const measurementCorner = $derived(headlineOf(measurementOf(measureOfFrame(frame)), frameStep(frame)));
  const deviceLevel = $derived(levelAxis(values, schema));
  let memoryNotes = $state.raw<DrawnMemory[]>([]);

  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const traceSettings = $derived(measure.of(streamId));
  const hidden = $derived(measure.hidden[streamId] ?? []);
  const layout = $derived(settings.trace_layout === "split" ? "split" : "overlay");
  const autoscale = $derived(settings.autoscale === true);
  const streamLabel = $derived(stream.label === undefined || stream.label === "" ? stream.id : stream.label);
  const channels = $derived(stream.channels ?? []);
  const firstChannel = $derived(channels[0] ?? "");

  const byTag = (tag: string) => (schema.parameters ?? []).filter((parameter) => parameter.tag === tag);
  const logFrequency = $derived(typeof settings.log_x === "boolean" ? settings.log_x : isRunStream(schema, stream.id) || byTag("receiver.scan").some((parameter) => parameter.log_scale === true));
  const canLog = $derived(frameXUnit === "Hz" && (shown?.header.x.points?.[0] ?? shown?.header.x.start ?? 0) > 0);
  const peakTables = $derived(
    byTag("receiver.peaks").flatMap((parameter) => {
      const table = values[parameter.id] as unknown as TableValue | null | undefined;
      return table == null ? [] : [{ ...table, final: parameter.access === "read" }];
    }),
  );

  const tileId = getContext<string>("tileId");
  let units = $state.raw<PlotUnit[]>([]);
  const plotSizes = $derived(partSizes(settings.sizes, units.length));
  let menu = $state<PlotMenu | null>(null);
  // plain state: the template never reads it
  let plots: Record<string, uPlot | null> = {};
  let parts: Record<string, TracePlot | undefined> = {};

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    return () => off();
  });

  $effect(() => {
    const current = shown;
    if (current === null) {
      units = [];
      memoryNotes = [];
      return;
    }
    const counter = perf("plot");
    const begin = counter === null ? 0 : performance.now();
    const data = frameToPlotData(current);
    if (data === null) {
      return;
    }
    const header = measureOfFrame(current);
    const drawn = drawnMemories(measure.memoriesOf(streamId), current, traceSettings.traces, channels);
    memoryNotes = drawn;
    const entries = header?.traces ?? [];
    const channelIds = data.series.map((series) => series.id);
    const live = drawnTraces(current, traceSettings.traces, hidden, channels);
    const readouts = header?.markers ?? [];
    const markerSettings = traceSettings.markers;
    const xs = axisValues(current.header.x);
    // A split plot draws it only at the trace the measurement reads: the lowest-numbered one not blank.
    const art = run === null ? artOf(measurementOf(header)) : runArt(run);
    const marks = run === null ? null : runPoints(run);
    const firstTrace = header?.traces[0]?.id;
    const displayLine = applies.display_line.includes(dataKind(schema, stream, frameXUnit)) ? measure.displayLines[streamId] : undefined;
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

    const logX = canLog && logFrequency ? ("window" as const) : undefined;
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
        const value = parameter === undefined ? undefined : values[parameter.id];
        return typeof value === "number" ? { x: 0, y: value + (session.levelOffset ?? 0) + (header?.level_offset ?? 0) } : null;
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
        if (!measure.lineShown(streamId, line.id) || !keeps(line)) {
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
      if (autoscale) {
        return null;
      }
      if (run !== null) {
        // A new run starts over.
        const key = String(runSpan(run));
        const held = heldLevels.key === key && run.unit !== "" ? heldLevels.range : null;
        heldLevels = { key, range: resultRange(held, run, unitData.series.flatMap((series) => Array.from(series.values))) };
        return heldLevels.range;
      }
      if (underlay?.axis != null) {
        return underlay.axis;
      }
      // Corrected values and a math result have a unit and a level of their own.
      const maths = traceSettings.traces.filter((trace) => lines.some((line) => line.id === trace.id) && mathApplied(trace, header)).map((trace) => `${trace.id}${trace.math}`);
      const chain = header?.transducers ?? null;
      if (deviceLevel !== null && chain === null && maths.length === 0) {
        // the reference level is in dBFS: a calibrated trace stands `levelOffset` above it
        const moved = (unit === "dBm" ? (session.levelOffset ?? 0) : 0) + (header?.level_offset ?? 0);
        return { min: deviceLevel.min + moved, max: deviceLevel.max + moved };
      }
      const shownWindow = [unit, unitData.xUnit, unitData.x[0], unitData.x[unitData.x.length - 1], chain?.revision, header?.level_offset, ...maths].join(":");
      return holdRange(`${tileId}:${key}`, shownWindow, current.header.complete !== false, () => defaultLevelAxis(unitData));
    };

    const overlayUnit = (): PlotUnit => {
      const unitData: PlotData = { x: data.x, xUnit: data.xUnit, series: [...liveSeries(live), ...memorySeries(drawn), ...limitSeries(() => true)] };
      return { key: "overlay", noDots: run !== null, data: unitData, axis: axisFor("overlay", unitData, live), markers: points(memoryDrawn), displayLine, art: plotArt(true), memoryNames: names(unitData), xs, readouts, logX, points: peaksOn(live) };
    };

    if (layout === "overlay" || live.length === 0) {
      units = [overlayUnit()];
    } else {
      units = live.map((line) => {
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
    }
    perfDone(counter, begin);
  });

  // Asked by the step strip or the monitor's list.
  $effect(() => {
    const asked = session.runZoom;
    const mine = asked !== null && ("stream" in asked ? asked.stream === stream.id : run !== null);
    if (asked === null || !mine || units.length === 0) {
      return;
    }
    const data = frameToPlotData(shown!);
    const unit = data?.xUnit ?? "Hz";
    let window: { start: number; stop: number };
    if ("center" in asked) {
      // a fiftieth of the sweep around it
      const xs = data?.x ?? [];
      const half = xs.length > 1 ? Math.abs(xs[xs.length - 1] - xs[0]) / 100 : 0;
      const center = plotX(asked.center, unit);
      window = { start: center - half, stop: center + half };
    } else {
      window = { start: plotX(asked.start, unit), stop: plotX(asked.stop, unit) };
    }
    // After the plot has taken the units.
    queueMicrotask(() => {
      for (const part of Object.values(parts)) {
        part?.zoomTo(window.start, window.stop);
      }
    });
    session.runZoom = null;
  });

  /** Fit once keeps the range of the sweep on screen. */
  function setRange(key: string, unit: string, range: Range | null): void {
    onSettings({ autoscale: false, ranges: withAxis(settings, key, range, unit) });
  }

  function applyAction(action: NonNullable<KeyAction>): void {
    if (action.type === "markers") {
      void measure.update(streamId, { markers: action.markers });
    } else {
      void writeToCenter(action.x);
    }
  }

  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center", session.values);
    if (frame?.header.x.unit !== "Hz" || parameter === undefined) {
      return;
    }
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, x]] });
    } catch {
    }
  }

  function levelsUnder(id: string): Levels | null {
    const header = measureOfFrame(frame);
    const readout = header?.markers.find((candidate) => candidate.id === id);
    if (frame === null || readout === undefined) {
      return null;
    }
    const setting = traceSettings.markers.find((candidate) => candidate.id === id);
    const stored = readout.memory !== undefined;
    const source = !stored ? frame : setting === undefined ? undefined : measure.memoriesOf(streamId).find((memory) => holds({ id: memory.trace, slot: memory.slot }, setting, channels))?.frame;
    const index = !stored ? readoutChannelIndex(readout, setting, frame.channels.map((channel) => channel.id), header, traceSettings.traces, firstChannel) : 0;
    const channel = index === null ? undefined : source?.channels[index];
    return source === undefined || channel === undefined ? null : { xs: axisValues(source.header.x), levels: levelsOfChannel(channel) };
  }

  function lineEntries(level: number | null = null): MenuItem[] {
    if (!applies.display_line.includes(dataKind(schema, stream, frameXUnit))) {
      return [];
    }
    return [
      ...(level === null ? [] : [{ label: "Display line here", run: () => measure.setDisplayLine(streamId, level) }]),
      ...(measure.displayLines[streamId] === undefined ? [] : [{ label: "Remove display line", run: () => measure.setDisplayLine(streamId, null) }]),
    ];
  }

  function onScale(source: uPlot): void {
    const min = source.scales.x.min;
    const max = source.scales.x.max;
    if (min === null || max === null || min === undefined || max === undefined) {
      return;
    }
    for (const plot of Object.values(plots)) {
      if (plot === null || plot === source) {
        continue;
      }
      if (plot.scales.x.min !== min || plot.scales.x.max !== max) {
        plot.setScale("x", { min, max });
      }
    }
  }

  function picture(): ViewPicture | null {
    const current = shown;
    if (current === null || units.length === 0) {
      return null;
    }
    const header = measureOfFrame(current);
    const channelIds = current.channels.map((channel) => channel.id);
    const all = drawnTraces(current, traceSettings.traces, [], channels);
    // The same line on several plots is one trace of the table.
    const drawn = new Map(units.flatMap((unit) => unit.data.series.map((series, index) => [seriesName(series), { series, color: seriesColor(series, index) }] as const)));
    const readouts = header?.markers ?? [];
    return {
      subject: "",
      frame: current,
      stream,
      parts: units.map((unit) => ({
        caption: unit.trace === undefined ? streamLabel : nameOf(unit.trace, traceSettings.traces, channels),
        aspect: parts[unit.key]!.aspect(),
        draw: (width, height) => parts[unit.key]!.picture(width, height),
        bar: underlay?.bar,
      })),
      traces: [...drawn].flatMap(([name, { series, color }]) => {
        if (series.id.startsWith("line:")) {
          return []; // the limit table lists them
        }
        const memory = memoryNotes.find((note) => note.name === series.id);
        if (memory !== undefined) {
          return [memoryTrace(name, memory, color)];
        }
        const label = channelLabel(stream, series.id);
        const text = channelText(current, schema, series.id, series.color);
        return [{ key: name, name: series.name ?? label, color, ...text, what: series.name !== undefined && channels.length > 1 ? `${label}, ${text.what}` : text.what }];
      }),
      markers: cornerRows(readouts, frameXUnit, "", frameStep(current)).map((row, at) => {
        const readout = readouts[at];
        const setting = traceSettings.markers.find((marker) => marker.id === readout.id);
        if (readout.memory !== undefined && setting !== undefined) {
          return { row, on: memoryName(markerTraceNo(setting, channels), readout.memory, traceSettings.traces, channels, measure.memoriesOf(streamId)) };
        }
        const index = readoutChannelIndex(readout, setting, channelIds, header, traceSettings.traces, firstChannel);
        return { row, on: all.find((trace) => trace.index === index)?.name ?? "" };
      }),
      facts: [],
      run: session.runStatus !== null ? run : null,
    };
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      controls: viewControls,
      picture,
      menu: () => [
        { label: layout === "split" ? "Overlay the traces" : "One plot per trace", run: () => onSettings({ trace_layout: layout === "split" ? "overlay" : "split" }) },
        ...(canLog ? [{ label: logFrequency ? "Linear frequency axis" : "Logarithmic frequency axis", run: () => onSettings({ log_x: !logFrequency }) }] : []),
        { label: showProvenance ? "Hide provenance" : "Show provenance", run: () => (showProvenance = !showProvenance) },
      ],
    }),
  );
</script>

{#snippet viewControls()}
      <label class="autoscale">
        <input type="checkbox" checked={autoscale} onchange={(event) => onSettings({ autoscale: event.currentTarget.checked, ranges: {} })} />
        Autoscale
      </label>
{/snippet}

<figure class="plot">
  <div class="plots">
    {#each units as unit, index (unit.key)}
      {#if index > 0}
        <Divider row={false} sizes={plotSizes} index={index - 1} mins={[80, 80]} label="Resize the plots" onSizes={(next) => onSettings({ sizes: next })} />
      {/if}
      <div class="part" style:flex="{plotSizes[index]} 1 0">
      <TracePlot
        bind:this={parts[unit.key]}
        {session}
        {unit}
        {scheme}
        {underlay}
        sweeps={run === null || !underWay(run)}
        {stale}
        streamId={stream.id}
        label={unit.trace === undefined ? streamLabel : `${streamLabel} ${nameOf(unit.trace, traceSettings.traces, channels)}`}
        markers={traceSettings.markers}
        activeId={measure.active(streamId)}
        {frameXUnit}
        limits={limitCorner}
        measurement={measurementCorner}
        onDown={(id) => measure.pick(streamId, id)}
        onMove={(id, x) => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) })}
        onKey={applyAction}
        onRange={(range) => setRange(unit.key, unit.data.series[0]?.unit ?? "", range)}
        onFit={() => setRange(unit.key, unit.data.series[0]?.unit ?? "", stableLevelAxis(unit.data))}
        onAutoRange={() => onSettings({ autoscale: true, ranges: {} })}
        onResetRange={() => setRange(unit.key, "", null)}
        onMenu={(event, x, hit, resetZoom, level) => void menu?.open(event, { x, hit, frame, markable: true, traceNo: unit.trace, levels: levelsUnder, resetZoom, extra: lineEntries(level) })}
        onScale={onScale}
        register={(plot) => (plots[unit.key] = plot)}
      />
      </div>
    {/each}
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <TraceReadout frame={shown} {schema} memories={memoryNotes} name={(id) => nameOf(id, traceSettings.traces, channels)} />
  {#if showProvenance}
    <p class="provenance">{provenanceText}</p>
  {/if}
</figure>

<style>
  .plot {
    margin: 0;
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
  }
  .plots {
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
  }
  .part {
    display: flex;
    flex-direction: column;
    min-height: 0;
    min-width: 0;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
  .autoscale {
    display: flex;
    gap: 0.2rem;
    align-items: center;
  }
</style>