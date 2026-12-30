<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { onMount, getContext } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import { axisSetting, outside, withAxis, type Range } from "./lib/axis";
  import { axisValues, cssColor, isLeftOut, isStale, pixelRatio, plot_font, plotProvenance, frameStep } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { cornerRows } from "./lib/readout";
  import { measureOfFrame } from "./lib/measure";
  import { placeMarker } from "./lib/markers";
  import { writableParameter } from "./lib/rendered";
  import { measureOf } from "./lib/measure.svelte";
  import { levelsOfChannel } from "./lib/menu";
  import { keyAction, key_help, type KeyContext } from "./lib/keys";
  import { spreadTags, tag_height } from "./lib/cursor_tags";
  import { numberText, pointSpacing, readoutText } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { drawnMemories, drawnTraces, holds, memoryDash, traceOfMarker, type DrawnMemory } from "./lib/traces";
  import { gammaOf, impedance, markersOnChannel, nearestPoint, reactanceCircle, referenceOhm, resistanceCircle, smith_grid, tileChannels } from "./lib/vna";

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
  const channel = $derived(tileChannels(view, settings, channels)[0] ?? "");
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let control = $state<AxisControl | null>(null);
  let cursor = $state(-1); // −1 when none
  let observer: ResizeObserver | null = null;
  let size = $state({ width: 0, height: 0 });
  let dragId = "";
  let downX = 0;
  let downY = 0;
  let dragged = false;

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  interface PlaneLine {
    id: number;
    name: string;
    values: Float32Array;
    stored: DrawnMemory | null;
  }
  const lines = $derived.by((): PlaneLine[] => {
    const current = frame;
    if (current === null) {
      return [];
    }
    const traces = measure.of(streamId).traces;
    const live = drawnTraces(current, traces, measure.hidden[streamId] ?? [], channels).filter((trace) => trace.source === channel && current.channels[trace.index].complex);
    const stored = drawnMemories(measure.memoriesOf(streamId), current, traces, channels).filter((memory) => memory.source === channel);
    return [
      ...live.map(({ id, name, index }) => ({ id, name, values: current.channels[index].values, stored: null })),
      ...stored.map((memory) => ({ id: memory.id, name: memory.name, values: memory.frame.channels[0].values, stored: memory })),
    ];
  });
  const values = $derived(lines.find((line) => line.stored === null)?.values ?? null);
  const frequencies = $derived(frame === null ? [] : axisValues(frame.header.x));
  const readout = $derived(readoutAt(cursor));

  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const smith_readouts = { smith: "R + jX", smith_series: "R + L/C", smith_parallel: "R ∥ L/C", smith_z_mag: "|Z|", smith_y: "G + jB", smith_y_mag: "|Y|" };
  const smithReadout = $derived(typeof settings.readout === "string" && settings.readout in smith_readouts ? settings.readout : "smith");
  const readouts = $derived(
    markersOnChannel(measureOfFrame(frame)?.markers ?? [], channel, (id) => measure.of(streamId).markers.find((marker) => marker.id === id)?.reference, (readout) => {
      const index = readout.memory !== undefined ? -1 : (frame?.channels.findIndex((candidate) => candidate.id === channel && candidate.complex) ?? -1);
      return frame === null || index < 0 ? null : { xs: axisValues(frame.header.x), values: frame.channels[index].values, delay: measureOfFrame(frame)?.delay?.[index], unwrap: measureOfFrame(frame)?.unwrap?.[index], z0: referenceOhm(frame.header) };
    }),
  );
  const corner = $derived(cornerRows(readouts, frame?.header.x.unit ?? "", measure.active(streamId), frameStep(frame), smith ? smithReadout : "polar"));
  let showProvenance = $state(false);
  let markerDots: { id: string; re: number; im: number }[] = [];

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

  const z0 = $derived(referenceOhm(frame?.header));

  // CSS pixels, for the labels at the rim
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
    markerDots = readouts.flatMap((readout) => {
      const y = readout.y;
      if (readout.channel !== channel || y === undefined || typeof y !== "object") {
        return [];
      }
      const setting = measure.of(streamId).markers.find((marker) => marker.id === readout.id);
      if (readout.memory !== undefined && !lines.some((line) => line.stored !== null && holds(line.stored, setting, channels))) {
        return [];
      }
      return [{ id: readout.id, re: y.re, im: y.im }];
    });
    if (canvas !== null) {
      draw(canvas, lines, size, `${scheme} ${z0}`, smith, cursor, full);
    }
  });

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
          aspect: 1,
          draw: (width, height) => {
            const el = document.createElement("canvas");
            draw(el, lines.filter((line) => !isLeftOut(line.name)), { width, height }, "", smith, -1, full);
            return el;
          },
        },
      ],
      traces: lines.map(({ id, name, stored }) => (stored !== null ? memoryTrace(name, stored, `--uplot-trace-${id}`) : { key: name, name, color: `--uplot-trace-${id}`, ...channelText(current, schema, channel, id) })),
      markers: cornerRows(readouts, current.header.x.unit ?? "", "", frameStep(current), smith ? smithReadout : "polar").map((row) => ({ row, on: channel.toUpperCase() })),
      facts: smith ? [{ label: "Reference impedance", value: `${numberText(z0)} Ω` }] : [],
    };
  }

  function geometry(width: number, height: number): { cx: number; cy: number; radius: number } {
    // the labels at the sides are wider than high
    return { cx: width / 2, cy: height / 2, radius: Math.max(10, Math.min(width / 2 - 2 * label_margin, height / 2 - label_margin)) };
  }

  /** One canvas pixel per device pixel, drawn in CSS pixels; `_scheme` only makes a colour change redraw. */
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
      ctx.textAlign = "center";
      ctx.textBaseline = "bottom";
      for (const r of [0, ...smith_grid]) {
        const g = gammaOf(r, 0);
        ctx.fillText(numberText(Number((r * z0).toPrecision(4))), cx + g.re * radius + (r === 0 ? 8 : 0), cy - 2);
      }
      ctx.textBaseline = "middle";
      for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
        const g = gammaOf(0, x);
        ctx.textAlign = g.re > 0.1 ? "left" : g.re < -0.1 ? "right" : "center";
        ctx.fillText(`${x > 0 ? "+" : "−"}j${numberText(Number((Math.abs(x) * z0).toPrecision(4)))}`, cx + g.re * (radius + 6), cy - g.im * (radius + 8));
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
    // What the radius cuts off is marked in the corner.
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
    const starts: { name: string; color: string; x: number; y: number }[] = [];
    for (const line of drawn) {
      const [x0, y0] = [cx + line.values[0] * unit, cy - line.values[1] * unit];
      const color = cssColor(`--uplot-trace-${line.id}`, "#0057b8");
      ctx.strokeStyle = ctx.fillStyle = color;
      ctx.setLineDash(line.stored === null ? [] : memoryDash(line.stored.slot));
      ctx.beginPath();
      ctx.moveTo(x0, y0);
      for (let index = 2; index + 1 < line.values.length; index += 2) {
        ctx.lineTo(cx + line.values[index] * unit, cy - line.values[index + 1] * unit);
      }
      ctx.stroke();
      ctx.setLineDash([]);
      if (line.stored === null) {
        // The first point shows the direction of the trace.
        ctx.beginPath();
        ctx.arc(x0, y0, 3, 0, 2 * Math.PI);
        ctx.fill();
      }
      if (Number.isFinite(x0 + y0)) {
        starts.push({ name: line.name, color, x: x0 + 4, y: y0 - 4 - tag_height });
      }
    }
    const tops = spreadTags(starts.map(({ y }) => y), area.height);
    ctx.textAlign = "left";
    ctx.textBaseline = "bottom";
    for (const [at, { name, color, x }] of starts.length > 1 ? starts.entries() : []) {
      ctx.fillStyle = color;
      ctx.fillText(name, x, tops[at] + tag_height);
    }
    if (marked >= 0 && marked < trace.length / 2) {
      ctx.strokeStyle = axis;
      circle(cx + trace[2 * marked] * unit, cy - trace[2 * marked + 1] * unit, 5);
    }
    ctx.strokeStyle = cssColor("--accent", "#0057b8");
    ctx.lineWidth = 1.5;
    for (const dot of markerDots.filter(({ id }) => !isLeftOut(id))) {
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

  function track(event: PointerEvent): void {
    const plane = planeOf(event);
    if (plane === null || values === null) {
      return;
    }
    cursor = Math.hypot(plane.re, plane.im) > 1.1 * full ? -1 : nearestPoint(values, plane.re, plane.im);
  }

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

  function onContextMenu(event: MouseEvent, row = ""): void {
    const plane = row === "" ? planeOf(event) : null;
    const index = plane === null || values === null || Math.hypot(plane.re, plane.im) > 1.1 * full ? -1 : nearestPoint(values, plane.re, plane.im);
    const hit = row === "" ? markerAt(event) : row;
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

  // A click only picks a marker, on the press.
  function onPointerUp(): void {
    dragId = "";
  }

  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center", session.values);
    if (parameter === undefined) {
      return;
    }
    await session.command([[parameter.id, x]]);
  }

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
    const action = keyAction(event, context);
    if (action === null) {
      return;
    }
    event.preventDefault();
    if (action.type === "markers") {
      void measure.update(streamId, { markers: action.markers });
      if (action.pick !== undefined) {
        measure.pick(streamId, action.pick);
      }
    } else {
      void writeToCenter(action.x);
    }
  }

  function readoutAt(index: number): string {
    if (values === null || index < 0 || index >= values.length / 2) {
      return "";
    }
    const re = values[2 * index];
    const im = values[2 * index + 1];
    const frequency = frequencies[index] === undefined ? "" : readoutText(frequencies[index], frame?.header.x.unit ?? "", pointSpacing(frequencies));
    if (smith) {
      const z = impedance(re, im, z0);
      return `${frequency}  Z ${numberText(z.r.toFixed(2))} ${z.x < 0 ? "−" : "+"} j${numberText(Math.abs(z.x).toFixed(2))} Ω`;
    }
    return `${frequency}  |${channel.toUpperCase()}| ${numberText(Math.hypot(re, im).toFixed(4))} ∠ ${numberText(((Math.atan2(im, re) * 180) / Math.PI).toFixed(1))}°`;
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      picture,
      extra: smithControls,
      menu: () => [{ label: showProvenance ? "Hide provenance" : "Show provenance", run: () => (showProvenance = !showProvenance) }],
    }),
  );
</script>

{#snippet smithControls()}
    {#if smith}
      <span class="note">Z0 {numberText(z0)} Ω</span>
      <select aria-label="Marker readout" title="What a marker reads on this chart" value={smithReadout} onchange={(event) => onSettings({ readout: event.currentTarget.value })}>
        {#each Object.entries(smith_readouts) as [id, label] (id)}
          <option value={id}>{label}</option>
        {/each}
      </select>
    {/if}
{/snippet}

<figure class="chart">
  <div bind:this={box} class="chart-box" data-stale={stale ? "true" : "false"}>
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
      onpointercancel={onPointerUp}
      onkeydown={onKeyDown}
      oncontextmenu={(event) => onContextMenu(event)}
    ></canvas>
    {#if !smith}
      <AxisControl bind:this={control} name="Radius" unit="" width={36} fromZero
        read={() => ({ min: 0, max: full, top: 0, height: size.height })}
        onSet={setRadius} onFit={() => setRadius({ min: 0, max: fitted(values) })} onAuto={() => setRadius("auto")} onReset={() => setRadius(null)} />
    {/if}
    <PlotBadges {session} streamId={stream.id} />
    <ReadoutCorner rows={corner} onMenu={onContextMenu} />
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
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
