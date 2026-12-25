<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import { axisSetting, drawClipSigns, holdRange, levelRange, niceRange, withAxis, type Range } from "./lib/axis";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { axisScale, axisStyle, axisTitle, axisValues, cssColor, drawFailing, drawingPicture, failingPoints, isStale, pixelRatio, plot_font, plotProvenance, scaleFrequency, tickTexts, type Failing, frameStep } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import { plotPicture, type EdgeName } from "./lib/picture_plot";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import ZoomButtons from "./ZoomButtons.svelte";
  import { cornerRows, failingOf, frameX, measureOfFrame, placeMarker, plotX, sampleLimitLine, speed_of_light, timeDomainNotice, worstLimit, writableParameter, type MeasureHeader, type Readout, type TimeDomainReadout } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { levelsOfChannel } from "./lib/menu";
  import { keyAction, key_help, type KeyContext } from "./lib/keys";
  import { plot_padding_right } from "./lib/waterfall";
  import { formatQuantity, numberText, pointSpacing, readoutText } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { drawnMemories, drawnTraces, markerTraceNo, nameOf, traceOfMarker } from "./lib/traces";
  import { all_channels, buildLines, delayRange, isTransmission, magnitudeDb, memoryLines as linesOfMemory, roundedRange, markersOnChannel, shownChannels, timeAxis, timeResponse, type Format, type Line } from "./lib/vna";

  // The cartesian S-parameter views: log magnitude, phase, magnitude with phase on a second axis, VSWR, return loss,
  // group delay and the time domain of the tile's channel(s); the format is the view id.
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

  /** The gate's drawn interval and the faults' marks of the time domain view. */
  interface GateArt {
    start: number;
    stop: number;
    notch: boolean;
  }
  interface FaultArt {
    x: number;
    label: string;
  }

  const format = $derived(view.replace(/^vna_/, "") as Format);
  /** What the y axis of a format shows, where its unit does not tell it. */
  const axis_names: Partial<Record<Format, string>> = { logmag: "Magnitude", magphase: "Magnitude", returnloss: "Return loss", vswr: "VSWR", delay: "Group delay", time: "Magnitude" };
  const colorOf = (line: Line): string => `--uplot-trace-${line.color}`;
  const channels = $derived(stream.channels ?? []);
  // Magnitude with phase draws one channel on two axes; the other formats may draw every channel.
  const allowAll = $derived(format !== "magphase");
  const shown = $derived(shownChannels(settings, channels, format === "magphase" || format === "delay", allowAll));
  const unwrap = $derived(settings.unwrap === true);
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let container = $state<HTMLDivElement | null>(null);
  let plot: uPlot | null = null;
  let plotKey = "";
  // The data's x extent the plot was last fitted to. A change of it (a span or centre write) refits and drops the zoom;
  // between two such changes a drag-zoomed window survives the frames that follow.
  let fittedX: [number, number] | null = null;
  let observer: ResizeObserver | null = null;
  const tileId = getContext<string>("tileId");
  let control = $state<AxisControl | null>(null);
  let control2 = $state<AxisControl | null>(null);
  // The y units of the drawn scales, for the handles and the stored ranges.
  let units = $state({ y: "", y2: "" });
  // The ranges the scales take on the next redraw; the range functions of the plot read them.
  let ranges: { y: { min: number; max: number } | null; y2: { min: number; max: number } | null } = { y: null, y2: null };
  let lines: Line[] = [];
  let memoryLines: Line[] = [];
  let memoryNames: { name: string; x: number; y: number }[] = [];
  let xValues = new Float64Array(0);
  let xUnit = "";
  // The time domain view's x axis display prefix: the ticks and label read `20 ns`, the values stay in raw s or m so
  // the readout, the fault marks and the specs' x attributes keep the server's unit.
  let timeAxisScale = { factor: 1, unit: "" };
  let readout = $state("");
  // The ranges a fit of the sweep on screen gives.
  let fit: () => { y: Range | null; y2: Range | null } = () => ({ y: null, y2: null });

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));

  // The layer-2 markers of this stream and the plot interaction: a drag or the keyboard moves a marker. The plot's corner
  // lists the stream's markers beside the cursor readout, in the view's format of the server's point formats.
  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  // A tile of one S-parameter reads every marker on it; a tile of several reads each on its own and names it.
  const readouts = $derived.by(() => {
    const held = measureOfFrame(frame)?.markers ?? [];
    const only = shown.length === 1 ? shown[0] : null;
    if (only === null) {
      return held;
    }
    return markersOnChannel(held, only, (id) => measure.of(streamId).markers.find((marker) => marker.id === id)?.reference, (readout) => {
      const index = readout.memory === true ? -1 : (frame?.channels.findIndex((candidate) => candidate.id === only && candidate.complex) ?? -1);
      return frame === null || index < 0 ? null : { xs: axisValues(frame.header.x), values: frame.channels[index].values, delay: measureOfFrame(frame)?.delay?.[index] };
    });
  });
  const corner = $derived(cornerRows(readouts, frame?.header.x.unit ?? "", measure.active(streamId), frameStep(frame), format).map((row, at) => (shown.length > 1 ? { ...row, extra: `${readouts[at].channel.toUpperCase()} ${row.extra}` } : row)));
  // The limit lines' verdict reaches the VNA views too: the corner's worst margin beside the markers.
  const limitCorner = $derived(worstLimit(measureOfFrame(frame)?.limits));
  // The time domain view's notice: the transform's refusal as the view's empty-state text under the plot, and its
  // warnings in the readout corner.
  const timeNotice = $derived(format === "time" ? timeDomainNotice(measureOfFrame(frame)) : { reason: "", warnings: [] });
  // The full provenance of the shown frame behind its own toggle in the caption.
  let showProvenance = $state(false);
  let markerPoints: { id: string; x: number }[] = [];
  // The drawn limit lines and ripple brackets of the view's format, rebuilt with every frame.
  let limitArt: { id: string; values: number[]; color: string; failing?: Failing }[] = [];
  let rippleArt: { id: string; label: string; bands: { from: number; to: number; passed: boolean | null }[] }[] = [];
  // The time domain view's gate interval and fault marks, rebuilt with every frame.
  let gateArt: GateArt | null = null;
  let faultArt: FaultArt[] = [];
  // Whether a corner badge stands over the plot's top-left, so the fault labels' rows start below it.
  let badgesShown = $state(false);

  /**
   * Notes whether any corner badge stands, from the badges' own state.
   *
   * @param visible true while a badge shows
   */
  function onBadgesVisible(visible: boolean): void {
    badgesShown = visible;
  }
  // The time domain view's two switches: the x axis in metres from the server's distance grid, and a band-pass
  // response in dB re full reflection instead of linear. A low-pass response stays linear — its ρ can be negative.
  const timeDomain = $derived(measure.of(streamId).time_domain);
  const timeDistance = $derived(settings.time_distance === true);
  const timeDb = $derived(settings.time_db === true && timeDomain?.mode === "bandpass");
  let dragId = "";
  let downClientX = 0;
  let dragged = false;
  // The drag-zoomed x window and the plot area's left edge, null while the whole sweep shows.
  let zoom = $state.raw<{ min: number; max: number; left: number; hz: boolean } | null>(null);

  function resetZoom(): void {
    plot?.setScale("x", { min: xValues[0], max: xValues[xValues.length - 1] });
  }

  /** Follows the x scale: whether a drag zoomed it. */
  function onScale(u: uPlot, key: string): void {
    const { min, max } = u.scales.x;
    if (key !== "x" || min === undefined || max === undefined) {
      return;
    }
    const slack = 1e-9 * (xValues[xValues.length - 1] - xValues[0]);
    zoom = min <= xValues[0] + slack && max >= xValues[xValues.length - 1] - slack ? null : { min: frameX(min, xUnit), max: frameX(max, xUnit), left: u.over.offsetLeft, hz: xUnit === "Hz" };
  }

  /** The frame's x value under a pointer event, in the frame's x unit, or null outside the plot area. */
  function frameXAt(event: MouseEvent): number | null {
    if (plot === null) {
      return null;
    }
    const rect = plot.root.getBoundingClientRect();
    const value = plot.posToVal(event.clientX - rect.left - plot.bbox.left, "x");
    return Number.isFinite(value) ? frameX(value, xUnit) : null;
  }

  function frameXs(): number[] {
    return frame === null ? [] : axisValues(frame.header.x);
  }

  function markerAt(event: MouseEvent): string {
    // The time domain view draws no marker: its x is a time or a distance, not the marker's frequency.
    if (format === "time") {
      return "";
    }
    const xs = frameXs();
    const readouts = measureOfFrame(frame)?.markers ?? []; // the lines stand at every marker's x
    const x = frameXAt(event);
    if (x === null || xs.length < 2 || readouts.length === 0 || plot === null) {
      return "";
    }
    const spacing = (xs[xs.length - 1] - xs[0]) / (xs.length - 1);
    // A marker is a vertical line, so only x matters; the hit area is at least 8 px wide.
    const hit = Math.max((8 * (xs[xs.length - 1] - xs[0])) / plot.bbox.width, spacing);
    let best = "";
    let bestDistance = hit;
    for (const readout of readouts) {
      if (!readout.found || readout.x === undefined) {
        continue;
      }
      const distance = Math.abs(readout.x - x);
      if (distance <= bestDistance) {
        bestDistance = distance;
        best = readout.id;
      }
    }
    return best;
  }

  /** A right click or the context-menu key; the time domain view draws no marker and its x is no frequency. */
  function onContextMenu(event: MouseEvent): void {
    const markable = format !== "time";
    const hit = markerAt(event);
    // A marker of one of the drawn traces stays on it; another one comes to the tile's S-parameter, as a new one does.
    const settings = measure.of(streamId);
    const live = traceOfMarker(frame, settings.markers.find((marker) => marker.id === hit), settings.traces, channels, shown);
    void menu?.open(event, {
      x: markable ? frameXAt(event) : null,
      hit,
      frame,
      markable,
      channel: live === undefined ? shown[0] : undefined,
      levels: () => (frame === null || live === undefined ? null : { xs: axisValues(frame.header.x), levels: levelsOfChannel(frame.channels[live.index]) }),
      resetZoom: zoom === null ? undefined : resetZoom,
    });
  }

  function onPointerDown(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    downClientX = event.clientX;
    dragged = false;
    dragId = markerAt(event);
    // A drag that starts on a marker moves the marker: uPlot's drag zoom stays off for the gesture, because its moves
    // read drag.x live, and the next pointer down decides it again.
    if (plot !== null && plot.cursor.drag !== undefined) {
      plot.cursor.drag.x = dragId === "";
    }
    if (dragId !== "") {
      measure.pick(streamId, dragId);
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
          void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, dragId, x) });
        }
      }
      return;
    }
    // The cursor shows a marker under the pointer is draggable.
    if (container !== null) {
      container.style.cursor = markerAt(event) === "" ? "" : "grab";
    }
  }

  // A click only picks a marker (on the press); it never places or moves one.
  function onPointerUp(): void {
    dragId = "";
    if (container !== null) {
      container.style.cursor = "";
    }
  }

  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center");
    if (parameter === undefined) {
      return;
    }
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, x]] });
    } catch {
      // a refused write needs no banner here
    }
  }

  function onKeyDown(event: KeyboardEvent): void {
    const xs = frameXs();
    if (xs.length === 0) {
      return;
    }
    const readouts = measureOfFrame(frame)?.markers ?? [];
    const activeId = measure.active(streamId);
    const activeReadout = readouts.find((readout) => readout.id === activeId);
    const context: KeyContext = {
      markers: measure.of(streamId).markers,
      activeId,
      activeX: activeReadout !== undefined && activeReadout.found ? (activeReadout.x ?? null) : null,
      step: xs.length > 1 ? xs[1] - xs[0] : 0,
      window: xs[xs.length - 1] - xs[0],
      centre: (xs[0] + xs[xs.length - 1]) / 2,
    };
    const action = keyAction(event.key, event.shiftKey, context);
    if (action === null) {
      return;
    }
    event.preventDefault();
    if (action.type === "markers") {
      void measure.update(streamId, { markers: action.markers });
    } else {
      void writeToCenter(action.x);
    }
  }

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    observer = new ResizeObserver(() => {
      if (container !== null && plot !== null) {
        plot.setSize({ width: container.clientWidth, height: container.clientHeight });
      }
    });
    if (container !== null) {
      observer.observe(container);
    }
    return () => {
      off();
      observer?.disconnect();
      plot?.destroy();
      plot = null;
      plotKey = "";
    };
  });

  $effect(() => {
    const el = container;
    const current = frame;
    if (el === null || current === null) {
      return;
    }
    const header = measureOfFrame(current);
    const traces = measure.of(streamId).traces;
    const live = drawnTraces(current, traces, measure.hidden[streamId] ?? [], channels).filter((trace) => shown.includes(trace.source));
    const time = format === "time" ? (header?.time_domain ?? null) : null;
    if (time !== null) {
      // The time domain view draws the server's transform, not the frame's channels: its x is the server's time or
      // distance grid and its y the response. It draws no marker, memory, limit line or ripple band — those live on the
      // frequency axis — and computes no transform of its own.
      xValues = Float64Array.from(timeAxis(time, shown[0] ?? "", timeDistance), (value) =>
        typeof value === "number" ? value : Number.NaN,
      );
      xUnit = timeDistance ? "m" : "s";
      timeAxisScale = axisScale(xValues, xUnit);
      lines = live.flatMap(({ id, name, index }) =>
        time.channels[index] == null ? [] : [{ trace: id, color: id, name, label: name, scale: "y" as const, unit: timeDb ? "dB" : "", values: timeResponse(time, index, timeDb) }],
      );
      memoryLines = [];
      memoryNames = [];
      markerPoints = [];
      limitArt = [];
      rippleArt = [];
      gateArt = gateArtOf(header);
      faultArt = faultArtOf(time, live);
      el.dataset.memory = "";
      el.dataset.bands = "";
    } else {
      const hz = axisValues(current.header.x);
      const scaled = scaleFrequency(hz, current.header.x.unit ?? "");
      xValues = Float64Array.from(scaled.values);
      xUnit = scaled.unit;
      const drawn = drawnMemories(measure.files[streamId] ?? {}, measure.shownMemories(streamId), current, traces, channels).filter((memory) => shown.includes(memory.source));
      el.dataset.memory = drawn.map((memory) => memory.name).join(",");
      markerPoints = (header?.markers ?? []).flatMap((readout) => {
        if (!readout.found || readout.x === undefined || !shown.includes(readout.channel)) {
          return [];
        }
        const setting = readout.memory === true ? measure.of(streamId).markers.find((marker) => marker.id === readout.id) : undefined;
        if (readout.memory === true && !drawn.some((memory) => setting !== undefined && memory.id === markerTraceNo(setting, channels))) {
          return [];
        }
        return [{ id: readout.id, x: plotX(readout.x, xUnit) }];
      });
      lines = buildLines(current, hz, format, live, unwrap, header?.delay ?? null, header?.unwrap ?? null);
      memoryLines = drawn.flatMap((memory) => linesOfMemory(memory, hz, format, unwrap));
      memoryNames = drawn.flatMap((memory) => {
        const line = memoryLines.find((candidate) => candidate.trace === memory.id);
        return line === undefined ? [] : [{ name: memory.name, x: xValues[line.values.length - 1] ?? 0, y: line.values[line.values.length - 1] ?? 0 }];
      });
      limitArt = limitArtOf(current);
      rippleArt = rippleArtOf(current);
      // The ripple brackets' x in the plot's unit, for the specs that check a band is drawn.
      el.dataset.bands = rippleArt.map((table) => `${table.id}:${table.bands.map((band) => `${band.from}|${band.to}`).join(",")}`).join(";");
      gateArt = null;
      faultArt = [];
    }
    // The drawn limit lines join the ranges, so a line above the trace still shows.
    const ranged = [...lines, ...limitArt.map((line) => ({ trace: 0, color: 0, name: line.id, label: line.id, scale: "y" as const, unit: "", values: Float64Array.from(line.values) }))];
    const unitsNow = {
      y: ranged.find((line) => line.scale === "y")?.unit || (format === "time" ? (timeDb ? "dB" : "") : (ranged[0]?.unit ?? "")),
      y2: ranged.find((line) => line.scale === "y2")?.unit ?? "",
    };
    units = unitsNow;
    // What the axes show: a change of it fits them anew, anything else keeps them.
    const shownData = [format, unwrap, timeDb, timeDistance, xUnit, xValues[0], xValues[xValues.length - 1], lines.map((line) => line.label).join(",")].join(":");
    const complete = current.header.complete !== false && lines.length > 0;
    fit = () => rangesOf(ranged, format, unwrap);
    const axisRange = (scale: "y" | "y2"): Range | null => {
      const own = axisSetting(settings, scale, unitsNow[scale]);
      if (own === "auto") {
        return fit()[scale];
      }
      return own ?? holdRange(`${tileId}:${scale}`, shownData, complete, () => fit()[scale]);
    };
    const nextY = axisRange("y");
    ranges = { y: nextY, y2: format === "magphase" ? axisRange("y2") : null };
    const key = [format, xUnit, format === "time" ? timeAxisScale.unit : "", ...[...lines, ...memoryLines].map((line) => `${line.label}:${line.scale}:${line.color}`), scheme].join("|");
    const data = plotData();
    const extent: [number, number] = [xValues[0], xValues[xValues.length - 1]];
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      zoom = null;
      plotKey = key;
      plot = new uPlot(plotOptions(el.clientWidth, el.clientHeight), data, el);
      fittedX = extent;
    } else if (fittedX === null || fittedX[0] !== extent[0] || fittedX[1] !== extent[1]) {
      // The data's window changed: refit both scales, so the zoom on the old window goes with it.
      fittedX = extent;
      plot.setData(data);
    } else {
      const min = plot.scales.x.min;
      const max = plot.scales.x.max;
      if (min === undefined || max === undefined || (min === extent[0] && max === extent[1])) {
        plot.setData(data);
      } else {
        // The drag zoom: the new data draws once at the window the user chose (setScale commits the redraw).
        plot.setData(data, false);
        plot.setScale("x", { min, max });
      }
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
    // The markers' drawn x in canvas pixels, for the specs that drag a marker to it; a VNA marker is a vertical line,
    // so it carries no y.
    const canvas = plot;
    el.dataset.markerPos = markerPoints.map((marker) => `${marker.id}:${Math.round(canvas.valToPos(marker.x, "x", true))}`).join(";");
    el.dataset.channels = lines.map((line) => line.label).join(",");
    // The time domain view's peak and fault marks in the plot's x unit, for the specs that check what it draws; empty
    // on every other view.
    el.dataset.peak = format === "time" ? String(peakOf(lines, xValues)) : "";
    el.dataset.faults = format === "time" ? faultArt.map((mark) => `${mark.x}|${mark.label}`).join(";") : "";
  });

  /** The data uPlot takes: x, then every line; it skips null only. */
  function plotData(): uPlot.AlignedData {
    return [xValues, ...[...lines, ...memoryLines].map((line) => Array.from(line.values, (value) => (Number.isFinite(value) ? value : null)))];
  }

  /** The plot with its lines and markers, for the picture of the tile. */
  function picture(): ViewPicture | null {
    const current = frame;
    if (current === null || lines.length === 0) {
      return null;
    }
    const drawn = [...lines, ...memoryLines];
    // Two axes have no free edge to name the lines at: the trace table's samples tell them.
    const edge = (): EdgeName[] =>
      format === "magphase" || drawn.length + limitArt.length < 2
        ? []
        : [
            ...drawn.map((line) => ({ name: line.name, color: cssColor(colorOf(line), "#0057b8"), values: line.values })),
            ...limitArt.map((line) => ({ name: line.id, color: line.color, values: line.values })),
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
      parts: [{ caption: names, height: 400, draw: (width, height) => plotPicture(plotOptions, plotData(), plot, { width, height }, edge()) }],
      traces: drawn.map((line) => {
        const stored = line.dashed === true ? measure.fileOf(streamId, line.trace) : undefined;
        const source = traces.find((trace) => trace.id === line.trace)?.source ?? "";
        return stored !== undefined ? memoryTrace(line.label, stored, colorOf(line)) : { name: line.label, color: colorOf(line), ...channelText(current, schema, source, line.trace) };
      }),
      markers: format === "time" ? [] : cornerRows(readouts, current.header.x.unit ?? "", "", frameStep(current), format).map((row, at) => ({ row, on: markerPlace(readouts[at]) })),
      facts,
    };
  }

  /** The trace a marker reads, as the picture's table names it. */
  function markerPlace(readout: Readout): string {
    const setting = measure.of(streamId).markers.find((marker) => marker.id === readout.id);
    const name = setting === undefined || readout.channel !== measure.of(streamId).traces.find((trace) => trace.id === markerTraceNo(setting, channels))?.source ? readout.channel.toUpperCase() : nameOf(markerTraceNo(setting, channels), measure.of(streamId).traces, channels);
    return readout.memory === true ? `${name} mem` : name;
  }

  /** Stores an axis's own range, `"auto"` or, with null, drops it. */
  function setRange(scale: "y" | "y2", range: Range | "auto" | null): void {
    onSettings({ ranges: withAxis(settings, scale, range, units[scale]) });
  }

  /** Keeps the range of the sweep on screen. */
  const fitOnce = (scale: "y" | "y2"): void => setRange(scale, fit()[scale]);

  /** The shown range of a scale with the plot area's place, for the axis handle. */
  function shownRange(scale: "y" | "y2"): (Range & { top: number; height: number }) | null {
    const { min, max } = plot?.scales[scale] ?? {};
    return plot === null || min === undefined || max === undefined ? null : { min, max, top: plot.over.offsetTop, height: plot.over.clientHeight };
  }

  /** The sign of data outside an axis; the sides stand in `data-clip`. */
  function drawClip(u: uPlot): void {
    if (container !== null) {
      container.dataset.clip = drawClipSigns(u, cssColor("--text", "#1b1f24"));
      container.dataset.yMin = String(u.scales.y.min ?? "");
      container.dataset.yMax = String(u.scales.y.max ?? "");
      container.dataset.y2Min = String(u.scales.y2?.min ?? "");
      container.dataset.y2Max = String(u.scales.y2?.max ?? "");
    }
  }

  /**
   * The x of the largest finite value the drawn lines hold — the peak of what the plot shows — or NaN when no point
   * is finite.
   *
   * @param drawn the lines
   * @param xs the x values they are drawn against
   *
   * @return the peak's x
   */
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

  /**
   * The gate's drawn interval of the time domain view: the frame's `time_gate` edges in the view's x unit, and whether
   * that interval is the removed notch or the kept band, from the stream's gate setting.
   *
   * @param header the frame's measure header, or null
   *
   * @return the interval, null when the gate is off
   */
  function gateArtOf(header: MeasureHeader | null): GateArt | null {
    const gate = header?.time_gate;
    if (gate === null || gate === undefined) {
      return null;
    }
    return { start: gate.start * distanceFactor(), stop: gate.stop * distanceFactor(), notch: timeDomain?.gate?.type === "notch" };
  }

  /** The listed faults of the drawn reflections, in the view's x unit. */
  function faultArtOf(time: TimeDomainReadout, live: { source: string; index: number }[]): FaultArt[] {
    const marks: FaultArt[] = [];
    const vf = timeDomain?.velocity_factor ?? 1;
    for (const { source: id, index } of live) {
      const list = time.faults[index] ?? [];
      // The server lists a reflection's fault distance as t·vf·c/2; the metre view takes it as it is, the seconds view
      // converts it back with the same rule (distanceFactor() is 1 in time mode, so it cannot serve here).
      const rule = (vf * speed_of_light) / (isTransmission(id) ? 1 : 2);
      for (const fault of list) {
        const x = timeDistance ? fault.distance : fault.distance / rule;
        marks.push({ x, label: formatQuantity(x, xUnit, 4) });
      }
    }
    return marks;
  }

  /**
   * The factor that turns a server time in s into the view's x unit: 1 for seconds, and the reflection's or the
   * transmission's distance rule (t·vf·c/2, t·vf·c) for metres, with the stream's velocity factor.
   *
   * @return the factor
   */
  function distanceFactor(): number {
    if (!timeDistance) {
      return 1;
    }
    const vf = timeDomain?.velocity_factor ?? 1;
    return (vf * speed_of_light) / (isTransmission(shown[0] ?? "") ? 1 : 2);
  }

  /**
   * The channel id a limit line or ripple table reads: its `channel`, else its trace's source, else the stream's first
   * channel — the resolution the server's `read_channel` makes.
   *
   * @param channel the rule's channel id, undefined for none
   * @param traceNo the rule's trace number
   *
   * @return the channel id
   */
  function ruleChannel(channel: string | undefined, traceNo: number | undefined): string {
    if (channel !== undefined && channel !== "") {
      return channel;
    }
    const source = measure.of(streamId).traces.find((candidate) => candidate.id === (traceNo ?? 1))?.source ?? "";
    return source === "" ? (channels[0] ?? "") : source;
  }

  /**
   * The y ranges of a format, stable from frame to frame: dB in 10 dB steps, a wrapped phase ±180°, an unwrapped one in
   * 90° steps, VSWR from 1 to at most 10, the group delay of the points within 30 dB of the peak.
   *
   * @param drawn the lines
   * @param shownFormat the format
   * @param unwrapped whether the phase is unwrapped
   *
   * @return the range of each scale, null to let uPlot choose
   */
  function rangesOf(drawn: Line[], shownFormat: Format, unwrapped: boolean): typeof ranges {
    // A drawn limit line has trace 0, so it finds none.
    const live = frame === null ? [] : drawnTraces(frame, measure.of(streamId).traces, [], channels);
    const magnitudesOf = (line: Line | undefined): Float64Array | null => {
      const index = live.find((trace) => trace.id === line?.trace)?.index;
      return frame === null || index === undefined ? null : magnitudeDb(frame.channels[index].values);
    };
    const on = (scale: "y" | "y2"): Float64Array[] => drawn.filter((line) => line.scale === scale).map((line) => line.values);
    // An unwrapped phase walks wherever noise takes it: only the points near the channel's peak count.
    const phaseRange = (values: Float64Array[]) => (unwrapped ? atLeast(roundedRange(values.map((line, index) => overNoise(line, index)), 90), 180) : { min: -180, max: 180 });
    const overNoise = (values: Float64Array, index: number): Float64Array => {
      const magnitudes = magnitudesOf(drawn.filter((line) => line.unit === "°")[index]);
      if (magnitudes === null) {
        return values;
      }
      const peak = magnitudes.reduce((top, value) => Math.max(top, value), -Infinity);
      return values.map((value, at) => (magnitudes[at] >= peak - 30 ? value : Number.NaN));
    };
    // At least 40 dB with headroom, so a flat trace does not fill the plot with its ripple.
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
          // A drawn limit line joins the range over its finite values, so a line above the trace still shows.
          for (const value of line.values) {
            if (Number.isFinite(value)) {
              range = range === null ? { min: value, max: value } : { min: Math.min(range.min, value), max: Math.max(range.max, value) };
            }
          }
        });
        return { y: range === null ? null : niceRange(atLeast(range, 10)), y2: null }; // at least 10 ns
      }
      case "time": {
        // The response's own range with a margin, so the axis does not jump from frame to frame on a noisy trace.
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

  /** A range widened about its middle to at least `span`. */
  function atLeast<R extends Range | null>(range: R, span: number): R {
    if (range === null || range.max - range.min >= span) {
      return range;
    }
    const middle = (range.min + range.max) / 2;
    return { min: middle - span / 2, max: middle + span / 2 } as R;
  }

  /**
   * The S-parameter format a cartesian view draws limit lines in, "" for the views that draw none (mag + phase mixes
   * two scales).
   *
   * @param shownFormat the view's format
   *
   * @return the format, or ""
   */
  function limitFormatOf(shownFormat: Format): string {
    if (shownFormat === "magphase") {
      return "";
    }
    // The view's id and the protocol's format name differ on VSWR.
    return shownFormat === "vswr" ? "swr" : shownFormat;
  }

  /**
   * The limit lines whose format the view draws, sampled on the plot's x in the view's y unit — the delay line's seconds
   * become the view's nanoseconds — coloured by the frame's verdict.
   *
   * @param current the frame
   *
   * @return the lines
   */
  function limitArtOf(current: DecodedFrame): typeof limitArt {
    const wanted = limitFormatOf(format);
    if (wanted === "") {
      return [];
    }
    const header = measureOfFrame(current);
    const out: typeof limitArt = [];
    for (const line of measure.of(streamId).limits ?? []) {
      if (line.relative === true || (line.format ?? "logmag") !== wanted || !measure.lineShown(streamId, line.id)) {
        continue;
      }
      // The line draws only on tiles that show its channel and trace.
      if (!shown.includes(ruleChannel(line.channel, line.trace_no))) {
        continue;
      }
      const values = sampleLimitLine(line, xValues, xUnit, 0, 0);
      const entry = header?.limits?.lines.find((candidate) => candidate.id === line.id);
      out.push({
        id: line.id,
        failing: failingOf(entry, xUnit),
        values: format === "delay" ? values.map((value) => value * 1e9) : values,
        color: entry?.passed === true ? "#2f9e44" : entry?.passed === false ? "#e03131" : "#5a6068",
      });
    }
    return out;
  }

  /**
   * The ripple tables whose format the view draws, as bracket bands in the plot's x with the frame's per-band verdict,
   * null while the frame carries none.
   *
   * @param current the frame
   *
   * @return the tables
   */
  function rippleArtOf(current: DecodedFrame): { id: string; label: string; bands: { from: number; to: number; passed: boolean | null }[] }[] {
    const wanted = limitFormatOf(format);
    if (wanted === "") {
      return [];
    }
    const header = measureOfFrame(current);
    return (measure.of(streamId).ripple ?? []).flatMap((table) => {
      if ((table.format ?? "logmag") !== wanted) {
        return [];
      }
      // The brackets draw only on tiles that show the table's trace channel.
      if (!shown.includes(ruleChannel(undefined, table.trace_no))) {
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

  /**
   * The uPlot options: the x axis in the scaled frequency unit, the y axis in the format's unit and, for magnitude with
   * phase, the phase on a right axis; the ranges come from `ranges` on every redraw.
   *
   * @param width the container width in CSS pixels
   * @param height the container height in CSS pixels
   *
   * @return the options
   */
  /**
   * The text of a time domain x-axis tick: the raw tick value in the axis's display prefix, a plain number,
   * so a nanosecond axis reads `20`, `40` … under an `ns` label rather than uPlot's `0` for `0.00000002`.
   *
   * @param value the tick's value in the view's raw x unit (s or m)
   *
   * @return its text in the display prefix
   */
  function timeTick(value: number): string {
    return numberText(Number((value / timeAxisScale.factor).toPrecision(12)));
  }

  function plotOptions(width: number, height: number): uPlot.Options {
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axisColor = cssColor("--uplot-axis", "#5a6068");
    const rangeOf = (scale: "y" | "y2") => (_u: uPlot, min: number, max: number): uPlot.Range.MinMax => {
      const fixed = ranges[scale];
      return fixed === null ? [min, max] : [fixed.min, fixed.max];
    };
    const yUnit = lines.find((line) => line.scale === "y")?.unit ?? "";
    // The time domain view labels its x axis with the display prefix and renders the ticks in it; every other view
    // labels it with the frame's unit and ticks in it.
    const ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] => tickTexts(splits, step);
    const xAxis: uPlot.Axis = { ...axisStyle("x", grid, axisColor), label: axisTitle(format === "time" ? timeAxisScale.unit : xUnit), values: ticks };
    if (format === "time") {
      xAxis.values = (_u: uPlot, splits: number[]) => splits.map((value) => timeTick(value));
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
      series: [{}, ...drawn.map((line) => ({ label: line.label, scale: line.scale, stroke: cssColor(colorOf(line), "#0057b8"), width: 1.5, ...(line.dashed === true ? { dash: [4, 4] } : {}) }))],
      axes,
      hooks: {
        setCursor: [(u: uPlot) => (readout = readoutAt(u.cursor.idx ?? null))],
        draw: [drawLimitArt, drawTimeArt, drawMarkers, drawClip],
        setScale: [onScale],
      },
    };
  }

  /**
   * Paints the view's drawn art under the markers: the ripple bands filled between their edges with the table's name,
   * then the limit lines dashed in the verdict's colour, both clipped to the plot area.
   *
   * @param u the plot
   */
  function drawLimitArt(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = pixelRatio();
    const colorOf = (passed: boolean | null): string => (passed === true ? "#2f9e44" : passed === false ? "#e03131" : "#5a6068");
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    for (const table of rippleArt) {
      for (const band of table.bands) {
        const x1 = u.valToPos(band.from, "x", true);
        const x2 = u.valToPos(band.to, "x", true);
        if (!Number.isFinite(x1) || !Number.isFinite(x2)) {
          continue;
        }
        ctx.fillStyle = `${colorOf(band.passed)}24`; // the verdict's colour at ~14 %
        ctx.fillRect(x1, u.bbox.top, x2 - x1, u.bbox.height);
        ctx.strokeStyle = colorOf(band.passed);
        ctx.setLineDash([4 * ratio, 4 * ratio]);
        ctx.beginPath();
        ctx.moveTo(x1, u.bbox.top);
        ctx.lineTo(x1, u.bbox.top + u.bbox.height);
        ctx.moveTo(x2, u.bbox.top);
        ctx.lineTo(x2, u.bbox.top + u.bbox.height);
        ctx.stroke();
        ctx.setLineDash([]);
        ctx.fillStyle = cssColor("--text", "#1b1f24");
        ctx.fillText(table.label, (x1 + x2) / 2, u.bbox.top + 2 * ratio);
      }
    }
    ctx.setLineDash([4 * ratio, 4 * ratio]);
    ctx.lineWidth = drawingPicture() ? ratio : 1;
    for (const line of limitArt) {
      ctx.strokeStyle = line.color;
      ctx.beginPath();
      let open = false;
      for (let index = 0; index < line.values.length && index < xValues.length; ++index) {
        const value = line.values[index];
        if (!Number.isFinite(value)) {
          open = false;
          continue;
        }
        const cx = u.valToPos(xValues[index], "x", true);
        const cy = u.valToPos(value, "y", true);
        if (open) {
          ctx.lineTo(cx, cy);
        } else {
          ctx.moveTo(cx, cy);
          open = true;
        }
      }
      ctx.stroke();
      if (line.failing !== undefined) {
        const at = (index: number): [number, number] => [u.valToPos(xValues[index], "x", true), u.valToPos(line.values[index], "y", true)];
        drawFailing(ctx, at, failingPoints(xValues, line.values, line.failing), ratio);
      }
    }
    ctx.restore();
  }

  /**
   * Paints the time domain view's art under the lines: the gate's interval shaded between its two edges — the kept
   * band in the trace's colour, a removed notch in amber — and the distance-to-fault marks as labelled dashed lines.
   *
   * @param u the plot
   */
  function drawTimeArt(u: uPlot): void {
    if (format !== "time") {
      return;
    }
    const ctx = u.ctx;
    const ratio = pixelRatio();
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    if (gateArt !== null) {
      const x1 = u.valToPos(gateArt.start, "x", true);
      const x2 = u.valToPos(gateArt.stop, "x", true);
      if (Number.isFinite(x1) && Number.isFinite(x2)) {
        const color = gateArt.notch ? "#b28600" : "#0057b8";
        ctx.fillStyle = `${color}24`; // the colour at ~14 %
        ctx.fillRect(Math.min(x1, x2), u.bbox.top, Math.abs(x2 - x1), u.bbox.height);
        ctx.strokeStyle = color;
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.moveTo(x1, u.bbox.top);
        ctx.lineTo(x1, u.bbox.top + u.bbox.height);
        ctx.moveTo(x2, u.bbox.top);
        ctx.lineTo(x2, u.bbox.top + u.bbox.height);
        ctx.stroke();
      }
    }
    ctx.strokeStyle = "#b28600";
    ctx.setLineDash([3 * ratio, 3 * ratio]);
    // The labels of faults close together would overlap on one line, so each takes the first row (down from the top)
    // whose placed labels it does not horizontally collide with. The rows start below the corner-badge row while a
    // badge stands, and each label is clamped into the plot, on a background box, so a fault near an edge keeps its
    // whole text instead of losing its half to the clip.
    const placed: { row: number; x1: number; x2: number }[] = [];
    const rowStep = 13 * ratio;
    const rowTop = u.bbox.top + (badgesShown ? 26 : 14) * ratio;
    for (const fault of faultArt) {
      const cx = u.valToPos(fault.x, "x", true);
      if (!Number.isFinite(cx)) {
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(cx, u.bbox.top);
      ctx.lineTo(cx, u.bbox.top + u.bbox.height);
      ctx.stroke();
      const half = ctx.measureText(fault.label).width / 2;
      const right = u.bbox.left + u.bbox.width;
      const lx = Math.min(Math.max(cx, u.bbox.left + half + 2 * ratio), right - half - 2 * ratio);
      const x1 = lx - half;
      const x2 = lx + half;
      let row = 0;
      while (placed.some((mark) => mark.row === row && x1 < mark.x2 && x2 > mark.x1)) {
        ++row;
      }
      placed.push({ row, x1, x2 });
      const ty = rowTop + row * rowStep;
      ctx.fillStyle = cssColor("--surface", "#ffffff");
      ctx.globalAlpha = 0.85;
      ctx.fillRect(x1 - 2 * ratio, ty - 1 * ratio, x2 - x1 + 4 * ratio, 12 * ratio);
      ctx.globalAlpha = 1;
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillText(fault.label, lx, ty);
    }
    ctx.setLineDash([]);
    ctx.restore();
  }

  /**
   * Paints the layer-2 markers: a vertical line at each marker's x with its name at the top, the marker's frequency on
   * every format.
   *
   * @param u the plot
   */
  function drawMarkers(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = pixelRatio();
    ctx.save();
    ctx.strokeStyle = cssColor("--uplot-axis", "#5a6068");
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.font = `${11 * ratio}px ${plot_font}`;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    // The name of each drawn memory at its line's last point.
    ctx.textAlign = "right";
    for (const name of memoryNames) {
      const cx = u.valToPos(name.x, "x", true);
      const cy = u.valToPos(name.y, "y", true);
      if (Number.isFinite(cx) && Number.isFinite(cy)) {
        ctx.fillText(name.name, cx, Math.max(cy - 14 * ratio, u.bbox.top + 2 * ratio));
      }
    }
    ctx.textAlign = "center";
    // A name under the readout corner moves below it, so the corner does not cover it.
    const canvas = ctx.canvas.getBoundingClientRect();
    const box = drawingPicture() ? undefined : container?.parentElement?.querySelector(".rocorner")?.getBoundingClientRect();
    for (const marker of markerPoints) {
      const cx = u.valToPos(marker.x, "x", true);
      if (!Number.isFinite(cx) || cx < u.bbox.left || cx > u.bbox.left + u.bbox.width) {
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(cx, u.bbox.top);
      ctx.lineTo(cx, u.bbox.top + u.bbox.height);
      ctx.stroke();
      // The name stands beside its line: right of it, or left at the plot's right edge.
      const half = ctx.measureText(marker.id).width / 2;
      const beside = half + 3 * ratio;
      const nx = cx + (cx + beside + half > u.bbox.left + u.bbox.width ? -beside : beside);
      const under = box !== undefined && nx + half > (box.left - canvas.left) * ratio && nx - half < (box.right - canvas.left) * ratio;
      ctx.fillText(marker.id, nx, under ? (box.bottom - canvas.top + 2) * ratio : u.bbox.top + 2 * ratio);
    }
    ctx.restore();
  }

  /**
   * The cursor readout: the frequency and every line's value at the point under the cursor.
   *
   * @param index the point index, null when the cursor is outside the plot
   *
   * @return the text, empty outside the plot
   */
  function readoutAt(index: number | null): string {
    if (index === null || index < 0 || index >= xValues.length) {
      return "";
    }
    const parts = lines.map((line) => {
      const value = line.values[index];
      return `${line.label} ${Number.isFinite(value) ? numberText(value.toFixed(2)) : "∞"}${line.unit === "" ? "" : ` ${line.unit}`}`;
    });
    return [readoutText(xValues[index], xUnit, pointSpacing(xValues)), ...parts].join("  ");
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      controls: viewControls,
      picture,
      menu: () => [{ label: showProvenance ? "Hide provenance" : "Show provenance", run: () => (showProvenance = !showProvenance) }],
    }),
  );
</script>

{#snippet viewControls()}
  <select aria-label="Channel" value={allowAll && settings.channel === all_channels ? all_channels : (shown[0] ?? "")} onchange={(event) => onSettings({ channel: event.currentTarget.value })}>
      {#each channels as id (id)}
        <option value={id}>{id.toUpperCase()}</option>
      {/each}
      {#if allowAll && channels.length > 1}
        <option value={all_channels}>All</option>
      {/if}
    </select>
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
    <!-- The plot is the widget the arrows and the click go to, the WAI-ARIA application region of the view. -->
    <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
    <div
      bind:this={container}
      class="plot-canvas"
      data-vna-view={view}
      data-stream={stream.id}
      data-stale={stale ? "true" : "false"}
      role="application"
      aria-label={`${view} plot; the arrow keys move the marker`}
      tabindex="0"
      title={key_help}
      onpointerdown={onPointerDown}
      onpointermove={onPointerMove}
      onpointerup={onPointerUp}
      onpointerleave={() => (dragId = "")}
      onkeydown={onKeyDown}
      oncontextmenu={onContextMenu}
    ></div>
    <AxisControl bind:this={control} name={format === "magphase" ? "Magnitude" : "Y"} unit={units.y} read={() => shownRange("y")}
      onSet={(range) => setRange("y", range)} onFit={() => fitOnce("y")} onAuto={() => setRange("y", "auto")} onReset={() => setRange("y", null)} />
    {#if format === "magphase"}
      <AxisControl bind:this={control2} name="Phase" side="right" unit={units.y2} read={() => shownRange("y2")}
        onSet={(range) => setRange("y2", range)} onFit={() => fitOnce("y2")} onAuto={() => setRange("y2", "auto")} onReset={() => setRange("y2", null)} />
    {/if}
    <!-- The overload and input badges sit past the y axis, in the plot's top-left corner. -->
    <PlotBadges {session} streamId={stream.id} left="84px" onVisible={onBadgesVisible} />
    <ReadoutCorner rows={corner} limits={limitCorner} warnings={timeNotice.warnings} />
    {#if zoom !== null}
      <ZoomButtons {session} window={zoom} canSweep={format !== "time" && zoom.hz} left={zoom.left} low={badgesShown} onReset={resetZoom} />
    {/if}
  </div>
  <!-- The cursor readout of the point under the cursor. -->
  <p class="readout" data-readout>{readout}</p>
  <!-- The time domain view's refusal reads as the view's empty-state text. -->
  {#if timeNotice.reason !== ""}
    <p class="message" data-time-reason>{timeNotice.reason}</p>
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
  .readout {
    margin: 0;
    min-height: 1.3em;
    font-size: 0.8em;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .message {
    color: var(--danger);
    margin: 0;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
