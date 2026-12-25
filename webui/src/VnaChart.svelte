<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { onMount, getContext } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import { axisSetting, outside, withAxis, type Range } from "./lib/axis";
  import { axisValues, cssColor, isStale, pixelRatio, plot_font, plotProvenance, frameStep } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { cornerRows, measureOfFrame, placeMarker, writableParameter } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { levelsOfChannel } from "./lib/menu";
  import { keyAction, key_help, type KeyContext } from "./lib/keys";
  import { numberText, pointSpacing, readoutText } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { drawnMemories, drawnTraces, markerTraceNo, traceOfMarker } from "./lib/traces";
  import { gammaOf, impedance, markersOnChannel, nearestPoint, reactanceCircle, reference_impedance, resistanceCircle, shownChannels, smith_grid } from "./lib/vna";

  // The Smith chart and the polar view: one complex channel on the Γ plane, drawn on a canvas at the device's pixel
  // ratio, with a cursor readout of the nearest point; the format is the view id.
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

  const smith = $derived(view === "vna_smith");
  const channels = $derived(stream.channels ?? []);
  const channel = $derived(shownChannels(settings, channels, false, false)[0] ?? "");
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let control = $state<AxisControl | null>(null);
  let cursor = $state(-1); // the point under the cursor, −1 when none
  let observer: ResizeObserver | null = null;
  let size = $state({ width: 0, height: 0 });
  // The marker drag: the marker grabbed at the pointer down, moved while it travels.
  let dragId = "";
  let downX = 0;
  let downY = 0;
  let dragged = false;

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  /** One trace or memory of the S-parameter on the chart. */
  interface PlaneLine {
    id: number;
    name: string;
    values: Float32Array;
    stored: DecodedFrame | null; // a memory's file
  }
  const lines = $derived.by((): PlaneLine[] => {
    const current = frame;
    if (current === null) {
      return [];
    }
    const traces = measure.of(streamId).traces;
    const live = drawnTraces(current, traces, measure.hidden[streamId] ?? [], channels).filter((trace) => trace.source === channel && current.channels[trace.index].complex);
    const stored = drawnMemories(measure.files[streamId] ?? {}, measure.shownMemories(streamId), current, traces, channels).filter((memory) => memory.source === channel);
    return [
      ...live.map(({ id, name, index }) => ({ id, name, values: current.channels[index].values, stored: null })),
      ...stored.map(({ id, name, frame: file }) => ({ id, name, values: file.channels[0].values, stored: file })),
    ];
  });
  // The cursor reads the first live trace.
  const values = $derived(lines.find((line) => line.stored === null)?.values ?? null);
  const frequencies = $derived(frame === null ? [] : axisValues(frame.header.x));
  const readout = $derived(readoutAt(cursor));

  // The layer-2 markers of this stream: a dot at each marker's point on the Γ plane and the stream's markers in the
  // chart's corner, Z on the Smith chart and |S| with its angle on the polar one; a click places the active marker at
  // the nearest trace point.
  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  // What a marker reads on the Smith chart; the tile keeps the choice.
  const smith_readouts = { smith: "R + jX", smith_z_mag: "|Z|", smith_y: "G + jB", smith_y_mag: "|Y|" };
  const smithReadout = $derived(typeof settings.readout === "string" && settings.readout in smith_readouts ? settings.readout : "smith");
  // The chart is of one S-parameter: every marker reads on it.
  const readouts = $derived(
    markersOnChannel(measureOfFrame(frame)?.markers ?? [], channel, (id) => measure.of(streamId).markers.find((marker) => marker.id === id)?.reference, (readout) => {
      const index = readout.memory === true ? -1 : (frame?.channels.findIndex((candidate) => candidate.id === channel && candidate.complex) ?? -1);
      return frame === null || index < 0 ? null : { xs: axisValues(frame.header.x), values: frame.channels[index].values, delay: measureOfFrame(frame)?.delay?.[index] };
    }),
  );
  const corner = $derived(cornerRows(readouts, frame?.header.x.unit ?? "", measure.active(streamId), frameStep(frame), smith ? smithReadout : "polar"));
  // The full provenance of the shown frame behind its own toggle in the caption.
  let showProvenance = $state(false);
  let markerDots: { id: string; re: number; im: number }[] = [];

  // The polar view's radius: 1, the user's, or the trace's largest magnitude when Fit once or Auto ask for it.
  const radiusSetting = $derived(smith ? null : axisSetting(settings, "radius", ""));
  const fitted = (trace: Float32Array | null): number => {
    let top = 0;
    for (let index = 0; trace !== null && index + 1 < trace.length; index += 2) {
      top = Math.max(top, Math.hypot(trace[index], trace[index + 1]) || 0);
    }
    return top === 0 ? 1 : Math.ceil(top * 10) / 10;
  };
  const full = $derived(radiusSetting === null ? 1 : radiusSetting === "auto" ? fitted(values) : radiusSetting.max);
  const setRadius = (range: Range | "auto" | null): void => onSettings({ ranges: withAxis(settings, "radius", range) });

  // The space left around the chart for the labels at its rim, in CSS pixels.
  const label_margin = 26;

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    observer = new ResizeObserver(() => {
      if (box !== null) {
        size = { width: box.clientWidth, height: box.clientHeight };
      }
    });
    if (box !== null) {
      observer.observe(box);
    }
    return () => {
      off();
      observer?.disconnect();
    };
  });

  $effect(() => {
    // The chart draws the markers of its channel; the table lists all of the stream's.
    markerDots = readouts.flatMap((readout) => {
      const y = readout.y;
      if (readout.channel !== channel || y === undefined || typeof y !== "object") {
        return [];
      }
      // A marker on a memory is drawn on that memory's trace when the memory is drawn.
      const setting = measure.of(streamId).markers.find((marker) => marker.id === readout.id);
      if (readout.memory === true && !lines.some((line) => line.stored !== null && setting !== undefined && line.id === markerTraceNo(setting, channels))) {
        return [];
      }
      return [{ id: readout.id, re: y.re, im: y.im }];
    });
    if (canvas !== null) {
      draw(canvas, lines, size, scheme, smith, cursor, full);
    }
  });

  /** The chart with its trace and markers, for the picture of the tile. */
  function picture(): ViewPicture | null {
    const current = frame;
    if (current === null || lines.length === 0) {
      return null;
    }
    return {
      subject: channel.toUpperCase(),
      frame: current,
      stream,
      parts: [
        {
          caption: `${channel.toUpperCase()} ${smith ? "Smith chart" : "polar"}`,
          height: 520,
          draw: (width, height) => {
            const el = document.createElement("canvas");
            draw(el, lines, { width, height }, "light", smith, -1, full);
            return el;
          },
        },
      ],
      traces: lines.map(({ id, name, stored }) => (stored !== null ? memoryTrace(name, stored, `--uplot-trace-${id}`) : { name, color: `--uplot-trace-${id}`, ...channelText(current, schema, channel, id) })),
      markers: cornerRows(readouts, current.header.x.unit ?? "", "", frameStep(current), smith ? smithReadout : "polar").map((row) => ({ row, on: channel.toUpperCase() })),
      facts: smith ? [{ label: "Reference impedance", value: `${reference_impedance} Ω` }] : [],
    };
  }

  /** The centre and the radius of the unit circle in CSS pixels. */
  function geometry(width: number, height: number): { cx: number; cy: number; radius: number } {
    return { cx: width / 2, cy: height / 2, radius: Math.max(10, Math.min(width, height) / 2 - label_margin) };
  }

  /**
   * Draws the grid and the traces: the canvas holds one pixel per device pixel and draws in CSS pixels.
   *
   * @param el the canvas to size and draw on
   * @param lines the traces and memories, none before the first frame
   * @param area the box size in CSS pixels
   * @param _scheme the colour scheme, so a change redraws
   * @param isSmith whether the grid is the Smith chart's or the polar one
   * @param marked the point under the cursor, −1 for none
   */
  function draw(el: HTMLCanvasElement, lines: PlaneLine[], area: { width: number; height: number }, _scheme: string, isSmith: boolean, marked: number, top: number): void {
    if (area.width === 0 || area.height === 0) {
      return;
    }
    const ratio = pixelRatio();
    el.width = Math.round(area.width * ratio);
    el.height = Math.round(area.height * ratio);
    el.style.width = `${area.width}px`;
    el.style.height = `${area.height}px`;
    const ctx = el.getContext("2d");
    if (ctx === null) {
      return;
    }
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    ctx.clearRect(0, 0, area.width, area.height);
    const { cx, cy, radius } = geometry(area.width, area.height);
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axis = cssColor("--uplot-axis", "#5a6068");
    ctx.font = `11px ${plot_font}`;
    ctx.lineWidth = 1;
    const circle = (x: number, y: number, r: number): void => {
      ctx.beginPath();
      ctx.arc(x, y, r, 0, 2 * Math.PI);
      ctx.stroke();
    };
    // The grid stays inside the unit circle; its outline and the labels are drawn after.
    ctx.save();
    ctx.beginPath();
    ctx.arc(cx, cy, radius, 0, 2 * Math.PI);
    ctx.clip();
    ctx.strokeStyle = grid;
    if (isSmith) {
      for (const r of smith_grid) {
        const c = resistanceCircle(r);
        circle(cx + c.cx * radius, cy - c.cy * radius, c.radius * radius);
      }
      for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
        const c = reactanceCircle(x);
        circle(cx + c.cx * radius, cy - c.cy * radius, c.radius * radius);
      }
    } else {
      for (const r of [0.2, 0.4, 0.6, 0.8]) {
        circle(cx, cy, r * radius);
      }
      for (let angle = 0; angle < 180; angle += 30) {
        const dx = Math.cos((angle * Math.PI) / 180) * radius;
        const dy = Math.sin((angle * Math.PI) / 180) * radius;
        ctx.beginPath();
        ctx.moveTo(cx - dx, cy + dy);
        ctx.lineTo(cx + dx, cy - dy);
        ctx.stroke();
      }
    }
    ctx.beginPath();
    ctx.moveTo(cx - radius, cy);
    ctx.lineTo(cx + radius, cy);
    ctx.stroke();
    ctx.restore();
    ctx.strokeStyle = axis;
    circle(cx, cy, radius);
    ctx.fillStyle = axis;
    if (isSmith) {
      // Resistance labels above the real axis at each circle's left edge, reactance labels outside the rim.
      ctx.textAlign = "center";
      ctx.textBaseline = "bottom";
      for (const r of [0, ...smith_grid]) {
        const g = gammaOf(r, 0);
        ctx.fillText(String(r * reference_impedance), cx + g.re * radius + (r === 0 ? 8 : 0), cy - 2);
      }
      ctx.textBaseline = "middle";
      for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
        const g = gammaOf(0, x);
        ctx.textAlign = g.re > 0.1 ? "left" : g.re < -0.1 ? "right" : "center";
        ctx.fillText(`${x > 0 ? "+" : "−"}j${Math.abs(x) * reference_impedance}`, cx + g.re * (radius + 6), cy - g.im * (radius + 8));
      }
    } else {
      ctx.textAlign = "center";
      ctx.textBaseline = "bottom";
      for (const r of [0.2, 0.4, 0.6, 0.8]) {
        ctx.fillText(numberText(+(r * top).toPrecision(3)), cx + r * radius - 8, cy - 2);
      }
      ctx.textBaseline = "middle";
      for (let angle = -150; angle <= 180; angle += 30) {
        const a = (angle * Math.PI) / 180;
        ctx.textAlign = Math.abs(Math.cos(a)) < 0.1 ? "center" : Math.cos(a) > 0 ? "left" : "right";
        ctx.fillText(`${angle}°`, cx + Math.cos(a) * (radius + 5), cy - Math.sin(a) * (radius + 8));
      }
    }
    el.dataset.points = "0";
    el.dataset.radius = String(top);
    el.dataset.clip = "";
    const trace = lines.find((line) => line.stored === null)?.values ?? new Float32Array(0);
    const drawn = lines.filter((line) => line.values.length >= 2);
    if (drawn.length === 0) {
      return;
    }
    // The data's Γ to pixels; what the radius cuts off is marked in the corner.
    const unit = radius / top;
    let beyond = false;
    for (const line of smith ? [] : drawn) {
      for (let index = 0; index + 1 < line.values.length; index += 2) {
        beyond ||= Math.hypot(line.values[index], line.values[index + 1]) > top * (1 + 1e-6);
      }
    }
    ctx.save();
    if (beyond) {
      el.dataset.clip = "above";
      ctx.fillStyle = axis;
      ctx.textAlign = "left";
      ctx.textBaseline = "top";
      ctx.fillText("▲ outside the range", 4, 4);
      ctx.beginPath();
      ctx.arc(cx, cy, radius, 0, 2 * Math.PI);
      ctx.clip();
    }
    ctx.lineWidth = 1.5;
    for (const line of drawn) {
      const [x0, y0] = [cx + line.values[0] * unit, cy - line.values[1] * unit];
      ctx.strokeStyle = ctx.fillStyle = cssColor(`--uplot-trace-${line.id}`, "#0057b8");
      ctx.setLineDash(line.stored === null ? [] : [4, 4]);
      ctx.beginPath();
      ctx.moveTo(x0, y0);
      for (let index = 2; index + 1 < line.values.length; index += 2) {
        ctx.lineTo(cx + line.values[index] * unit, cy - line.values[index + 1] * unit);
      }
      ctx.stroke();
      ctx.setLineDash([]);
      if (line.stored === null) {
        // The first point of the sweep shows the direction of the trace.
        ctx.beginPath();
        ctx.arc(x0, y0, 3, 0, 2 * Math.PI);
        ctx.fill();
      }
      if (drawn.length > 1) {
        ctx.textAlign = "left";
        ctx.textBaseline = "bottom";
        ctx.fillText(line.name, x0 + 4, y0 - 4);
      }
    }
    if (marked >= 0 && marked < trace.length / 2) {
      ctx.strokeStyle = axis;
      circle(cx + trace[2 * marked] * unit, cy - trace[2 * marked + 1] * unit, 5);
    }
    // The layer-2 markers: a ring at each marker's point on the Γ plane.
    ctx.strokeStyle = cssColor("--accent", "#0057b8");
    ctx.lineWidth = 1.5;
    for (const dot of markerDots) {
      const [x, y] = [cx + dot.re * unit, cy - dot.im * unit];
      circle(x, y, 4);
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.textAlign = "left";
      ctx.textBaseline = "bottom";
      ctx.fillText(dot.id, x + 6, y - 3);
    }
    ctx.restore();
    el.dataset.points = String(trace.length / 2);
  }

  /**
   * The Γ-plane coordinates of a pointer event, relative to the chart's centre, with the chart's radius in pixels.
   *
   * @param event the pointer event on the canvas
   *
   * @return the coordinates, or null before the canvas exists
   */
  function planeOf(event: { clientX: number; clientY: number }): { re: number; im: number; radius: number } | null {
    const el = canvas;
    if (el === null) {
      return null;
    }
    const bounds = el.getBoundingClientRect();
    const { cx, cy, radius } = geometry(bounds.width, bounds.height);
    const unit = radius / full;
    return { re: (event.clientX - bounds.left - cx) / unit, im: -(event.clientY - bounds.top - cy) / unit, radius: unit };
  }

  /**
   * The point nearest to the pointer, on the Γ plane; the cursor readout follows it.
   *
   * @param event the pointer event on the canvas
   */
  function track(event: PointerEvent): void {
    const plane = planeOf(event);
    if (plane === null || values === null) {
      return;
    }
    cursor = Math.hypot(plane.re, plane.im) > 1.1 * full ? -1 : nearestPoint(values, plane.re, plane.im);
  }

  /** The id of the tile's own marker whose dot lies within ten pixels of the pointer's, or "" for none. */
  function markerAt(event: MouseEvent): string {
    const plane = planeOf(event);
    if (plane === null) {
      return "";
    }
    let best = "";
    let bestDistance = 10 / plane.radius;
    for (const readout of readouts) {
      const y = readout.y;
      if (readout.channel !== channel || y === undefined || typeof y !== "object") {
        continue;
      }
      const distance = Math.hypot(y.re - plane.re, y.im - plane.im);
      if (distance <= bestDistance) {
        bestDistance = distance;
        best = readout.id;
      }
    }
    return best;
  }

  /** Moves a marker to the trace point nearest to the pointer. */
  function placeAt(event: PointerEvent, id: string): void {
    const plane = planeOf(event);
    if (plane === null || values === null || Math.hypot(plane.re, plane.im) > 1.1 * full) {
      return;
    }
    const index = nearestPoint(values, plane.re, plane.im);
    if (index < 0 || frequencies[index] === undefined) {
      return;
    }
    void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, frequencies[index]) });
  }

  /** A right click or the context-menu key: a new marker goes to the trace point nearest to the pointer. */
  function onContextMenu(event: MouseEvent): void {
    const plane = planeOf(event);
    const index = plane === null || values === null || Math.hypot(plane.re, plane.im) > 1.1 * full ? -1 : nearestPoint(values, plane.re, plane.im);
    // A marker of one of the drawn traces stays on it.
    const hit = markerAt(event);
    const settings = measure.of(streamId);
    const live = traceOfMarker(frame, settings.markers.find((marker) => marker.id === hit), settings.traces, channels, [channel]);
    void menu?.open(event, {
      x: frequencies[index] ?? null,
      hit,
      frame,
      markable: true,
      channel: live === undefined ? channel : undefined,
      levels: () => (frame === null || live === undefined ? null : { xs: frequencies, levels: levelsOfChannel(frame.channels[live.index]) }),
    });
  }

  function onPointerDown(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    downX = event.clientX;
    downY = event.clientY;
    dragged = false;
    dragId = markerAt(event);
    if (dragId !== "") {
      measure.pick(streamId, dragId);
    }
  }

  function onPointerMove(event: PointerEvent): void {
    track(event);
    if (Math.abs(event.clientX - downX) > 3 || Math.abs(event.clientY - downY) > 3) {
      dragged = true;
    }
    if (dragId !== "" && dragged) {
      placeAt(event, dragId);
    }
  }

  // A click only picks a marker (on the press); it never places or moves one.
  function onPointerUp(): void {
    dragId = "";
  }

  /** Writes the active marker's x to the centre parameter, when the schema has a writable one and this client controls. */
  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center");
    if (parameter === undefined) {
      return;
    }
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, x]] });
    } catch {
      // the card's control button shows the state; a refused write needs no banner here
    }
  }

  /** The keyboard moves on the frequency axis of the shown channel. */
  function onKeyDown(event: KeyboardEvent): void {
    const xs = frequencies;
    if (xs.length < 2) {
      return;
    }
    const readouts = measureOfFrame(frame)?.markers ?? [];
    const activeId = measure.active(streamId);
    const activeReadout = readouts.find((readout) => readout.id === activeId);
    const context: KeyContext = {
      markers: measure.of(streamId).markers,
      activeId,
      activeX: activeReadout !== undefined && activeReadout.found ? (activeReadout.x ?? null) : null,
      step: xs[1] - xs[0],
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

  /**
   * The cursor readout: the frequency and, on the Smith chart, the impedance R + jX, on the polar view |S| and its angle.
   *
   * @param index the point, −1 for none
   *
   * @return the text, empty without a point
   */
  function readoutAt(index: number): string {
    if (values === null || index < 0 || index >= values.length / 2) {
      return "";
    }
    const re = values[2 * index];
    const im = values[2 * index + 1];
    const frequency = frequencies[index] === undefined ? "" : readoutText(frequencies[index], frame?.header.x.unit ?? "", pointSpacing(frequencies));
    if (smith) {
      const z = impedance(re, im);
      return `${frequency}  Z ${numberText(z.r.toFixed(2))} ${z.x < 0 ? "−" : "+"} j${numberText(Math.abs(z.x).toFixed(2))} Ω`;
    }
    return `${frequency}  |${channel.toUpperCase()}| ${numberText(Math.hypot(re, im).toFixed(4))} ∠ ${numberText(((Math.atan2(im, re) * 180) / Math.PI).toFixed(1))}°`;
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      controls: viewControls,
      picture,
      extra: smithControls,
      menu: () => [{ label: showProvenance ? "Hide provenance" : "Show provenance", run: () => (showProvenance = !showProvenance) }],
    }),
  );
