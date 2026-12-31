<script lang="ts">
  import { pixelRatio } from "./lib/picture_mode";
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import PlotBadges from "./PlotBadges.svelte";
  import ZoomButtons from "./ZoomButtons.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
    import { cornerRows, frameX } from "./lib/readout";
  import type { LimitCorner, MarkerSetting } from "./lib/measure";
  import type { MeasurementHeadline } from "./lib/measurement";
  import { formatSI, levelText, pointSpacing, readoutText } from "./lib/format";
  import { key_help, type KeyAction } from "./lib/keys";
  import { markerKey, plotGestures, zoomOf } from "./lib/plot_gestures";
  import { fitToBox, setDataKeepingZoom, shownRange, axisScale, axisStyle, axisTitle, cssColor, limitStroke, logSplits, zoomWindow, seriesColor, seriesName, tickTexts, type PlotUnit, plot_padding_right } from "./lib/plot";
  import { aspectOf, plotPicture } from "./lib/picture_plot";
  import type { DeviceSession } from "./lib/session.svelte";
  import AxisControl from "./AxisControl.svelte";
  import type { Underlay } from "./lib/spectral2d";
  import { drawClipSigns, type Range } from "./lib/axis";
  import { cursorTags } from "./lib/cursor_tags";
  import { drawArt, drawDisplayLine, drawLimits, drawMarkers, drawPoints } from "./lib/trace_layers";

  let {
    session,
    unit,
    scheme,
    underlay = undefined,
    sweeps = false,
    stale,
    streamId,
    label,
    markers,
    activeId,
    frameXUnit,
    limits,
    measurement,
    results,
    warnings,
    onDown,
    onMove,
    onKey,
    onMenu,
    onScale,
    register,
    onRange,
    onFit,
    onAutoRange,
    onResetRange,
  }: {
    session: DeviceSession;
    unit: PlotUnit;
    scheme: "light" | "dark";
    underlay?: Underlay;
    sweeps?: boolean;
    stale: boolean;
    streamId: string;
    label: string;
    markers: MarkerSetting[];
    activeId: string;
    frameXUnit: string;
    limits?: LimitCorner[];
    measurement?: MeasurementHeadline | null;
    results?: { label: string; value: string }[];
    warnings?: string[];
    onDown?: (id: string) => void;
    onMove?: (id: string, x: number) => void;
    onKey?: (action: NonNullable<KeyAction>) => void; // unset: a plot without markers of its own
    onMenu?: (event: MouseEvent, x: number | null, hit: string, resetZoom: (() => void) | undefined, level?: number | null) => void;
    onRange?: (range: Range) => void;
    onFit?: () => void;
    onAutoRange?: () => void;
    onResetRange?: () => void;
    onScale?: (plot: uPlot) => void;
    register?: (plot: uPlot | null) => void;
  } = $props();

  const corner = $derived(cornerRows(unit.readouts, frameXUnit, activeId, pointSpacing(unit.xs)));

  let container = $state<HTMLDivElement | null>(null);
  // Built for one set of units, level axis and colour scheme; any change rebuilds it.
  let plot: uPlot | null = null;
  let plotKey = "";
  let plotXUnit = "";
  // A change of the data's window refits and drops the zoom; the frames between keep it.
  let fittedX: [number, number] = [0, 0];
  // null while Autoscale is on
  let fixed: Range | null = null;
  // `left` is the plot area's left edge.
  let zoom = $state.raw<{ min: number; max: number; left: number } | null>(null);
  let badgesShown = $state(false);

  export function picture(width: number, height: number): HTMLCanvasElement {
    const names = unit.data.series.map((series, index) => ({ name: seriesName(series), color: seriesColor(series, index), values: series.values }));
    return plotPicture((w, h) => plotOptions(unit, w, h), uPlotData(unit), plot, { width, height }, unit.data.series.length > 1 ? names : [], unit.data.series.map(seriesName));
  }

  export const aspect = (): number => aspectOf(container);
  const label_room = 60; // CSS px between the labels of a logarithmic axis

  /** Within the data's window, as a drag would. */
  export function zoomTo(from: number, to: number): void {
    const window = zoomWindow(from, to, unit.data.x);
    if (window !== null) {
      plot?.setScale("x", window);
    }
  }

  onMount(() => {
    const unfit = fitToBox(container, () => plot);
    return () => {
      unfit();
      plot?.destroy();
      plot = null;
      plotKey = "";
      register?.(null);
    };
  });

  $effect(() => {
    const el = container;
    const current = unit;
    if (el === null) {
      return;
    }
    plotXUnit = current.data.xUnit;
    const key = [
      current.key,
      axisScale(current.data.x, current.data.xUnit).unit,
      yScale(current).unit,
      ...current.data.series.map((series) => `${series.id}:${series.unit}:${series.color ?? ""}`),
      current.axis === null ? "auto" : "fixed",
      current.logX ?? "",
      scheme,
    ].join("|");
    fixed = current.axis;
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      zoom = null;
      plotKey = key;
      plot = new uPlot(plotOptions(current, el.clientWidth, el.clientHeight), uPlotData(current), el);
      register?.(plot);
      fittedX = [current.data.x[0], current.data.x[current.data.x.length - 1]];
    } else {
      fittedX = setDataKeepingZoom(plot, uPlotData(current), fittedX);
    }
    if (fixed !== null && (plot.scales.y.min !== fixed.min || plot.scales.y.max !== fixed.max)) {
      plot.setScale("y", fixed);
    }
  });

  // A new underlay repaints; the traces' paths stay.
  $effect(() => {
    if (underlay !== undefined) {
      plot?.redraw(false);
    }
  });

  const valueText = (value: number, of: string): string => (unit.logY === true ? `${+value.toPrecision(2)} ${of}` : levelText(value, of));

  function plotOptions(current: PlotUnit, width: number, height: number): uPlot.Options {
    const data = current.data;
    const scales: uPlot.Scales = { x: { time: false } };
    if (current.logX === "window") {
      scales.x = { time: false, distr: 3, range: (_u, min, max) => [min, max] };
    } else if (current.logX === "decades") {
      // Whole decades, so the axis holds while the ends move.
      scales.x = {
        time: false,
        distr: 3,
        range: (u, min, max) => {
          const xs = u.data[0] as ArrayLike<number>;
          const whole = min === xs[0] && max === xs[xs.length - 1];
          return whole ? [10 ** Math.floor(Math.log10(min)), 10 ** Math.ceil(Math.log10(max))] : [min, max];
        },
      };
    }
    if (current.axis !== null) {
      scales.y = { ...(current.logY === true ? { distr: 3 } : {}), range: (_u, min, max) => (fixed === null ? [min, max] : [fixed.min, fixed.max]) };
    }
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axis_color = cssColor("--uplot-axis", "#5a6068");
    // the values stay in s
    const time = axisScale(data.x, data.xUnit);
    const x_ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] =>
      tickTexts(splits.map((value) => value / time.factor), step / time.factor);
    const decades = (_u: uPlot, splits: number[]): string[] =>
      splits.map((value) => {
        if (value === null || Math.abs(Math.log10(value) % 1) > 1e-9) {
          return "";
        }
        const shown = formatSI(value, data.xUnit);
        return `${shown.mantissa} ${shown.unit}`;
      });
    const window_ticks = {
      splits: (u: uPlot, _axis: number, min: number, max: number): number[] => {
        const most = u.bbox.width / pixelRatio() / 60;
        const splits = logSplits(min, max, most);
        return splits.length > 2 ? splits : Array.from({ length: 5 }, (_, at) => Number((min + (at / 4) * (max - min)).toPrecision(4)));
      },
      filter: (_u: uPlot, splits: number[]): number[] => splits,
      // From the top of the range down, so the round upper value of a decade keeps its label.
      values: (u: uPlot, splits: number[]): string[] => {
        const labels = splits.map(() => "");
        let taken = Infinity;
        for (let at = splits.length - 1; at >= 0; --at) {
          const position = u.valToPos(splits[at], "x");
          if (taken - position >= label_room) {
            const shown = formatSI(Number(frameX(splits[at], data.xUnit).toPrecision(6)), frameXUnit);
            labels[at] = `${shown.mantissa} ${shown.unit}`;
            taken = position;
          }
        }
        return labels;
      },
    };
    const powers = (_u: uPlot, splits: number[]): string[] => splits.map((value) => (value === null || Math.abs(Math.log10(value) % 1) > 1e-9 ? "" : String(+value.toPrecision(1))));
    const level = yScale(current);
    const ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] => tickTexts(splits.map((value) => value / level.factor), step / level.factor);
    const hooks: uPlot.Hooks.Arrays = {
      drawAxes: [(u) => underlay?.draw(u, plotXUnit)],
      draw: layers,
      // The split plots share the x scale.
      setScale: [(u, key) => {
        if (key === "x") {
          if (container !== null) {
            container.dataset.xMin = String(u.scales.x.min ?? "");
            container.dataset.xMax = String(u.scales.x.max ?? "");
          }
          zoom = zoomOf(u, u.data[0], plotXUnit);
          onScale?.(u);
        }
      }],
    };
    return {
      width,
      height,
      // uPlot's x scale is a time scale by default.
      scales,
      // A double click keeps the zoom: the plot's button ends it.
      cursor: { bind: { dblclick: () => () => null } },
      plugins: [
        cursorTags((u, left, top) => ({
          x: readoutText(frameX(u.posToVal(left, "x"), plotXUnit), frameXUnit, Math.abs(frameX(u.posToVal(left + 1, "x"), plotXUnit) - frameX(u.posToVal(left, "x"), plotXUnit))),
          y: valueText(u.posToVal(top, "y"), unit.data.series[0]?.unit ?? ""),
        }), {
          highest: true,
          text: (_u, index, value) => {
            const series = unit.data.series[index - 1];
            if (series === undefined || series.id.startsWith("line:")) {
              return null;
            }
            const several = unit.data.series.filter((one) => !one.id.startsWith("line:")).length > 1;
            return `${several ? `${seriesName(series)} ` : ""}${valueText(value, series.unit)}`;
          },
        }),
      ],
      // Fixed sizes, so a waterfall tile above or below lines up with the plot area.
      padding: [8, current.logX !== undefined ? 2 * plot_padding_right : plot_padding_right, 0, 0], // room for the last decade's label
      legend: { show: false },
      hooks,
      series: [
        {},
        ...data.series.map((series, index) => ({
          label: series.id,
          // read at every draw: a state changes without a new plot
          stroke: series.pieces === undefined ? seriesColor(series, index) : (u: uPlot) => limitStroke(u, unit.data.series[index]?.pieces ?? []),
          width: series.pieces === undefined ? 1 : 2,
          ...(current.noDots === true ? { points: { show: false } } : {}),
          ...(series.dash === undefined ? {} : { dash: series.dash }),
        })),
      ],
      axes: [
        { ...axisStyle("x", grid, axis_color), label: current.xName ?? (current.logX === "window" ? "Frequency" : axisTitle(time.unit)), ...(current.logX === "window" ? window_ticks : { values: current.logX === "decades" ? decades : x_ticks }) },
        { ...axisStyle("y", grid, axis_color), label: axisTitle(level.unit, current.yName), values: current.logY === true ? powers : ticks },
      ],
    };
  }

  /** V, W and A take a prefix, by the axis in force or else the values. */
  function yScale(current: PlotUnit): { factor: number; unit: string } {
    // axisScale looks at the largest only; a gap is skipped there
    const largest = (values: ArrayLike<number>): number => (Array.prototype.reduce as (this: ArrayLike<number>, pick: (max: number, value: number) => number, from: number) => number).call(values, (max, value) => (Math.abs(value) > max ? Math.abs(value) : max), 0);
    const values = current.axis === null ? current.data.series.map((series) => largest(series.values)) : [current.axis.min, current.axis.max];
    return axisScale(values, current.data.series[0]?.unit ?? "");
  }

  function resetZoom(): void {
    const xs = unit.data.x;
    plot?.setScale("x", { min: xs[0], max: xs[xs.length - 1] });
  }

  const layers: ((u: uPlot) => void)[] = [
    (u) => drawArt(u, unit.art),
    (u) => drawDisplayLine(u, unit.displayLine, (level) => valueText(level, unit.data.series[0]?.unit ?? "")),
    (u) => drawLimits(u, unit.data.x, unit.data.series.filter((series) => series.failing !== undefined)),
    (u) => drawPoints(u, unit.points ?? []),
    (u) => drawMarkers(u, unit.markers, unit.memoryNames),
    drawClip,
    describe,
  ];

  /** The sides stand in `data-clip`. */
  function drawClip(u: uPlot): void {
    if (container !== null) {
      container.dataset.clip = unit.logY === true ? "" : drawClipSigns(u, cssColor("--text", "#1b1f24"));
    }
  }

  /** For the specs: what is drawn and where it stands, in canvas pixels. */
  function describe(u: uPlot): void {
    const el = container;
    if (el === null) {
      return;
    }
    const spot = (x: number, y: number): string => `${Math.round(u.valToPos(x, "x", true))},${Math.round(u.valToPos(y, "y", true))}`;
    el.dataset.xMin = String(u.scales.x.min ?? "");
    el.dataset.xMax = String(u.scales.x.max ?? "");
    el.dataset.yMin = String(u.scales.y.min ?? "");
    el.dataset.yMax = String(u.scales.y.max ?? "");
    el.dataset.markerPos = unit.markers.map((marker) => `${marker.id}:${spot(marker.x, marker.y)}`).join(";");
    el.dataset.memory = unit.memoryNames.map((memory) => memory.name).join(",");
    el.dataset.points = (unit.points ?? []).map((point) => (point.final ? "final" : "peak")).join(",");
    el.dataset.pointPos = (unit.points ?? []).map((point) => spot(point.x, point.y)).join(";");
    el.dataset.segments = (unit.art?.segments ?? []).map((segment) => `${spot(segment.from, segment.y)},${spot(segment.to, segment.y2 ?? segment.y)}`).join(";");
    el.dataset.failing = unit.data.series.filter((series) => series.failing !== undefined).map((series) => series.id).join(",");
    el.dataset.displayLine = unit.displayLine === undefined ? "" : String(unit.displayLine);
    // the states of the limit lines' pieces: the art's, then each line's
    el.dataset.limitStates = [(unit.art?.segments ?? []).map((segment) => segment.state ?? "none"), ...unit.data.series.map((series) => (series.pieces ?? []).map((piece) => piece.state ?? "none"))].filter((states) => states.length > 0).map((states) => states.join()).join("|");
    el.dataset.logX = unit.logX ?? "";
    el.dataset.series = String(unit.data.series.length);
    el.dataset.xUnit = axisScale(unit.data.x, unit.data.xUnit).unit;
    el.dataset.yUnit = unit.data.series[0]?.unit ?? "";
  }

  function uPlotData(current: PlotUnit): uPlot.AlignedData {
    // uPlot skips null only: a leading NaN would make its autoscaled range NaN.
    return [current.data.x, ...current.data.series.map((series) => (series.values.includes(NaN) ? Array.from(series.values, (value) => (Number.isNaN(value) ? null : value)) : series.values))];
  }

  const gestures = plotGestures({
    plot: () => plot,
    box: () => container,
    xUnit: () => plotXUnit,
    markers: () => unit.markers,
    onPick: (id) => onDown?.(id),
    onMove: (id, x) => onMove?.(id, x),
  });

  function onContextMenu(event: MouseEvent): void {
    const top = plot === null ? NaN : event.clientY - plot.over.getBoundingClientRect().top;
    const level = plot !== null && top >= 0 && top <= plot.over.clientHeight ? Number(plot.posToVal(top, "y").toPrecision(4)) : null;
    onMenu?.(event, gestures.frameXAt(event), gestures.markerAt(event), zoom === null ? undefined : resetZoom, level);
  }

  function onKeyDown(event: KeyboardEvent): void {
    if (onKey !== undefined) {
      markerKey(event, unit.xs, markers, activeId, unit.readouts, onKey, { traceNo: unit.trace, shown: zoom === null ? undefined : [zoom.min, zoom.max] });
    }
  }
