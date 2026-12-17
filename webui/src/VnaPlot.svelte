<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { axisScale, axisValues, isStale, plotProvenance, scaleFrequency } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import PlotBadges from "./PlotBadges.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { cornerRows, frameX, mayWrite, measureOfFrame, placeMarker, plotX, sampleLimitLine, sameAxis, speed_of_light, timeDomainNotice, worstLimit, writableParameter, type MeasureHeader, type TimeDomainReadout } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { keyAction, key_help, type KeyContext } from "./lib/keys";
  import { plot_axis_size, plot_label_size, plot_padding_right } from "./lib/waterfall";
  import { commaNumber, formatQuantity } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { all_channels, delayRange, groupDelay, isTransmission, magnitudeDb, phaseDeg, roundedRange, shownChannels, timeAxis, timeResponse, unwrapDeg, vswr } from "./lib/vna";

  // The cartesian S-parameter views of doc/webui.md#vna-views: log magnitude, phase, magnitude with phase on a second
  // axis, VSWR, group delay and the time domain of the tile's channel(s); the format is the view id.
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

  type Format = "logmag" | "phase" | "magphase" | "vswr" | "delay" | "time";
  /** One drawn line: its label, the uPlot scale it is drawn on, its unit and its values; a memory line is dashed. */
  interface Line {
    label: string;
    scale: "y" | "y2";
    unit: string;
    values: Float64Array;
    dashed?: boolean;
  }
  /** The gate's drawn interval and the faults' marks of the time domain view (doc/webui.md#vna-views). */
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
  const channels = $derived(stream.channels ?? []);
  // Magnitude with phase draws one channel on two axes; the other formats may draw every channel.
  const allowAll = $derived(format !== "magphase");
  const shown = $derived(shownChannels(settings, channels, format === "magphase" || format === "delay", allowAll));
  const unwrap = $derived(settings.unwrap === true);
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let container = $state<HTMLDivElement | null>(null);
  let plot: uPlot | null = null;
  let plotKey = "";
  // The data's x extent the plot was last fitted to. A change of it (a span or centre write) refits and drops the zoom;
  // between two such changes a drag-zoomed window survives the frames that follow (doc/webui.md#vna-views).
  let fittedX: [number, number] | null = null;
  let observer: ResizeObserver | null = null;
  // The ranges the scales take on the next redraw; the range functions of the plot read them.
  let ranges: { y: { min: number; max: number } | null; y2: { min: number; max: number } | null } = { y: null, y2: null };
  let lines: Line[] = [];
  let memoryLines: Line[] = [];
  let memoryNames: { slot: string; x: number; y: number }[] = [];
  let xValues = new Float64Array(0);
  let xUnit = "";
  // The time domain view's x axis display prefix: the ticks and label read `20 ns`, the values stay in raw s or m so the
  // readout, the fault marks and the specs' x attributes keep the server's unit (doc/webui.md#vna-views).
  let timeAxisScale = { factor: 1, unit: "" };
  let readout = $state("");

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));

  // The layer-2 markers of this stream and the plot interaction (doc/webui.md#layer-2, #vna-views): a click places the
  // active marker, the keyboard moves it; the plot's corner lists the stream's markers beside the cursor readout, in
  // the view's format of the server's point formats.
  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const corner = $derived(cornerRows(measureOfFrame(frame)?.markers ?? [], frame?.header.x.unit ?? "", measure.active(streamId), format));
  // The limit lines' verdict reaches the VNA views too: the corner's worst margin beside the markers (doc/webui.md#vna-views).
  const limitCorner = $derived(worstLimit(measureOfFrame(frame)?.limits));
  // The time domain view's notice: the transform's refusal as the view's empty-state text under the plot, and its
  // warnings in the readout corner (doc/webui.md#vna-views).
  const timeNotice = $derived(format === "time" ? timeDomainNotice(measureOfFrame(frame)) : { reason: "", warnings: [] });
  // The full provenance of the shown frame behind its own toggle in the caption (doc/webui.md#vna-views).
  let showProvenance = $state(false);
  let markerPoints: { id: string; x: number }[] = [];
  // The drawn limit lines and ripple brackets of the view's format, rebuilt with every frame (doc/webui.md#vna-views).
  let limitArt: { id: string; values: number[]; color: string }[] = [];
  let rippleArt: { id: string; label: string; bands: { from: number; to: number; passed: boolean | null }[] }[] = [];
  // The time domain view's gate interval and fault marks, rebuilt with every frame (doc/webui.md#vna-views).
  let gateArt: GateArt | null = null;
  let faultArt: FaultArt[] = [];
  // Whether a corner badge stands over the plot's top-left, so the fault labels' rows start below it (doc/webui.md#screens).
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

  /** The frame's x value under a pointer event, in the frame's x unit, or null outside the plot area. */
  function frameXAt(event: PointerEvent): number | null {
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

  function markerAt(event: PointerEvent): string {
    // The time domain view draws no marker: its x is a time or a distance, not the marker's frequency.
    if (format === "time") {
      return "";
    }
    const xs = frameXs();
    const readouts = measureOfFrame(frame)?.markers ?? [];
    const x = frameXAt(event);
    if (x === null || xs.length < 2 || readouts.length === 0 || plot === null) {
      return "";
    }
    const spacing = (xs[xs.length - 1] - xs[0]) / (xs.length - 1);
    // A marker is a vertical line, so only x matters; the hit area is at least 8 px wide (doc/webui.md#layer-2).
    const hit = Math.max((8 * (xs[xs.length - 1] - xs[0])) / plot.bbox.width, spacing);
    let best = "";
    let bestDistance = hit;
    for (const readout of readouts) {
      // Only the tile's own channel: a drag must not grab and re-channel another tile's marker.
      if (!readout.found || readout.x === undefined || readout.channel !== shown[0]) {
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

  function onPointerDown(event: PointerEvent): void {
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
    // The cursor shows a marker under the pointer is draggable (doc/webui.md#layer-2).
    if (container !== null) {
      container.style.cursor = markerAt(event) === "" ? "" : "grab";
    }
  }

  function onPointerUp(event: PointerEvent): void {
    if (!dragged && format !== "time") {
      const x = frameXAt(event);
      if (x !== null) {
        const id = dragId !== "" ? dragId : measure.active(streamId);
        void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x, shown[0]) });
      }
    }
    dragId = "";
    if (container !== null) {
      container.style.cursor = "";
    }
  }

  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center");
    if (!mayWrite(parameter, session.hasControl)) {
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
    const time = format === "time" ? (header?.time_domain ?? null) : null;
    if (time !== null) {
      // The time domain view draws the server's transform, not the frame's channels: its x is the server's time or
      // distance grid and its y the response. It draws no marker, memory, limit line or ripple band — those live on
      // the frequency axis — and computes no transform of its own (doc/webui.md#vna-views).
      xValues = Float64Array.from(timeAxis(time, shown[0] ?? "", timeDistance), (value) =>
        typeof value === "number" ? value : Number.NaN,
      );
      xUnit = timeDistance ? "m" : "s";
      timeAxisScale = axisScale(xValues, xUnit);
      lines = shown.flatMap((id) =>
        time.channels[id] === undefined
          ? []
          : [{ label: id.toUpperCase(), scale: "y" as const, unit: timeDb ? "dB" : "", values: timeResponse(time, id, timeDb) }],
      );
      memoryLines = [];
      memoryNames = [];
      markerPoints = [];
      limitArt = [];
      rippleArt = [];
      gateArt = gateArtOf(header);
      faultArt = faultArtOf(time);
      el.dataset.memory = "";
      el.dataset.bands = "";
    } else {
      const hz = axisValues(current.header.x);
      const scaled = scaleFrequency(hz, current.header.x.unit ?? "");
      xValues = Float64Array.from(scaled.values);
      xUnit = scaled.unit;
      // A tile draws the markers of its channel (doc/webui.md#vna-views); the table below lists all of the stream's.
      const tile = shown[0] ?? "";
      // The shown memories drawn beside the live trace (doc/webui.md#vna-views): a dashed line at the tile's channel's
      // format, when the memory's x axis equals the frame's; none under an applied math, which replaces the trace.
      const applied = header?.memory_math != null && header.memory_math.reason === "";
      const drawn: { slot: string; frame: DecodedFrame }[] = [];
      if (!applied) {
        for (const slot of measure.shownSlots(streamId)) {
          const file = measure.fileOf(streamId, slot);
          if (file !== undefined && sameAxis(file.header.x, current.header.x)) {
            drawn.push({ slot, frame: file });
          }
        }
      }
      el.dataset.memory = drawn.map((memory) => memory.slot).join(",");
      markerPoints = (header?.markers ?? []).flatMap((readout) => {
        if (!readout.found || readout.x === undefined || readout.channel !== tile) {
          return [];
        }
        // A marker on a memory is drawn on that memory's line when the memory is drawn (doc/webui.md#vna-views).
        if (readout.trace !== undefined && !drawn.some((memory) => memory.slot === readout.trace)) {
          return [];
        }
        return [{ id: readout.id, x: plotX(readout.x, xUnit) }];
      });
      lines = buildLines(current, hz, format, shown, unwrap, header?.delay ?? null, header?.unwrap ?? null);
      memoryLines = drawn.flatMap((memory) => {
        const memoryHeader = measureOfFrame(memory.frame);
        return buildLines(memory.frame, hz, format, [tile], unwrap, memoryHeader?.delay ?? null, memoryHeader?.unwrap ?? null).map((line) => ({ ...line, label: `${memory.slot} ${line.label}`, dashed: true }));
      });
      memoryNames = drawn.flatMap((memory) => {
        const line = memoryLines.find((candidate) => candidate.label.startsWith(`${memory.slot} `));
        if (line === undefined) {
          return [];
        }
        const last = line.values.length - 1;
        return [{ slot: memory.slot, x: xValues[last] ?? 0, y: line.values[last] ?? 0 }];
      });
      limitArt = limitArtOf(current);
      rippleArt = rippleArtOf(current);
      // The ripple brackets' x in the plot's unit, for the specs that check a band is drawn (doc/webui.md#tests).
      el.dataset.bands = rippleArt.map((table) => `${table.id}:${table.bands.map((band) => `${band.from}|${band.to}`).join(",")}`).join(";");
      gateArt = null;
      faultArt = [];
    }
    const drawnLines = [...lines, ...memoryLines];
    // The drawn limit lines join the ranges, so a line above the trace still shows (doc/webui.md#vna-views).
    const ranged = [...lines, ...limitArt.map((line) => ({ label: line.id, scale: "y" as const, unit: "", values: Float64Array.from(line.values) }))];
    ranges = rangesOf(ranged, format, unwrap);
    const key = [format, xUnit, format === "time" ? timeAxisScale.unit : "", ...drawnLines.map((line) => `${line.label}:${line.scale}`), scheme].join("|");
    const data: uPlot.AlignedData = [xValues, ...drawnLines.map((line) => Array.from(line.values, (value) => (Number.isFinite(value) ? value : null)))];
    const extent: [number, number] = [xValues[0], xValues[xValues.length - 1]];
    if (plot === null || key !== plotKey) {
      plot?.destroy();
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
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    // The markers' drawn x in canvas pixels, for the specs that drag a marker to it (doc/webui.md#tests); a VNA marker
    // is a vertical line, so it carries no y.
    const canvas = plot;
    el.dataset.markerPos = markerPoints.map((marker) => `${marker.id}:${Math.round(canvas.valToPos(marker.x, "x", true))}`).join(";");
    el.dataset.channels = lines.map((line) => line.label).join(",");
    // The time domain view's peak and fault marks in the plot's x unit, for the specs that check what it draws
    // (doc/webui.md#tests); empty on every other view.
    el.dataset.peak = format === "time" ? String(peakOf(lines, xValues)) : "";
    el.dataset.faults = format === "time" ? faultArt.map((mark) => `${mark.x}|${mark.label}`).join(";") : "";
  });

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
   * that interval is the removed notch or the kept band, from the stream's gate setting (doc/measurement.md#time-domain).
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

  /**
   * The fault marks of the time domain view: every listed fault of a shown reflection channel, at its distance in the
   * view's x unit and labelled with it (doc/measurement.md#time-domain).
   *
   * @param time the frame's time domain result
   *
   * @return the marks
   */
  function faultArtOf(time: TimeDomainReadout): FaultArt[] {
    const marks: FaultArt[] = [];
    const vf = timeDomain?.velocity_factor ?? 1;
    for (const [id, list] of Object.entries(time.faults)) {
      if (!shown.includes(id)) {
        continue;
      }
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
   * The lines of a format: one per shown channel, or for magnitude with phase the magnitude and the phase of one. The
   * unwrapped phase and the group delay take the frame's server values when it carries them; a frame without them
   * (a memory, an unprocessed frame) falls back to the browser's own unwrap and ±2-point slope.
   *
   * @param current the frame
   * @param hz the frame's x values in Hz
   * @param shownFormat the format
   * @param ids the channels to draw
   * @param unwrapped whether the phase is unwrapped
   * @param delays the header's group delay of every complex channel, in seconds, or null
   * @param unwraps the header's unwrapped phase of every complex channel, in °, or null
   *
   * @return the lines
   */
  function buildLines(
    current: DecodedFrame,
    hz: number[],
    shownFormat: Format,
    ids: string[],
    unwrapped: boolean,
    delays: Record<string, (number | string)[]> | null,
    unwraps: Record<string, (number | string)[]> | null,
  ): Line[] {
    const result: Line[] = [];
    for (const id of ids) {
      const channel = current.channels.find((candidate) => candidate.id === id && candidate.complex);
      if (channel === undefined) {
        continue;
      }
      const name = id.toUpperCase();
      const wrapped = shownFormat === "phase" || shownFormat === "magphase" || shownFormat === "delay" ? phaseDeg(channel.values) : null;
      const browserPhase = wrapped === null ? null : unwrapped || shownFormat === "delay" ? unwrapDeg(wrapped) : wrapped;
      // An unwrapping tile draws the server's unwrapped phase when the frame carries one (doc/measurement.md#vna-formats).
      const headerUnwrap = unwraps?.[id];
      const phase =
        unwrapped && headerUnwrap !== undefined && headerUnwrap !== null
          ? Float64Array.from(headerUnwrap, (value) => (typeof value === "number" ? value : Number.NaN))
          : browserPhase;
      if (shownFormat === "logmag" || shownFormat === "magphase") {
        result.push({ label: shownFormat === "magphase" ? `${name} mag` : name, scale: "y", unit: "dB", values: magnitudeDb(channel.values) });
      }
      if ((shownFormat === "phase" || shownFormat === "magphase") && phase !== null) {
        result.push({ label: shownFormat === "magphase" ? `${name} phase` : name, scale: shownFormat === "magphase" ? "y2" : "y", unit: "°", values: phase });
      }
      if (shownFormat === "vswr") {
        result.push({ label: name, scale: "y", unit: "", values: vswr(channel.values) });
      }
      if (shownFormat === "delay" && browserPhase !== null) {
        const server = delays?.[id];
        const values =
          server === undefined || server === null
            ? Float64Array.from(groupDelay(browserPhase, hz), (seconds) => seconds * 1e9)
            : Float64Array.from(server, (value) => (typeof value === "number" ? value * 1e9 : Number.NaN));
        result.push({ label: name, scale: "y", unit: "ns", values });
      }
    }
    return result;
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
    const on = (scale: "y" | "y2"): Float64Array[] => drawn.filter((line) => line.scale === scale).map((line) => line.values);
    const phaseRange = (values: Float64Array[]) => (unwrapped ? roundedRange(values, 90) : { min: -180, max: 180 });
    switch (shownFormat) {
      case "logmag":
        return { y: roundedRange(on("y"), 10), y2: null };
      case "magphase":
        return { y: roundedRange(on("y"), 10), y2: phaseRange(on("y2")) };
      case "phase":
        return { y: phaseRange(on("y")), y2: null };
      case "vswr": {
        const top = roundedRange(on("y"), 1)?.max ?? 2;
        return { y: { min: 1, max: Math.min(Math.max(top, 2), 10) }, y2: null };
      }
      case "delay": {
        const magnitudes = shown.map((id) => frame?.channels.find((candidate) => candidate.id === id)).filter((channel) => channel !== undefined);
        let range: { min: number; max: number } | null = null;
        drawn.forEach((line, index) => {
          const own = magnitudes[index] === undefined ? null : delayRange(line.values, magnitudeDb(magnitudes[index].values));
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
        return { y: range, y2: null };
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
        return { y: { min: Math.min(range.min, 0), max: range.max + margin }, y2: null };
      }
    }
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
   * become the view's nanoseconds — coloured by the frame's verdict (doc/webui.md#vna-views).
   *
   * @param current the frame
   *
   * @return the lines
   */
  function limitArtOf(current: DecodedFrame): { id: string; values: number[]; color: string }[] {
    const wanted = limitFormatOf(format);
    if (wanted === "") {
      return [];
    }
    const header = measureOfFrame(current);
    const out: { id: string; values: number[]; color: string }[] = [];
    for (const line of measure.of(streamId).limits ?? []) {
      if (line.relative === true || (line.format ?? "logmag") !== wanted || !measure.lineShown(streamId, line.id)) {
        continue;
      }
      // The line draws only on tiles that show its channel and trace (doc/webui.md#vna-views).
      if (!shown.includes(ruleChannel(line.channel, line.trace_no))) {
        continue;
      }
      const values = sampleLimitLine(line, xValues, xUnit, 0, 0);
      const entry = header?.limits?.lines.find((candidate) => candidate.id === line.id);
      out.push({
        id: line.id,
        values: format === "delay" ? values.map((value) => value * 1e9) : values,
        color: entry?.passed === true ? "#2f9e44" : entry?.passed === false ? "#e03131" : "#5a6068",
      });
    }
    return out;
  }

  /**
   * The ripple tables whose format the view draws, as bracket bands in the plot's x with the frame's per-band verdict,
   * null while the frame carries none (doc/webui.md#vna-views).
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
      // The brackets draw only on tiles that show the table's trace channel (doc/webui.md#vna-views).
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

  /** Reads one colour from the CSS custom properties of the current scheme (src/styles.css). */
  function cssColor(name: string, fallback: string): string {
    const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return value === "" ? fallback : value;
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
   * The text of a time domain x-axis tick: the raw tick value in the axis's display prefix, a plain number with the
   * decimal comma, so a nanosecond axis reads `20`, `40` … under an `ns` label rather than uPlot's `0` for `0.00000002`.
   *
   * @param value the tick's value in the view's raw x unit (s or m)
   *
   * @return its text in the display prefix
   */
  function timeTick(value: number): string {
    return commaNumber(Number((value / timeAxisScale.factor).toPrecision(12)));
  }

  function plotOptions(width: number, height: number): uPlot.Options {
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axisColor = cssColor("--uplot-axis", "#5a6068");
    const colors = [1, 2, 3, 4].map((index) => cssColor(`--uplot-trace-${index}`, "#0057b8"));
    const rangeOf = (scale: "y" | "y2") => (_u: uPlot, min: number, max: number): uPlot.Range.MinMax => {
      const fixed = ranges[scale];
      return fixed === null ? [min, max] : [fixed.min, fixed.max];
    };
    const yUnit = lines.find((line) => line.scale === "y")?.unit ?? "";
    // The time domain view labels its x axis with the display prefix and renders the ticks in it; every other view labels
    // it with the frame's unit and lets uPlot format the ticks (doc/webui.md#vna-views).
    const xAxis: uPlot.Axis = { label: format === "time" ? timeAxisScale.unit : xUnit, grid: { stroke: grid }, ticks: { stroke: axisColor } };
    if (format === "time") {
      xAxis.values = (_u: uPlot, splits: number[]) => splits.map((value) => timeTick(value));
    }
    const axes: uPlot.Axis[] = [
      xAxis,
      { scale: "y", label: format === "vswr" ? "VSWR" : yUnit, size: plot_axis_size, labelSize: plot_label_size, grid: { stroke: grid }, ticks: { stroke: axisColor } },
    ];
    const scales: uPlot.Scales = { x: { time: false }, y: { range: rangeOf("y") } };
    if (format === "magphase") {
      scales.y2 = { range: rangeOf("y2") };
      axes.push({ scale: "y2", side: 1, label: "°", size: plot_axis_size, labelSize: plot_label_size, grid: { show: false }, ticks: { stroke: axisColor } });
    }
    const drawn = [...lines, ...memoryLines];
    return {
      width,
      height,
      scales,
      padding: [8, format === "magphase" ? 0 : plot_padding_right, 0, 0],
      legend: { show: false },
      series: [{}, ...drawn.map((line, index) => ({ label: line.label, scale: line.scale, stroke: colors[index % colors.length], width: 1, ...(line.dashed === true ? { dash: [4, 4] } : {}) }))],
      axes,
      hooks: {
        setCursor: [(u: uPlot) => (readout = readoutAt(u.cursor.idx ?? null))],
        draw: [drawLimitArt, drawTimeArt, drawMarkers],
      },
    };
  }

  /**
   * Paints the view's drawn art under the markers: the ripple bands filled between their edges with the table's name,
   * then the limit lines dashed in the verdict's colour, both clipped to the plot area (doc/webui.md#vna-views).
   *
   * @param u the plot
   */
  function drawLimitArt(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = window.devicePixelRatio || 1;
    const colorOf = (passed: boolean | null): string => (passed === true ? "#2f9e44" : passed === false ? "#e03131" : "#5a6068");
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    ctx.font = `${11 * ratio}px sans-serif`;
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
    ctx.lineWidth = 1;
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
    }
    ctx.restore();
  }

  /**
   * Paints the time domain view's art under the lines: the gate's interval shaded between its two edges — the kept
   * band in the trace's colour, a removed notch in amber — and the distance-to-fault marks as labelled dashed lines
   * (doc/webui.md#vna-views).
   *
   * @param u the plot
   */
  function drawTimeArt(u: uPlot): void {
    if (format !== "time") {
      return;
    }
    const ctx = u.ctx;
    const ratio = window.devicePixelRatio || 1;
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    ctx.font = `${11 * ratio}px sans-serif`;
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
    // whose placed labels it does not horizontally collide with (doc/webui.md#vna-views). The rows start below the
    // corner-badge row while a badge stands, and each label is clamped into the plot, on a background box, so a fault
    // near an edge keeps its whole text instead of losing its half to the clip.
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
   * every format (doc/webui.md#vna-views).
   *
   * @param u the plot
   */
  function drawMarkers(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = window.devicePixelRatio || 1;
    ctx.save();
    ctx.strokeStyle = cssColor("--uplot-axis", "#5a6068");
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.font = `${11 * ratio}px sans-serif`;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    // The name of each drawn memory at its line's last point (doc/webui.md#vna-views).
    for (const name of memoryNames) {
      const cx = u.valToPos(name.x, "x", true);
      const cy = u.valToPos(name.y, "y", true);
      if (Number.isFinite(cx) && Number.isFinite(cy)) {
        ctx.fillText(name.slot, cx, cy - 4 * ratio);
      }
    }
    for (const marker of markerPoints) {
      const cx = u.valToPos(marker.x, "x", true);
      if (!Number.isFinite(cx)) {
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(cx, 0);
      ctx.lineTo(cx, u.height * ratio);
      ctx.stroke();
      ctx.fillText(marker.id, cx, 2 * ratio);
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
      return `${line.label} ${Number.isFinite(value) ? value.toFixed(2) : "∞"}${line.unit === "" ? "" : ` ${line.unit}`}`;
    });
    return [formatQuantity(xValues[index], xUnit, 6), ...parts].join("  ");
  }
</script>

<figure class="plot">
  <figcaption>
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
    <button class="provenance-toggle" aria-pressed={showProvenance} title="Show the full provenance of the shown frame" onclick={() => (showProvenance = !showProvenance)}>
      Provenance
    </button>
  </figcaption>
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
    ></div>
    <!-- The overload and input badges sit past the y axis, in the plot's top-left corner (doc/webui.md#screens). -->
    <PlotBadges {session} streamId={stream.id} left="84px" onVisible={onBadgesVisible} />
    <ReadoutCorner rows={corner} limits={limitCorner} warnings={timeNotice.warnings} />
  </div>
  <!-- The cursor readout of the point under the cursor (doc/webui.md#vna-views). -->
  <p class="readout" data-readout>{readout}</p>
  <!-- The time domain view's refusal reads as the view's empty-state text (doc/webui.md#vna-views). -->
  {#if timeNotice.reason !== ""}
    <p class="message" data-time-reason>{timeNotice.reason}</p>
  {/if}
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
  figcaption {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    font-size: 0.85em;
  }
  figcaption select {
    padding: 0 0.2rem;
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
  }
  .plot-canvas[data-stale="true"] {
    opacity: 0.35;
  }
  .readout {
    margin: 0;
    min-height: 1.3em;
    font-family: var(--font-readout);
    font-size: 0.8em;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .provenance-toggle {
    padding: 0.05rem 0.4rem;
    font-size: 0.9em;
  }
  .provenance-toggle[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .message {
    color: #d13c1e;
    margin: 0;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
