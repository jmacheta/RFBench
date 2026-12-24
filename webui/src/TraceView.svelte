<script lang="ts">
  import { getContext, onMount } from "svelte";
  import uPlot from "uplot";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { axisValues, channelValues, frameToPlotData, isStale, levelAxis, overlaySelection, plotProvenance, stableLevelAxis, defaultLevelAxis, type PlotData, type PlotMarker, type PlotSeries, type PlotUnit } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { mayWrite, measureOfFrame, measurementArt, measurementHeadline, failingOf, placeMarker, plotLevel, plotX, readoutChannelIndex, sampleLimitLine, shownTraces, sameAxis, worstLimit, writableParameter, type LimitCorner, type LimitSetting, type MarkerSetting, type MeasurementArt, type MemoryNote, type Readout } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { KeyAction } from "./lib/keys";
  import PlotMenu from "./PlotMenu.svelte";
  import TracePlot from "./TracePlot.svelte";
  import type { Underlay } from "./lib/spectral2d";
  import Divider from "./Divider.svelte";
  import { partSizes } from "./lib/layout";
  import TraceReadout from "./TraceReadout.svelte";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The trace view: the overlay draws every shown trace on one plot, the split layout one plot per shown trace stacked,
  // sharing the x scale; the session gives the frames, the schema and the values it reads the level axis from.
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
  // The full provenance of the shown frame behind its own toggle in the caption.
  let showProvenance = $state(false);

  /** The last frame of this stream; the plot shows it until the next one arrives. */
  let frame = $state<DecodedFrame | null>(null);
  const frameXUnit = $derived(frame?.header.x.unit ?? "");
  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  // The limit lines' smallest worst margin for the readout corner.
  const limitCorner = $derived(worstLimit(measureOfFrame(frame)?.limits));
  // The measurement's headline for the readout corner.
  const measurementCorner = $derived(measurementHeadline(measureOfFrame(frame)?.measurement ?? null));
  // The fixed y range from the device's display values; null when Autoscale is on or a math is applied.
  const deviceLevel = $derived(levelAxis(values, schema));
  // The shown memories named in the provenance line.
  let memoryNotes = $state<MemoryNote[]>([]);

  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const traceSettings = $derived(measure.of(streamId));
  const hidden = $derived(measure.hidden[streamId] ?? []);
  const layout = $derived(settings.trace_layout === "split" ? "split" : "overlay");
  const autoscale = $derived(settings.autoscale === true);
  const streamLabel = $derived(stream.label === undefined || stream.label === "" ? stream.id : stream.label);
  const firstChannel = $derived((stream.channels ?? [])[0] ?? "");

  const tileId = getContext<string>("tileId");
  let units = $state.raw<PlotUnit[]>([]);
  const plotSizes = $derived(partSizes(settings.sizes, units.length));
  let menu = $state<PlotMenu | null>(null);
  // The uPlot instances of the split plots for the x-scale sync; plain state the template never reads.
  let plots: Record<string, uPlot | null> = {};

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    return () => off();
  });

  $effect(() => {
    const current = frame;
    if (current === null) {
      units = [];
      memoryNotes = [];
      return;
    }
    // The plot mark counts the effect runs that reach the data (the plot's update rate) and times them.
    const counter = perf("plot");
    const begin = counter === null ? 0 : performance.now();
    const data = frameToPlotData(current);
    if (data === null) {
      return;
    }
    const header = measureOfFrame(current);
    const applied = header?.memory_math != null && header.memory_math.reason === "";
    // The shown memories drawn beside the live trace: a dashed line per memory whose x axis equals the frame's; none
    // under an applied math, whose result the plot scales to instead.
    const drawn: { slot: string; frame: DecodedFrame }[] = [];
    if (!applied) {
      for (const slot of measure.shownSlots(streamId)) {
        const file = measure.fileOf(streamId, slot);
        if (file !== undefined && sameAxis(file.header.x, current.header.x)) {
          drawn.push({ slot, frame: file });
        }
      }
    }
    memoryNotes = drawn.map(({ slot, frame: file }) => ({ slot, frame: file }));
    const entries = header?.traces ?? [];
    const channelIds = data.series.map((series) => series.id);
    const shown = shownTraces(traceSettings.traces, hidden);
    // The device's traces the tiles do not draw: their channels are not drawn raw either.
    const hiddenDev = new Set(
      measure.devTraces(streamId)
        .filter((dev) => hidden.includes(dev.number))
        .map((dev) => dev.channel),
    );
    const readouts = header?.markers ?? [];
    const markerSettings = traceSettings.markers;
    const xs = axisValues(current.header.x);
    // The colour the appended raw channels and the memory lines start at: the one after the highest-numbered shown
    // trace's, colour 1 when no trace is shown, wrapping within the six.
    const highest = shown.length === 0 ? 0 : Math.max(...shown);
    const cycleStart = highest === 0 ? 1 : (highest % 6) + 1;

    // The measurement's geometry on the plot: the bands, lines and marks of the frame's measurement result, in the
    // plot's x unit; a split plot draws them only on the plot of the trace the measurement reads — the lowest-numbered
    // non-blank one, the first delivered channel's trace.
    const frameX = current.header.x;
    const frameStart = frameX.points?.[0] ?? frameX.start;
    const frameStop = frameX.points?.[frameX.points.length - 1] ?? frameX.stop;
    const art = measurementArt(header?.measurement ?? null, traceSettings.measurement, frameStart, frameStop);
    const firstTrace = header?.traces[0]?.id;
    const plotArt = (drawn: boolean): MeasurementArt | null => {
      if (art === null || !drawn) {
        return null;
      }
      return {
        bands: art.bands.map((band) => ({ from: plotX(band.from, data.xUnit), to: plotX(band.to, data.xUnit) })),
        lines: art.lines.map((line) => ({ x: plotX(line.x, data.xUnit) })),
        hlines: art.hlines?.map((hline) => ({ y: hline.y, dashed: hline.dashed })),
        marks: art.marks.map((mark) => ({ x: plotX(mark.x, data.xUnit), y: mark.y, label: mark.label })),
      };
    };

    /** The marker points a filter keeps, in the plot's x unit. */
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
        const onMemory = setting?.trace !== undefined && setting.trace !== "";
        const channelIndex = onMemory ? null : readoutChannelIndex(readout, setting, channelIds, header, traceSettings.traces, firstChannel);
        if (!keeps(readout, setting, channelIndex)) {
          return [];
        }
        const ends = readout.left !== undefined && readout.right !== undefined ? { left: plotX(readout.left, data.xUnit), right: plotX(readout.right, data.xUnit) } : {};
        return [{ id: readout.id, x: plotX(readout.x, data.xUnit), y, noise: readout.noise, unit: readout.unit, ...ends }];
      });

    /** A memory marker is drawn where its memory is drawn. */
    const memoryDrawn = (readout: Readout): boolean => readout.trace === undefined || readout.trace === "" || drawn.some((memory) => memory.slot === readout.trace);

    /** The drawn memories as dashed series, coloured on from `cursor`. */
    const memorySeries = (cursor: { next: number }): PlotSeries[] =>
      drawn.flatMap((memory) => {
        const channel = memory.frame.channels[0];
        if (channel === undefined) {
          return [];
        }
        const series: PlotSeries = { id: memory.slot, unit: channel.unit, values: channelValues(channel), dashed: true, color: cursor.next };
        cursor.next = (cursor.next % 6) + 1;
        return [series];
      });

    /**
     * A relative line's reference offsets: the reference level's value, or the marker's x and level; null when the
     * reference is missing, and the line is not drawn then.
     */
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
        return typeof value === "number" ? { x: 0, y: value } : null;
      }
      // The server skips a marker on another channel than the line's target; the drawn line follows that rule.
      const target = line.channel ?? entries[Number(line.trace_no ?? 1) - 1]?.source ?? "";
      const readout = readouts.find((candidate) => candidate.id === line.reference && candidate.found && candidate.channel === target);
      const level = readout === undefined || readout.x === undefined ? null : plotLevel(readout.y);
      return level === null ? null : { x: readout?.x ?? 0, y: level };
    };

    /**
     * The drawn limit lines as dashed series whose stroke is the verdict's colour; the browser draws the geometry,
     * the verdict is the server's.
     */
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
        const stroke = entry?.passed === true ? "#2f9e44" : entry?.passed === false ? "#e03131" : "#5a6068";
        const failing = failingOf(entry, data.xUnit);
        return [{ id: `line:${line.id}`, unit: data.series[0]?.unit ?? "", values: Float64Array.from(sampleLimitLine(line, data.x, data.xUnit, shift.x, shift.y)), dashed: true, stroke, failing }];
      });

    /** The drawn memories' names at their line's last point of a unit's data; a memory without a line has none. */
    const names = (unitData: PlotData): { slot: string; x: number; y: number }[] =>
      drawn.flatMap((memory) => {
        const series = unitData.series.find((candidate) => candidate.id === memory.slot);
        if (series === undefined) {
          return [];
        }
        const last = series.values.length - 1;
        return [{ slot: memory.slot, x: unitData.x[last] ?? 0, y: series.values[last] ?? 0 }];
      });

    // The user's range first; else the device's level axis; else the range of the first complete sweep of what is
    // shown, held so the axis does not move from sweep to sweep. Autoscale releases it.
    const axisFor = (key: string, unitData: PlotData): Range | null => {
      const unit = unitData.series[0]?.unit ?? "";
      const own = axisSetting(settings, key, unit);
      if (own !== null && own !== "auto") {
        return own;
      }
      if (autoscale) {
        return null;
      }
      if (underlay?.axis != null) {
        return underlay.axis;
      }
      // The device's level axis is in its own unit and level: corrected values and a math result have their own.
      const chain = header?.transducers ?? null;
      if (deviceLevel !== null && chain === null && !applied) {
        return deviceLevel;
      }
      const math = applied ? JSON.stringify(traceSettings.memory_math ?? null) : "";
      const shownWindow = [unit, unitData.xUnit, unitData.x[0], unitData.x[unitData.x.length - 1], chain?.revision, math].join(":");
      return holdRange(`${tileId}:${key}`, shownWindow, current.header.complete !== false, () => defaultLevelAxis(unitData));
    };

    /** The overlay: one series per shown trace's delivered channel in its trace's colour, then the appended raw ones. */
    const overlayUnit = (): PlotUnit => {
      const selection = overlaySelection(data, header, shown, hiddenDev, cycleStart);
      const series = selection.series;
      series.push(...memorySeries({ next: selection.next })); // drawn without a processed frame too: the memories need no measure header
      series.push(...limitSeries(() => true)); // the overlay draws every shown line
      const unitData: PlotData = { x: data.x, xUnit: data.xUnit, series };
      return {
        key: "overlay",
        data: unitData,
        axis: axisFor("overlay", unitData),
        markers: points((readout) => memoryDrawn(readout)),
        art: plotArt(true),
        memoryNames: names(unitData),
        xs,
        readouts,
      };
    };

    if (layout === "overlay" || shown.length === 0) {
      // With no trace shown the split layout draws on one plot what the overlay draws.
      units = [overlayUnit()];
    } else {
      // One plot per shown trace; the raw channels go on the first plot, the memories on every plot.
      units = shown.map((id, position) => {
        const index = entries.findIndex((entry) => entry.id === id);
        const series: PlotSeries[] = [];
        if (index >= 0 && data.series[index] !== undefined) {
          series.push({ ...data.series[index], color: id });
        }
        const cursor = { next: cycleStart };
        const raw = data.series.slice(entries.length);
        if (position === 0) {
          for (const channel of raw) {
            if (hiddenDev.has(channel.id)) {
              continue;
            }
            series.push({ ...channel, color: cursor.next });
            cursor.next = (cursor.next % 6) + 1;
          }
        } else {
          cursor.next = ((cursor.next - 1 + raw.length) % 6) + 1; // the memories keep their overlay colour on every plot
        }
        series.push(...memorySeries(cursor));
        // A split plot draws the lines aimed at its trace: by trace number, or by the channel when the line names one.
        const source = entries.find((entry) => entry.id === id)?.source ?? "";
        series.push(...limitSeries((line) => (line.channel === undefined || line.channel === "" ? (line.trace_no ?? 1) === id : line.channel === source)));
        const unitData: PlotData = { x: data.x, xUnit: data.xUnit, series };
        return {
          key: `split-${id}`,
          trace: id,
          data: unitData,
          axis: axisFor(`split-${id}`, unitData),
          markers: points((readout, _setting, channelIndex) => {
            // A marker on a memory is drawn on every plot's memory line; a live one on the plot its channel resolves
            // to, and the raw channels' on the first plot.
            if (readout.trace !== undefined && readout.trace !== "") {
              return memoryDrawn(readout);
            }
            if (channelIndex === null) {
              return false;
            }
            return channelIndex === index || (position === 0 && channelIndex >= entries.length);
          }),
          art: plotArt(id === firstTrace),
          memoryNames: names(unitData),
          xs,
          readouts,
        };
      });
    }
    perfDone(counter, begin);
  });

  /** A manual range ends Autoscale; Fit once keeps the range of the sweep on screen. */
  function setRange(key: string, unit: string, range: Range | null): void {
    onSettings({ autoscale: false, ranges: withAxis(settings, key, range, unit) });
  }

  /** Applies a keyboard action: the new marker list, or the centre write of the active marker's x. */
  function applyAction(action: NonNullable<KeyAction>): void {
    if (action.type === "markers") {
      void measure.update(streamId, { markers: action.markers });
    } else {
      void writeToCenter(action.x);
    }
  }

  /** Writes the active marker's x to the centre parameter, when the schema has a writable one and this client controls. */
  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center");
    if (frame?.header.x.unit !== "Hz" || !mayWrite(parameter, session.hasControl)) {
      return;
    }
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, x]] });
    } catch {
      // the card's control button shows the state; a refused write needs no banner here
    }
  }

  /**
   * The click placement of one plot: the active marker keeps its channel and trace number, and a new one sits on the
   * plot's trace in the split layout, on the stream's default trace in the overlay.
   *
   * @param traceNo the plot's trace, undefined in the overlay
   *
   * @return the plot's pointer-up handler
   */
  function placeAt(traceNo: number | undefined): (id: string, x: number | null, dragged: boolean) => void {
    return (id, x, dragged) => {
      if (dragged || x === null || id !== "") {
        return; // a click on a marker only picks it (on the press)
      }
      const markerId = measure.active(streamId);
      void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, markerId, x, undefined, traceNo) });
    };
  }

  /** The x-scale sync of the split plots: a zoom of one moves the others. */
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
</script>