</script>

<div class="plot-wrap">
  <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
  <div
    bind:this={container}
    class="plot-canvas"
    data-stream={streamId}
    data-stale={stale ? "true" : "false"}
    role="application"
    aria-label={onKey === undefined ? `${label} plot` : `${label} plot; the arrow keys move the marker`}
    tabindex="0"
    title={onKey === undefined ? undefined : key_help}
    onpointerdown={gestures.onPointerDown}
    onpointermove={gestures.onPointerMove}
    onpointerup={gestures.onPointerUp}
    onpointerleave={gestures.onPointerUp}
    onpointercancel={gestures.onPointerUp}
    onkeydown={onKeyDown}
    oncontextmenu={onContextMenu}
  ></div>
  {#if unit.logY !== true && onRange !== undefined && onFit !== undefined && onAutoRange !== undefined && onResetRange !== undefined}
    <AxisControl
      name={unit.trace === undefined ? "Level" : `T${unit.trace} level`}
      unit={unit.data.series[0]?.unit ?? ""}
      read={() => shownRange(plot, "y")}
      onSet={onRange}
      {onFit}
      onAuto={onAutoRange}
      onReset={onResetRange}
    />
  {/if}
  <PlotBadges {session} streamId={streamId} left="84px" onVisible={(visible) => (badgesShown = visible)} />
  {#if zoom !== null}
    <ZoomButtons {session} window={zoom} canSweep={sweeps && frameXUnit === "Hz"} left={zoom.left} low={badgesShown} onReset={resetZoom} />
  {/if}
  <ReadoutCorner rows={corner} limits={limits} measurement={measurement} {results} {warnings} onMenu={(event, id) => onMenu?.(event, null, id, undefined)} />
</div>

<style>
  .plot-wrap {
    position: relative;
    flex: 1;
    min-height: 0;
    min-width: 0;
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
</style>