</script>

{#snippet viewControls()}
  <select aria-label="Channel" value={channel} onchange={(event) => onSettings({ channel: event.currentTarget.value })}>
      {#each channels as id (id)}
        <option value={id}>{id.toUpperCase()}</option>
      {/each}
    </select>
{/snippet}

{#snippet smithControls()}
    {#if smith}
      <span class="note">Z0 {reference_impedance} Ω</span>
      <select aria-label="Marker readout" title="What a marker reads on this chart" value={smithReadout} onchange={(event) => onSettings({ readout: event.currentTarget.value })}>
        {#each Object.entries(smith_readouts) as [id, label] (id)}
          <option value={id}>{label}</option>
        {/each}
      </select>
    {/if}
{/snippet}

<figure class="chart">
  <div bind:this={box} class="chart-box" data-stale={stale ? "true" : "false"}>
    <!-- The chart is an interactive widget: a press picks and drags a marker, the arrows move it. -->
    <!-- svelte-ignore a11y_no_interactive_element_to_noninteractive_role -->
    <canvas
      bind:this={canvas}
      data-vna-view={view}
      data-stream={stream.id}
      data-channel={channel}
      role="application"
      aria-label={`${view} chart; the arrow keys move the marker`}
      tabindex="0"
      title={key_help}
      onpointerdown={onPointerDown}
      onpointermove={onPointerMove}
      onpointerup={onPointerUp}
      onpointerleave={() => {
        cursor = -1;
        dragId = "";
      }}
      onkeydown={onKeyDown}
      oncontextmenu={onContextMenu}
    ></canvas>
    {#if !smith}
      <AxisControl bind:this={control} name="Radius" unit="" width={36} fromZero
        read={() => ({ min: 0, max: full, top: 0, height: size.height })}
        onSet={setRadius} onFit={() => setRadius({ min: 0, max: fitted(values) })} onAuto={() => setRadius("auto")} onReset={() => setRadius(null)} />
    {/if}
    <!-- The overload and input badges sit in the chart's top-left corner. -->
    <PlotBadges {session} streamId={stream.id} />
    <ReadoutCorner rows={corner} />
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <!-- The cursor readout of the point under the cursor. -->
  <p class="readout" data-readout>{readout}</p>
  {#if showProvenance}
    <p class="provenance">{provenanceText}</p>
  {/if}
</figure>

<style>
  .chart {
    margin: 0;
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
  }
  .note {
    white-space: nowrap;
    color: var(--text-dim);
  }
  .chart-box {
    flex: 1;
    min-height: 0;
    position: relative;
    overflow: hidden;
  }
  .chart-box canvas {
    position: absolute;
    inset: 0;
  }
  .chart-box[data-stale="true"] {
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
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