<figure class="plot">
  <figcaption>
    {streamLabel}
    <span class="controls">
      <label>
        Layout
        <select aria-label="Trace layout" value={layout} onchange={(event) => onSettings({ trace_layout: event.currentTarget.value })}>
          <option value="overlay">Overlay</option>
          <option value="split">Split</option>
        </select>
      </label>
      <label class="autoscale">
        <input type="checkbox" checked={autoscale} onchange={(event) => onSettings({ autoscale: event.currentTarget.checked, ranges: {} })} />
        Autoscale
      </label>
      <button class="provenance-toggle" aria-pressed={showProvenance} title="Show the full provenance of the shown frame" onclick={() => (showProvenance = !showProvenance)}>
        Provenance
      </button>
    </span>
  </figcaption>
  <div class="plots">
    {#each units as unit, index (unit.key)}
      {#if index > 0}
        <Divider row={false} sizes={plotSizes} index={index - 1} mins={[80, 80]} label="Resize the plots" onSizes={(next) => onSettings({ sizes: next })} />
      {/if}
      <div class="part" style:flex="{plotSizes[index]} 1 0">
      <TracePlot
        {session}
        {unit}
        {scheme}
        {underlay}
        {stale}
        streamId={stream.id}
        label={unit.trace === undefined ? streamLabel : `${streamLabel} T${unit.trace}`}
        markers={traceSettings.markers}
        activeId={measure.active(streamId)}
        {frameXUnit}
        limits={limitCorner}
        measurement={measurementCorner}
        onDown={(id) => measure.pick(streamId, id)}
        onMove={(id, x) => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) })}
        onUp={placeAt(unit.trace)}
        onKey={applyAction}
        onRange={(range) => setRange(unit.key, unit.data.series[0]?.unit ?? "", range)}
        onFit={() => setRange(unit.key, unit.data.series[0]?.unit ?? "", stableLevelAxis(unit.data))}
        onAutoRange={() => onSettings({ autoscale: true, ranges: {} })}
        onResetRange={() => setRange(unit.key, "", null)}
        onMenu={(event, x, hit, resetZoom, openRange) =>
          void menu?.open(event, {
            x,
            hit,
            frame,
            markable: true,
            traceNo: unit.trace,
            autoscale: { on: autoscale, toggle: () => onSettings({ autoscale: !autoscale, ranges: {} }) },
            axes: [
              { label: "Set Y range…", run: openRange },
              { label: "Fit Y once", run: () => setRange(unit.key, unit.data.series[0]?.unit ?? "", stableLevelAxis(unit.data)) },
              { label: "Reset Y range", run: () => setRange(unit.key, "", null) },
            ],
            resetZoom,
          })}
        onScale={onScale}
        register={(plot) => (plots[unit.key] = plot)}
      />
      </div>
    {/each}
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <TraceReadout {frame} {schema} deviceName={session.deviceName} memories={memoryNotes} />
  <!-- The full provenance line lives behind the caption's toggle, closed by default. -->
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
  .controls {
    float: right;
    max-width: 100%;
    display: flex;
    flex-wrap: wrap;
    justify-content: flex-end;
    gap: 0.5rem;
    align-items: center;
    font-weight: normal;
    font-size: 0.85em;
  }
  .autoscale {
    display: flex;
    gap: 0.2rem;
    align-items: center;
  }
  .provenance-toggle {
    padding: 0.05rem 0.4rem;
    font-size: 0.9em;
  }
  .provenance-toggle[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
</style>