<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import PlotBadges from "./PlotBadges.svelte";
  import ZoomButtons from "./ZoomButtons.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { plot_padding_right } from "./lib/waterfall";
  import { cornerRows, frameX } from "./lib/readout";
  import type { LimitCorner, MarkerSetting } from "./lib/measure";
  import type { MeasurementHeadline } from "./lib/measurement";
  import { formatSI, levelText, pointSpacing, readoutText } from "./lib/format";
  import { keyAction, key_help, type KeyAction, type KeyContext } from "./lib/keys";
  import { axisScale, axisStyle, axisTitle, cssColor, drawFailing, failingPoints, isLeftOut, limitColor, limitStroke, logSplits, pixelRatio, plot_font, seriesColor, seriesName, tickTexts, type PlotUnit } from "./lib/plot";
  import { aspectOf, plotPicture } from "./lib/picture_plot";
  import type { DeviceSession } from "./lib/session.svelte";
  import AxisControl from "./AxisControl.svelte";
  import type { Underlay } from "./lib/spectral2d";
  import { drawClipSigns, type Range } from "./lib/axis";
  import { cursorTags, drawLineNames } from "./lib/cursor_tags";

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
    limits?: LimitCorner | null;
    measurement?: MeasurementHeadline | null;
    onDown: (id: string) => void;
    onMove: (id: string, x: number) => void;
    onKey?: (action: NonNullable<KeyAction>) => void; // unset: a plot without markers of its own
    onMenu: (event: MouseEvent, x: number | null, hit: string, resetZoom: (() => void) | undefined, level?: number | null) => void;
    onRange: (range: Range) => void;
    onFit: () => void;
    onAutoRange: () => void;
    onResetRange: () => void;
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
  let fittedX: [number, number] | null = null;
  let dragId = "";
  let downClientX = 0;
  let dragged = false;
  let observer: ResizeObserver | null = null;
  // null while Autoscale is on
  let fixed: Range | null = null;
  // `left` is the plot area's left edge.
  let zoom = $state.raw<{ min: number; max: number; left: number } | null>(null);
  let badgesShown = $state(false);

  function shownRange(): (Range & { top: number; height: number }) | null {
    const { min, max } = plot?.scales.y ?? {};
    return plot === null || min === undefined || max === undefined ? null : { min, max, top: plot.over.offsetTop, height: plot.over.clientHeight };
  }

  export function picture(width: number, height: number): HTMLCanvasElement {
    const names = unit.data.series.map((series, index) => ({ name: seriesName(series), color: seriesColor(series, index), values: series.values }));
    return plotPicture((w, h) => plotOptions(unit, w, h), uPlotData(unit), plot, { width, height }, unit.data.series.length > 1 ? names : [], unit.data.series.map(seriesName));
  }

  export const aspect = (): number => aspectOf(container);
  const label_room = 60; // CSS px between the labels of a logarithmic axis

  /** Within the data's window, as a drag would. */
  export function zoomTo(from: number, to: number): void {
    const xs = unit.data.x;
    const margin = 0.02 * (to - from);
    plot?.setScale("x", { min: Math.max(xs[0], from - margin), max: Math.min(xs[xs.length - 1], to + margin) });
  }

  onMount(() => {
    observer = new ResizeObserver(() => {
      const el = container;
      if (el !== null && plot !== null) {
        plot.setSize({ width: el.clientWidth, height: el.clientHeight });
      }
    });
    if (container !== null) {
      observer.observe(container);
    }
    return () => {
      observer?.disconnect();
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
      ...current.data.series.map((series) => `${series.id}:${series.unit}:${series.color ?? ""}`),
      current.axis === null ? "auto" : "fixed",
      current.logX ?? "",
      scheme,
    ].join("|");
    fixed = current.axis;
    const xs = current.data.x;
    const extent: [number, number] = [xs[0], xs[xs.length - 1]];
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      zoom = null;
      plotKey = key;
      plot = new uPlot(plotOptions(current, el.clientWidth, el.clientHeight), uPlotData(current), el);
      register?.(plot);
      fittedX = extent;
    } else if (fittedX === null || fittedX[0] !== extent[0] || fittedX[1] !== extent[1]) {
      // The zoom on the old window goes with it.
      fittedX = extent;
      plot.setData(uPlotData(current));
    } else {
      const min = plot.scales.x.min;
      const max = plot.scales.x.max;
      if (min === undefined || max === undefined || (min === extent[0] && max === extent[1])) {
        plot.setData(uPlotData(current));
      } else {
        // setScale commits the redraw.
        plot.setData(uPlotData(current), false);
        plot.setScale("x", { min, max });
      }
    }
    if (fixed !== null && (plot.scales.y.min !== fixed.min || plot.scales.y.max !== fixed.max)) {
      plot.setScale("y", fixed);
    }
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    // for the specs that drag a marker
    const drawn = plot;
    el.dataset.markerPos = unit.markers.map((marker) => `${marker.id}:${Math.round(drawn.valToPos(marker.x, "x", true))},${Math.round(drawn.valToPos(marker.y, "y", true))}`).join(";");
    el.dataset.memory = current.memoryNames.map((memory) => memory.name).join(",");
    el.dataset.points = (unit.points ?? []).map((point) => (point.final ? "final" : "peak")).join(",");
    // for the specs: where the marks and the lines stand, in canvas pixels
    const spot = (x: number, y: number): string => `${Math.round(drawn.valToPos(x, "x", true))},${Math.round(drawn.valToPos(y, "y", true))}`;
    el.dataset.pointPos = (unit.points ?? []).map((point) => spot(point.x, point.y)).join(";");
    // the states of the limit lines' pieces: the art's, then each line's
    el.dataset.limitStates = [(unit.art?.segments ?? []).map((segment) => segment.state ?? "none"), ...current.data.series.map((series) => (series.pieces ?? []).map((piece) => piece.state ?? "none"))].filter((states) => states.length > 0).map((states) => states.join()).join("|");
    el.dataset.logX = current.logX ?? "";
    el.dataset.series = String(current.data.series.length);
    el.dataset.xUnit = axisScale(current.data.x, current.data.xUnit).unit;
    el.dataset.yUnit = current.data.series[0]?.unit ?? "";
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
        const most = u.bbox.width / window.devicePixelRatio / 60;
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
    const ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] => tickTexts(splits, step);
    const hooks: uPlot.Hooks.Arrays = {
      drawAxes: [(u) => underlay?.draw(u, plotXUnit)],
      draw: [drawArt, drawDisplayLine, drawLimits, drawPoints, drawMarkers, drawClip],
      // The split plots share the x scale.
      setScale: [(u, key) => {
        if (key === "x") {
          if (container !== null) {
            container.dataset.xMin = String(u.scales.x.min ?? "");
            container.dataset.xMax = String(u.scales.x.max ?? "");
          }
          zoom = zoomOf(u);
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
        { ...axisStyle("y", grid, axis_color), label: axisTitle(data.series[0]?.unit ?? "", current.yName), values: current.logY === true ? powers : ticks },
      ],
    };
  }

  function zoomOf(u: uPlot): { min: number; max: number; left: number } | null {
    const xs = u.data[0] as ArrayLike<number>;
    const { min, max } = u.scales.x;
    const slack = 1e-9 * (xs[xs.length - 1] - xs[0]);
    if (min === undefined || max === undefined || (min <= xs[0] + slack && max >= xs[xs.length - 1] - slack)) {
      return null;
    }
    return { min: frameX(min, plotXUnit), max: frameX(max, plotXUnit), left: u.over.offsetLeft };
  }

  function resetZoom(): void {
    const xs = unit.data.x;
    plot?.setScale("x", { min: xs[0], max: xs[xs.length - 1] });
  }

  function drawLimits(u: uPlot): void {
    const failed = unit.data.series.filter((series) => series.failing !== undefined);
    if (container !== null) {
      container.dataset.failing = failed.map((series) => series.id).join(",");
    }
    const ctx = u.ctx;
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    for (const series of failed) {
      const at = (index: number): [number, number] => [u.valToPos(unit.data.x[index], "x", true), u.valToPos(series.values[index], "y", true)];
      drawFailing(ctx, at, failingPoints(unit.data.x, series.values, series.failing!), pixelRatio());
    }
    ctx.restore();
  }

  function drawArt(u: uPlot): void {
    const art = unit.art;
    // for the specs: where the pieces stand, in canvas pixels
    if (container !== null) {
      const spot = (x: number, y: number): string => `${Math.round(u.valToPos(x, "x", true))},${Math.round(u.valToPos(y, "y", true))}`;
      container.dataset.segments = (art?.segments ?? []).map((segment) => `${spot(segment.from, segment.y)},${spot(segment.to, segment.y2 ?? segment.y)}`).join(";");
    }
    if (art === undefined || art === null) {
      return;
    }
    const ctx = u.ctx;
    const ratio = pixelRatio();
    ctx.save();
    const trace = cssColor("--uplot-trace-1", "#0057b8");
    ctx.globalAlpha = 0.12;
    ctx.fillStyle = trace;
    for (const band of art.bands) {
      const from = u.valToPos(band.from, "x", true);
      const to = u.valToPos(band.to, "x", true);
      if (!Number.isFinite(from) || !Number.isFinite(to)) {
        continue;
      }
      ctx.fillRect(Math.min(from, to), u.bbox.top, Math.abs(to - from), u.bbox.height);
    }
    ctx.globalAlpha = 1;
    ctx.strokeStyle = cssColor("--uplot-axis", "#5a6068");
    ctx.lineWidth = ratio;
    for (const line of art.lines) {
      const x = u.valToPos(line.x, "x", true);
      if (!Number.isFinite(x)) {
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(x, u.bbox.top);
      ctx.lineTo(x, u.bbox.top + u.bbox.height);
      ctx.stroke();
    }
    for (const hline of art.hlines ?? []) {
      const y = u.valToPos(hline.y, "y", true);
      if (!Number.isFinite(y)) {
        continue;
      }
      ctx.beginPath();
      if (hline.dashed === true) {
        ctx.setLineDash([4 * ratio, 4 * ratio]);
      }
      ctx.moveTo(u.bbox.left, y);
      ctx.lineTo(u.bbox.left + u.bbox.width, y);
      ctx.stroke();
      ctx.setLineDash([]);
    }
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    for (const segment of art.segments ?? []) {
      const from = u.valToPos(segment.from, "x", true);
      const to = u.valToPos(segment.to, "x", true);
      const y = u.valToPos(segment.y, "y", true);
      const end = u.valToPos(segment.y2 ?? segment.y, "y", true);
      if (![from, to, y, end].every(Number.isFinite)) {
        continue;
      }
      ctx.strokeStyle = limitColor(segment.state);
      // thicker where over: not by colour alone
      ctx.lineWidth = (segment.state === "fail" ? 3.5 : 2) * ratio;
      ctx.beginPath();
      ctx.setLineDash(segment.dashed === true ? [6 * ratio, 4 * ratio] : []);
      ctx.moveTo(from, y);
      ctx.lineTo(to, end);
      ctx.stroke();
      if (segment.label !== undefined) {
        ctx.font = `${11 * ratio}px ${plot_font}`;
        ctx.textAlign = "right";
        ctx.fillStyle = cssColor("--text", "#1b1f24");
        ctx.fillText(segment.label, Math.min(to, u.bbox.left + u.bbox.width) - 2 * ratio, end + 13 * ratio);
      }
    }
    ctx.restore();
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "center";
    ctx.lineJoin = "round";
    ctx.lineWidth = 3 * ratio;
    for (const mark of art.marks) {
      const x = u.valToPos(mark.x, "x", true);
      const y = u.valToPos(mark.y, "y", true);
      if (!Number.isFinite(x) || !Number.isFinite(y)) {
        continue;
      }
      const size = 3.5 * ratio;
      ctx.beginPath();
      ctx.moveTo(x, y - size);
      ctx.lineTo(x + size, y);
      ctx.lineTo(x, y + size);
      ctx.lineTo(x - size, y);
      ctx.closePath();
      ctx.fillStyle = trace;
      ctx.fill();
      // A halo of the background keeps the trace line from crossing the name.
      ctx.strokeStyle = cssColor("--bg", "#ffffff");
      ctx.strokeText(mark.label, x, y - 6 * ratio - size);
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillText(mark.label, x, y - 6 * ratio - size);
    }
    ctx.restore();
  }

  function drawDisplayLine(u: uPlot): void {
    const level = unit.displayLine;
    if (container !== null) {
      container.dataset.displayLine = level === undefined ? "" : String(level);
    }
    const y = level === undefined ? NaN : u.valToPos(level, "y", true);
    const { left, top, width, height } = u.bbox;
    if (level === undefined || !(y >= top && y <= top + height)) {
      return;
    }
    const ctx = u.ctx;
    const ratio = pixelRatio();
    ctx.save();
    ctx.strokeStyle = ctx.fillStyle = cssColor("--accent", "#0057b8");
    ctx.lineWidth = ratio;
    ctx.beginPath();
    ctx.moveTo(left, y);
    ctx.lineTo(left + width, y);
    ctx.stroke();
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "left";
    const below = y - top < 16 * ratio;
    ctx.textBaseline = below ? "top" : "bottom";
    ctx.fillText(valueText(level, unit.data.series[0]?.unit ?? ""), left + 4 * ratio, y + (below ? 3 : -2) * ratio);
    ctx.restore();
  }

  function drawPoints(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = pixelRatio();
    const size = 5 * ratio;
    ctx.save();
    ctx.lineWidth = 2 * ratio;
    for (const point of unit.points ?? []) {
      const x = u.valToPos(point.x, "x", true);
      const y = u.valToPos(point.y, "y", true);
      if (x < u.bbox.left || x > u.bbox.left + u.bbox.width || y < u.bbox.top || y > u.bbox.top + u.bbox.height) {
        continue;
      }
      const fail = point.fail === true ? cssColor("--danger", "#b3261e") : null;
      ctx.beginPath();
      if (point.final || point.shape === "diamond") {
        ctx.moveTo(x, y - size);
        ctx.lineTo(x + size, y);
        ctx.lineTo(x, y + size);
        ctx.lineTo(x - size, y);
        ctx.closePath();
        if (point.final) {
          ctx.fillStyle = fail ?? cssColor(`--uplot-trace-${point.color}`, "#0057b8");
          ctx.fill();
          ctx.lineWidth = ratio;
        } else {
          ctx.lineWidth = 2 * ratio;
        }
      } else {
        ctx.moveTo(x - size, y - size);
        ctx.lineTo(x + size, y + size);
        ctx.moveTo(x - size, y + size);
        ctx.lineTo(x + size, y - size);
        ctx.lineWidth = 2 * ratio;
      }
      ctx.strokeStyle = fail ?? cssColor("--text", "#1b1f24");
      ctx.stroke();
    }
    ctx.restore();
  }

  function drawMarkers(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = pixelRatio();
    ctx.save();
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "center";
    ctx.textBaseline = "alphabetic";
    drawLineNames(u, unit.memoryNames);
    for (const marker of unit.markers) {
      if (isLeftOut(marker.id)) {
        continue;
      }
      const cx = u.valToPos(marker.x, "x", true);
      const cy = u.valToPos(marker.y, "y", true);
      if (!Number.isFinite(cx) || !Number.isFinite(cy)) {
        continue;
      }
      const size = 5 * ratio;
      if (marker.left !== undefined && marker.right !== undefined) {
        const left = u.valToPos(marker.left, "x", true);
        const right = u.valToPos(marker.right, "x", true);
        ctx.fillRect(left, cy - ratio, Math.max(right - left, ratio), 2 * ratio);
        ctx.fillRect(left - ratio, cy - size, 2 * ratio, 2 * size);
        ctx.fillRect(right - ratio, cy - size, 2 * ratio, 2 * size);
        ctx.textAlign = "left";
        ctx.fillText(marker.id, right + 2 * size, cy + 4 * ratio);
        ctx.textAlign = "center";
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(cx, cy - 2 * ratio);
      ctx.lineTo(cx - size, cy - 2 * ratio - 1.6 * size);
      ctx.lineTo(cx + size, cy - 2 * ratio - 1.6 * size);
      ctx.closePath();
      ctx.fill();
      ctx.fillText(marker.id, cx, cy - 7 * ratio - 1.6 * size);
      if (marker.noise !== undefined) {
        ctx.fillText(levelText(marker.noise, `${marker.unit ?? ""}/Hz`), cx, cy + 12 * ratio);
      }
    }
    ctx.restore();
  }

  /** The sides stand in `data-clip`. */
  function drawClip(u: uPlot): void {
    if (container !== null) {
      container.dataset.clip = unit.logY === true ? "" : drawClipSigns(u, cssColor("--text", "#1b1f24"));
      container.dataset.yMin = String(u.scales.y.min ?? "");
      container.dataset.yMax = String(u.scales.y.max ?? "");
    }
  }

  function uPlotData(current: PlotUnit): uPlot.AlignedData {
    // uPlot skips null only: a leading NaN would make its autoscaled range NaN.
    return [current.data.x, ...current.data.series.map((series) => (series.values.includes(NaN) ? Array.from(series.values, (value) => (Number.isNaN(value) ? null : value)) : series.values))];
  }

  function frameXAt(event: MouseEvent): number | null {
    if (plot === null) {
      return null;
    }
    const rect = plot.root.getBoundingClientRect();
    const value = plot.posToVal(event.clientX - rect.left - plot.bbox.left, "x");
    return Number.isFinite(value) ? frameX(value, plotXUnit) : null;
  }

  /** Within 8 px in x at any height: on a noisy trace the point jumps with every sweep. */
  function markerAt(event: MouseEvent): string {
    if (plot === null || unit.markers.length === 0) {
      return "";
    }
    const rect = plot.root.getBoundingClientRect();
    // valToPos includes no offset of the plot area.
    const px = event.clientX - rect.left - plot.bbox.left;
    const py = event.clientY - rect.top - plot.bbox.top;
    let best = "";
    let bestDx = 8;
    let bestDy = Infinity;
    for (const marker of unit.markers) {
      const mx = plot.valToPos(marker.x, "x", false);
      const my = plot.valToPos(marker.y, "y", false);
      if (!Number.isFinite(mx) || !Number.isFinite(my)) {
        continue;
      }
      const dx = Math.abs(mx - px);
      const dy = Math.abs(my - py);
      if (dx < bestDx || (dx === bestDx && dy < bestDy)) {
        bestDx = dx;
        bestDy = dy;
        best = marker.id;
      }
    }
    return best;
  }

  function onContextMenu(event: MouseEvent): void {
    const top = plot === null ? NaN : event.clientY - plot.over.getBoundingClientRect().top;
    const level = plot !== null && top >= 0 && top <= plot.over.clientHeight ? Number(plot.posToVal(top, "y").toPrecision(4)) : null;
    onMenu(event, frameXAt(event), markerAt(event), zoom === null ? undefined : resetZoom, level);
  }

  function onPointerDown(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    downClientX = event.clientX;
    dragged = false;
    dragId = markerAt(event);
    // uPlot reads drag.x live, so its zoom stays off for the whole gesture.
    if (plot !== null && plot.cursor.drag !== undefined) {
      plot.cursor.drag.x = dragId === "";
    }
    if (dragId !== "") {
      onDown(dragId);
      if (container !== null) {
        container.style.cursor = "grabbing";
      }
    }
  }

  function onPointerMove(event: PointerEvent): void {
    if (Math.abs(event.clientX - downClientX) > 3) {
      dragged = true;
    }
    if (dragId !== "") {
      if (dragged) {
        const x = frameXAt(event);
        if (x !== null) {
          onMove(dragId, x);
        }
      }
      return;
    }
    if (container !== null) {
      container.style.cursor = markerAt(event) === "" ? "" : "grab";
    }
  }

  function onPointerUp(): void {
    dragId = "";
    if (container !== null) {
      container.style.cursor = "";
    }
  }

  function onKeyDown(event: KeyboardEvent): void {
    if (onKey === undefined) {
      return;
    }
    if (unit.xs.length === 0) {
      return;
    }
    const activeReadout = unit.readouts.find((readout) => readout.id === activeId);
    const context: KeyContext = {
      markers,
      activeId,
      activeX: activeReadout !== undefined && activeReadout.found ? (activeReadout.x ?? null) : null,
      step: unit.xs.length > 1 ? unit.xs[1] - unit.xs[0] : 0,
      window: unit.xs[unit.xs.length - 1] - unit.xs[0],
      centre: (unit.xs[0] + unit.xs[unit.xs.length - 1]) / 2,
    };
    const action = keyAction(event.key, event.shiftKey, context);
    if (action === null) {
      return;
    }
    event.preventDefault();
    onKey(action);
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
    onpointerdown={onPointerDown}
    onpointermove={onPointerMove}
    onpointerup={onPointerUp}
    onpointerleave={() => (dragId = "")}
    onkeydown={onKeyDown}
    oncontextmenu={onContextMenu}
  ></div>
  {#if unit.logY !== true}
    <AxisControl
      name={unit.trace === undefined ? "Level" : `T${unit.trace} level`}
      unit={unit.data.series[0]?.unit ?? ""}
      read={shownRange}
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
  <ReadoutCorner rows={corner} limits={limits} measurement={measurement} onMenu={(event, id) => onMenu(event, null, id, undefined)} />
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
