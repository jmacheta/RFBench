<script lang="ts">
  import { sweepSettingsEntry } from "./lib/menu";
  import { viewLabel } from "./lib/views";
  import { vnaScene, type VnaScene } from "./lib/vna_scene";
  import { drawLimitArt, drawMarkerLines, drawTimeArt } from "./lib/vna_layers";
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import { axisSetting, drawClipSigns, holdRange, withAxis, type Range } from "./lib/axis";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { fitToBox, setDataKeepingZoom, shownRange, axisStyle, axisTitle, axisValues, cssColor, isStale, limitColor, plotProvenance, tickTexts, frameStep, plot_padding_right, levelsOfChannel } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import { aspectOf, plotPicture, type EdgeName } from "./lib/picture_plot";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import ZoomButtons from "./ZoomButtons.svelte";
  import { cornerRows, frameX, plotX } from "./lib/readout";
  import { worstLimits } from "./lib/limits";
  import { measureOfFrame, timeDomainNotice, type Readout } from "./lib/measure";
  import { placeMarker } from "./lib/markers";
  import { measureOf } from "./lib/measure.svelte";
  import { cursorTags } from "./lib/cursor_tags";
  import { key_help } from "./lib/keys";
  import { applyKeyAction, markerKey, plotGestures, writeToCenter, zoomOf } from "./lib/plot_gestures";
  import { formatQuantity, levelText, numberText, readoutText } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { markerTraceNo, memoryDash, memoryName, nameOf, traceOfMarker } from "./lib/traces";
  import { markersOnChannel, tileChannels, type Format, type Line, referenceOhm } from "./lib/vna";

  let {
    session,
    stream,
    settings,
    onSettings,
    scheme,
    view,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
    scheme: "light" | "dark";
    view: string;
  } = $props();

  const format = $derived(view.replace(/^vna_/, "") as Format);
  /** where the unit does not tell it */
  const axis_names: Partial<Record<Format, string>> = { logmag: "Magnitude", magphase: "Magnitude", returnloss: "Return loss", vswr: "VSWR", delay: "Group delay", time: "Magnitude" };
  const colorOf = (line: Line): string => `--uplot-trace-${line.color}`;
  const channels = $derived(stream.channels ?? []);
  const shown = $derived(tileChannels(view, settings, channels));
  const plotName = $derived(`${viewLabel(view)} ${shown.map((id) => id.toUpperCase()).join(" ")} plot`);
  const unwrap = $derived(settings.unwrap === true);
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state.raw<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let container = $state<HTMLDivElement | null>(null);
  let plot: uPlot | null = null;
  let plotKey = "";
  let fittedX: [number, number] = [0, 0];
  const tileId = getContext<string>("tileId");
  let ranges: { y: Range | null; y2: Range | null } = { y: null, y2: null };

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));

  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const readouts = $derived.by(() => {
    const held = measureOfFrame(frame)?.markers ?? [];
    const only = shown.length === 1 ? shown[0] : null;
    if (only === null) {
      return held;
    }
    return markersOnChannel(held, only, (id) => measure.of(streamId).markers.find((marker) => marker.id === id)?.reference, (readout) => {
      const index = readout.memory !== undefined ? -1 : (frame?.channels.findIndex((candidate) => candidate.id === only && candidate.complex) ?? -1);
      return frame === null || index < 0 ? null : { xs: axisValues(frame.header.x), values: frame.channels[index].values, delay: measureOfFrame(frame)?.delay?.[index], unwrap: measureOfFrame(frame)?.unwrap?.[index], z0: referenceOhm(frame.header) };
    });
  });
  const corner = $derived(format === "time" ? [] : cornerRows(readouts, frame?.header.x.unit ?? "", measure.active(streamId), frameStep(frame), format).map((row, at) => (shown.length > 1 ? { ...row, extra: `${readouts[at].channel.toUpperCase()} ${row.extra}` } : row)));
  const limitCorner = $derived(worstLimits(measureOfFrame(frame)?.limits));
  const timeNotice = $derived(format === "time" ? timeDomainNotice(measureOfFrame(frame)) : { reason: "", warnings: [] });
  let showProvenance = $state(false);
  let badgesShown = $state(false);

  function onBadgesVisible(visible: boolean): void {
    badgesShown = visible;
  }
  // A low-pass response stays linear: its ρ can be negative.
  const timeDomain = $derived(measure.of(streamId).time_domain);
  const timeDistance = $derived(settings.time_distance === true);
  const timeDb = $derived(settings.time_db === true && timeDomain?.mode === "bandpass");
  const scene = $derived(
    frame === null
      ? null
      : vnaScene({ frame, format, unwrap, timeDistance, timeDb, channels, shown, settings: measure.of(streamId), hidden: measure.hidden[streamId] ?? [], memories: measure.memory.of(streamId), lineShown: (id) => measure.lineShown(streamId, id), readouts }),
  );
  const units = $derived(scene?.units ?? { y: "", y2: "" });
  // `left` is the plot area's left edge.
  let zoom = $state.raw<{ min: number; max: number; left: number; hz: boolean } | null>(null);

  function resetZoom(): void {
    if (scene !== null) {
      plot?.setScale("x", { min: scene.xValues[0], max: scene.xValues[scene.xValues.length - 1] });
    }
  }

  function onScale(u: uPlot, key: string): void {
    if (key !== "x" || scene === null) {
      return;
    }
    const window = zoomOf(u, scene.xValues, scene.xUnit);
    zoom = window === null ? null : { ...window, hz: scene.xUnit === "Hz" };
  }

  function frameXs(): number[] {
    return frame === null ? [] : axisValues(frame.header.x);
  }

  const gestures = plotGestures({
    plot: () => plot,
    box: () => container,
    xUnit: () => scene?.xUnit ?? "",
    // The x of a time domain view is no frequency; the lines stand at every marker's x.
    markers: () => (format === "time" ? [] : (measureOfFrame(frame)?.markers ?? []).flatMap((readout) => (readout.found && readout.x !== undefined ? [{ id: readout.id, x: plotX(readout.x, scene?.xUnit ?? "") }] : []))),
    onPick: (id) => measure.pick(streamId, id),
    onMove: (id, x) => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) }),
  });

  function onContextMenu(event: MouseEvent, row = ""): void {
    const markable = format !== "time" || row !== "";
    const hit = row === "" ? gestures.markerAt(event) : row;
    const settings = measure.of(streamId);
    const live = traceOfMarker(frame, settings.markers.find((marker) => marker.id === hit), settings.traces, channels, shown);
    void menu?.open(event, {
      x: markable && row === "" ? gestures.frameXAt(event) : null,
      hit,
      frame,
      markable,
      channel: live === undefined ? shown[0] : undefined,
      levels: () => (frame === null || live === undefined ? null : { xs: axisValues(frame.header.x), levels: levelsOfChannel(frame.channels[live.index]) }),
      resetZoom: zoom === null ? undefined : resetZoom,
    });
  }

  function onKeyDown(event: KeyboardEvent): void {
    // No marker is drawn on the time axis.
    if (format !== "time") {
      markerKey(event, frameXs(), measure.of(streamId).markers, measure.active(streamId), measureOfFrame(frame)?.markers ?? [], (action) =>
        applyKeyAction(measure, streamId, action, (x) => void writeToCenter(session, x, frame?.header.x.unit ?? "")),
        { channel: shown[0], shown: zoom === null ? undefined : [zoom.min, zoom.max] },
      );
    }
  }

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    const unfit = fitToBox(container, () => plot);
    return () => {
      off();
      unfit();
      plot?.destroy();
      plot = null;
      plotKey = "";
    };
  });

  $effect(() => {
    const el = container;
    const current = frame;
    const drawn = scene;
    if (el === null || current === null || drawn === null) {
      return;
    }
    const { xValues, xUnit, lines, memoryLines, units } = drawn;
    el.dataset.memory = drawn.memories.join(",");
    el.dataset.limitStates = drawn.limitArt.map((line) => line.pieces.map((piece) => piece.state ?? "none").join(",")).join("|");
    // for the specs that check a band is drawn
    el.dataset.bands = drawn.rippleArt.map((table) => `${table.id}:${table.bands.map((band) => `${band.from}|${band.to}`).join(",")}`).join(";");
    const shownData = [format, unwrap, timeDb, timeDistance, xUnit, xValues[0], xValues[xValues.length - 1], lines.map((line) => line.label).join(",")].join(":");
    const complete = current.header.complete !== false && lines.length > 0;
    const axisRange = (scale: "y" | "y2"): Range | null => {
      const own = axisSetting(settings, scale, units[scale]);
      if (own === "auto") {
        return drawn.fit()[scale];
      }
      return own ?? holdRange(`${tileId}:${scale}`, shownData, complete, () => drawn.fit()[scale]);
    };
    const nextY = axisRange("y");
    ranges = { y: nextY, y2: format === "magphase" ? axisRange("y2") : null };
    const key = [format, xUnit, format === "time" ? drawn.timeAxisScale.unit : "", units.y, units.y2, ...[...lines, ...memoryLines].map((line) => `${line.label}:${line.scale}:${line.color}`), scheme].join("|");
    const data = plotData(drawn);
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      zoom = null;
      plotKey = key;
      plot = new uPlot(plotOptions(drawn, el.clientWidth, el.clientHeight), data, el);
      fittedX = [xValues[0], xValues[xValues.length - 1]];
    } else {
      fittedX = setDataKeepingZoom(plot, data, fittedX);
    }
    for (const scale of ["y", "y2"] as const) {
      const fixed = ranges[scale];
      if (fixed !== null && plot.scales[scale] !== undefined && (plot.scales[scale].min !== fixed.min || plot.scales[scale].max !== fixed.max)) {
        plot.setScale(scale, fixed);
      }
    }
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    // for the specs that drag a marker
    const canvas = plot;
    el.dataset.markerPos = drawn.markerPoints.map((marker) => `${marker.id}:${Math.round(canvas.valToPos(marker.x, "x", true))}`).join(";");
    el.dataset.channels = lines.map((line) => line.label).join(",");
    // for the specs that check what it draws
    el.dataset.peak = format === "time" ? String(peakOf(lines, xValues)) : "";
    el.dataset.faults = format === "time" ? drawn.faultArt.map((mark) => `${mark.x}|${mark.label}`).join(";") : "";
  });

  /** uPlot skips null only. */
  function plotData({ xValues, lines, memoryLines }: VnaScene): uPlot.AlignedData {
    return [xValues, ...[...lines, ...memoryLines].map((line) => Array.from(line.values, (value) => (Number.isFinite(value) ? value : null)))];
  }

  function picture(): ViewPicture | null {
    const current = frame;
    const shot = scene;
    if (current === null || shot === null || shot.lines.length === 0) {
      return null;
    }
    const { lines, memoryLines, limitArt, gateArt, xUnit } = shot;
    const drawn = [...lines, ...memoryLines];
    // Two axes have no free edge to name the lines at.
    const edge = (): EdgeName[] =>
      format === "magphase" || drawn.length + limitArt.length < 2
        ? []
        : [
            ...drawn.map((line) => ({ name: line.name, color: cssColor(colorOf(line), "#0057b8"), values: line.values })),
            ...limitArt.map((line) => ({ name: line.id, color: limitColor(null), values: line.values })),
          ];
    const names = shown.map((id) => id.toUpperCase()).join(", ");
    const traces = measure.of(streamId).traces;
    const facts = [];
    if (format === "phase" || format === "magphase") {
      facts.push({ label: "Phase", value: unwrap ? "Unwrapped" : "Wrapped" });
    }
    if (format === "time" && timeDomain !== undefined) {
      facts.push({ label: "Transform", value: timeDomain.mode === "bandpass" ? "Band-pass" : "Low-pass" });
      if (timeDistance) {
        facts.push({ label: "Velocity factor", value: numberText(timeDomain.velocity_factor ?? 1) });
      }
      if (gateArt !== null) {
        facts.push({ label: gateArt.notch ? "Gate (notch)" : "Gate", value: `${formatQuantity(gateArt.start, xUnit, 4)} – ${formatQuantity(gateArt.stop, xUnit, 4)}` });
      }
    }
    return {
      subject: names,
      frame: current,
      stream,
      parts: [{ caption: names, aspect: aspectOf(container), draw: (width, height) => plotPicture((w, h) => plotOptions(shot, w, h), plotData(shot), plot, { width, height }, edge(), drawn.map((line) => line.label)) }],
      traces: drawn.map((line) => {
        const source = traces.find((trace) => trace.id === line.trace)?.source ?? "";
        return line.memory !== undefined ? memoryTrace(line.label, line.memory, colorOf(line)) : { key: line.label, name: line.label, color: colorOf(line), ...channelText(current, schema, source, line.trace) };
      }),
      markers: format === "time" ? [] : cornerRows(readouts, current.header.x.unit ?? "", "", frameStep(current), format).map((row, at) => ({ row, on: markerPlace(readouts[at]) })),
      facts,
    };
  }

  function markerPlace(readout: Readout): string {
    const setting = measure.of(streamId).markers.find((marker) => marker.id === readout.id);
    const name = setting === undefined || readout.channel !== measure.of(streamId).traces.find((trace) => trace.id === markerTraceNo(setting, channels))?.source ? readout.channel.toUpperCase() : nameOf(markerTraceNo(setting, channels), measure.of(streamId).traces, channels);
    return readout.memory === undefined || setting === undefined ? name : memoryName(markerTraceNo(setting, channels), readout.memory, measure.of(streamId).traces, channels, measure.memory.of(streamId));
  }

  function setRange(scale: "y" | "y2", range: Range | "auto" | null): void {
    onSettings({ ranges: withAxis(settings, scale, range, units[scale]) });
  }

  const fitOnce = (scale: "y" | "y2"): void => setRange(scale, scene?.fit()[scale] ?? null);

  /** The sides stand in `data-clip`. */
  function drawClip(u: uPlot): void {
    if (container !== null) {
      container.dataset.clip = drawClipSigns(u, cssColor("--text", "#1b1f24"));
      container.dataset.yMin = String(u.scales.y.min ?? "");
      container.dataset.yMax = String(u.scales.y.max ?? "");
      container.dataset.y2Min = String(u.scales.y2?.min ?? "");
      container.dataset.y2Max = String(u.scales.y2?.max ?? "");
    }
  }

  function peakOf(drawn: Line[], xs: Float64Array): number {
    let best = -Infinity;
    let at = Number.NaN;
    for (const line of drawn) {
      for (let index = 0; index < line.values.length; ++index) {
        const value = line.values[index];
        if (Number.isFinite(value) && value > best) {
          best = value;
          at = xs[index] ?? Number.NaN;
        }
      }
    }
    return at;
  }

  /** uPlot would write `0` for `0.00000002`. */
  function timeTick(value: number, factor: number): string {
    return numberText(Number((value / factor).toPrecision(12)));
  }

  function plotOptions({ xUnit, timeAxisScale, lines, memoryLines }: VnaScene, width: number, height: number): uPlot.Options {
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axisColor = cssColor("--uplot-axis", "#5a6068");
    const rangeOf = (scale: "y" | "y2") => (_u: uPlot, min: number, max: number): uPlot.Range.MinMax => {
      const fixed = ranges[scale];
      return fixed === null ? [min, max] : [fixed.min, fixed.max];
    };
    const yUnit = lines.find((line) => line.scale === "y")?.unit ?? "";
    const ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] => tickTexts(splits, step);
    const xAxis: uPlot.Axis = { ...axisStyle("x", grid, axisColor), label: axisTitle(format === "time" ? timeAxisScale.unit : xUnit), values: ticks };
    if (format === "time") {
      xAxis.values = (_u: uPlot, splits: number[]) => splits.map((value) => timeTick(value, timeAxisScale.factor));
    }
    const axes: uPlot.Axis[] = [
      xAxis,
      { ...axisStyle("y", grid, axisColor), scale: "y", values: ticks, label: axisTitle(yUnit, axis_names[format]) },
    ];
    const scales: uPlot.Scales = { x: { time: false }, y: { range: rangeOf("y") } };
    if (format === "magphase") {
      scales.y2 = { range: rangeOf("y2") };
      axes.push({ ...axisStyle("y", null, axisColor), scale: "y2", values: ticks, side: 1, label: axisTitle("°") });
    }
    const drawn = [...lines, ...memoryLines];
    return {
      width,
      height,
      scales,
      padding: [8, format === "magphase" ? 0 : plot_padding_right, 0, 0],
      legend: { show: false },
      // A double click keeps the zoom: the plot's button ends it.
      cursor: { bind: { dblclick: () => () => null } },
      plugins: [
        cursorTags((u, left, top) => {
          const at = (px: number): number => (format === "time" ? u.posToVal(px, "x") : frameX(u.posToVal(px, "x"), xUnit));
          return {
            x: readoutText(at(left), format === "time" ? xUnit : (frame?.header.x.unit ?? ""), Math.abs(at(left + 1) - at(left))),
            y: levelText(u.posToVal(top, "y"), yUnit),
            ...(format === "magphase" ? { y2: levelText(u.posToVal(top, "y2"), "°") } : {}),
          };
        }, {
          text: (_u, index, value) => {
            const all = [...lines, ...memoryLines];
            const line = all[index - 1];
            const text = line === undefined ? "" : `${numberText(value.toFixed(2))}${line.unit === "" ? "" : ` ${line.unit}`}`;
            return line === undefined ? null : all.length > 1 ? `${line.label} ${text}` : text;
          },
        }),
      ],
      series: [{}, ...drawn.map((line) => ({ label: line.label, scale: line.scale, stroke: cssColor(colorOf(line), "#0057b8"), width: 1.5, ...(line.memory === undefined ? {} : { dash: memoryDash(line.memory.slot) }) }))],
      axes,
      hooks: {
        // the scene of the moment: the plot outlives a frame
        draw: [
          (u) => scene !== null && drawLimitArt(u, scene),
          (u) => scene !== null && format === "time" && drawTimeArt(u, scene, badgesShown),
          (u) => scene !== null && drawMarkerLines(u, scene, container?.parentElement?.querySelector(".rocorner")),
          drawClip,
        ],
        setScale: [onScale],
      },
    };
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      controls: viewControls,
      picture,
      menu: () => [sweepSettingsEntry(showProvenance, () => (showProvenance = !showProvenance))],
    }),
  );
