<script lang="ts">
  import { applyKeyAction, writeToCenter } from "./lib/plot_gestures";
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import uPlot from "uplot";
  import { holdRange, withAxis, type Range } from "./lib/axis";
  import { axisValues, frameToPlotData, isStale, levelAxis, plotProvenance, stableLevelAxis, type PlotUnit, frameStep, levelsOfChannel } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { cornerRows, plotX, readoutChannelIndex } from "./lib/readout";
  import { measureOfFrame } from "./lib/measure";
  import { worstLimits } from "./lib/limits";
  import { placeMarker } from "./lib/markers";
  import { headlineOf, measurementOf } from "./lib/measurement";
  import { measureOf } from "./lib/measure.svelte";
  import { traceUnits } from "./lib/trace_units";
  import type { KeyAction } from "./lib/keys";
  import { applies, dataKind } from "./lib/data_kind";
  import { type Levels, type MenuItem } from "./lib/menu";
  import PlotMenu from "./PlotMenu.svelte";
  import TracePlot from "./TracePlot.svelte";
  import { plannedRun, resultFrame, resultRange, runSpan, underWay } from "./lib/run";
  import type { Underlay } from "./lib/spectral2d";
  import Divider from "./Divider.svelte";
  import { partSizes } from "./lib/layout";
  import TraceReadout from "./TraceReadout.svelte";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream, TableValue } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import { seriesColor, seriesName } from "./lib/plot";
  import { drawnTraces, holds, markerTraceNo, memoryName, nameOf } from "./lib/traces";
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

  let frame = $state.raw<DecodedFrame | null>(null);
  // A stream's run, on its result stream alone.
  const run = $derived(isRunStream(schema, stream.id) ? (session.runs.status ?? (session.runs.plan === null ? null : plannedRun(session.runs.plan, session.runs.fields?.steps))) : null);
  // Before the first sweep of a run the last frame is the run's before.
  const shown = $derived(run === null ? frame : resultFrame(run.unit === "" ? null : frame, run, session.deviceId, stream.id, stream.channels?.[0] ?? "trace[1]"));
  const frameXUnit = $derived(shown?.header.x.unit ?? "");
  const stale = $derived(!isRunStream(schema, stream.id) && isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  let heldLevels: { key: string; range: Range | null } = { key: "", range: null };
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  const limitCorner = $derived(worstLimits(measureOfFrame(frame)?.limits));
  const measurementCorner = $derived(headlineOf(measurementOf(measureOfFrame(frame)), frameStep(frame)));
  const deviceLevel = $derived(levelAxis(values, schema));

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

  const built = $derived.by(() => {
    const current = shown;
    if (current === null) {
      return { units: [], memories: [] };
    }
    const counter = perf("plot");
    const begin = counter === null ? 0 : performance.now();
    const result = traceUnits({
      frame: current,
      schema,
      values,
      settings,
      traceSettings,
      hidden,
      memories: measure.memory.of(streamId),
      channels,
      frameXUnit,
      run,
      logFrequency: canLog && logFrequency,
      peakTables,
      displayLine: applies.display_line.includes(dataKind(schema, stream, frameXUnit)) ? measure.displayLines[streamId] : undefined,
      lineShown: (id) => measure.lineShown(streamId, id),
      levelOffset: session.levelOffset,
      deviceLevel,
      underlayAxis: underlay?.axis ?? null,
      hold: (key, window, complete, fit) => holdRange(`${tileId}:${key}`, window, complete, fit),
      runRange,
    });
    perfDone(counter, begin);
    return result;
  });
  const units = $derived<PlotUnit[]>(built.units);
  const plotSizes = $derived(partSizes(settings.sizes, units.length));

  function runRange(drawn: number[]): Range | null {
    if (run === null) {
      return null;
    }
    // A new run starts over.
    const key = String(runSpan(run));
    const held = heldLevels.key === key && run.unit !== "" ? heldLevels.range : null;
    heldLevels = { key, range: resultRange(held, run, drawn) };
    return heldLevels.range;
  }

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
    applyKeyAction(measure, streamId, action, (x) => {
      if (frame?.header.x.unit === "Hz") {
        void writeToCenter(session, x);
      }
    });
  }

  function levelsUnder(id: string): Levels | null {
    const header = measureOfFrame(frame);
    const readout = header?.markers.find((candidate) => candidate.id === id);
    if (frame === null || readout === undefined) {
      return null;
    }
    const setting = traceSettings.markers.find((candidate) => candidate.id === id);
    const stored = readout.memory !== undefined;
    const source = !stored ? frame : setting === undefined ? undefined : measure.memory.of(streamId).find((memory) => holds({ id: memory.trace, slot: memory.slot }, setting, channels))?.frame;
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
        const memory = built.memories.find((note) => note.name === series.id);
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
          return { row, on: memoryName(markerTraceNo(setting, channels), readout.memory, traceSettings.traces, channels, measure.memory.of(streamId)) };
        }
        const index = readoutChannelIndex(readout, setting, channelIds, header, traceSettings.traces, firstChannel);
        return { row, on: all.find((trace) => trace.index === index)?.name ?? "" };
      }),
      facts: [],
      run: session.runs.status !== null ? run : null,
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
  <TraceReadout frame={shown} {schema} memories={built.memories} name={(id) => nameOf(id, traceSettings.traces, channels)} />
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