</script>

{#snippet viewControls()}
    {#if format === "phase" || format === "magphase"}
      <label class="option">
        <input type="checkbox" checked={unwrap} onchange={(event) => onSettings({ unwrap: event.currentTarget.checked })} />
        Unwrap
      </label>
    {/if}
    {#if format === "time"}
      <label class="option">
        <input type="checkbox" checked={timeDistance} onchange={(event) => onSettings({ time_distance: event.currentTarget.checked })} />
        Distance
      </label>
      {#if timeDomain?.mode === "bandpass"}
        <label class="option">
          <input type="checkbox" checked={settings.time_db === true} onchange={(event) => onSettings({ time_db: event.currentTarget.checked })} />
          dB
        </label>
      {/if}
    {/if}
{/snippet}

<figure class="plot">
  <div class="canvas-wrap">
    <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
    <div
      bind:this={container}
      class="plot-canvas"
      data-vna-view={view}
      data-stream={stream.id}
      data-stale={stale ? "true" : "false"}
      role="application"
      aria-label={format === "time" ? plotName : `${plotName}; the arrow keys move the marker`}
      tabindex="0"
      title={format === "time" ? undefined : key_help}
      onpointerdown={gestures.onPointerDown}
      onpointermove={gestures.onPointerMove}
      onpointerup={gestures.onPointerUp}
      onpointerleave={gestures.onPointerUp}
      onpointercancel={gestures.onPointerUp}
      onkeydown={onKeyDown}
      oncontextmenu={(event) => onContextMenu(event)}
    ></div>
    <AxisControl name={format === "magphase" ? "Magnitude" : "Y"} unit={units.y} read={() => shownRange(plot, "y")}
      onSet={(range) => setRange("y", range)} onFit={() => fitOnce("y")} onAuto={() => setRange("y", "auto")} onReset={() => setRange("y", null)} />
    {#if format === "magphase"}
      <AxisControl name="Phase" side="right" unit={units.y2} read={() => shownRange(plot, "y2")}
        onSet={(range) => setRange("y2", range)} onFit={() => fitOnce("y2")} onAuto={() => setRange("y2", "auto")} onReset={() => setRange("y2", null)} />
    {/if}
    <PlotBadges {session} streamId={stream.id} left="84px" onVisible={onBadgesVisible} />
    <ReadoutCorner rows={corner} limits={limitCorner} warnings={timeNotice.warnings} onMenu={onContextMenu} />
    {#if zoom !== null}
      <ZoomButtons {session} window={zoom} canSweep={format !== "time" && zoom.hz} left={zoom.left} low={badgesShown} onReset={resetZoom} />
    {/if}
  </div>
  {#if format === "time" && (timeDomain?.mode ?? "off") === "off"}
    <p class="message">Time domain is off: Traces › Time domain</p>
  {:else if timeNotice.reason !== ""}
    <p class="message" data-time-reason>{timeNotice.reason}</p>
  {:else if (scene?.missing ?? "") !== ""}
    <p class="message" data-curve-reason>{scene?.missing}</p>
  {/if}
  {#if showProvenance}
    <p class="provenance">{provenanceText}</p>
  {/if}
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
</figure>

<style>
  .plot {
    margin: 0;
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
  }
  .option {
    font-weight: normal;
  }
  .canvas-wrap {
    position: relative;
    flex: 1;
    min-height: 0;
    display: flex;
  }
  .plot-canvas {
    width: 100%;
    flex: 1;
    min-height: 0;
    min-width: 0;
  }
  .plot-canvas[data-stale="true"] {
    opacity: 0.35;
  }
  .message {
    color: var(--danger);
    margin: 0;
  }
</style>
