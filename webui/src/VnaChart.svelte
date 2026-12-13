<script lang="ts">
  import { onMount } from "svelte";
  import { axisValues, isStale, plotProvenance } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { formatQuantity } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { gammaOf, impedance, nearestPoint, reactanceCircle, resistanceCircle, shownChannels, smith_grid } from "./lib/vna";

  // The Smith chart and the polar view of doc/webui.md#vna-views: one complex channel on the Γ plane, drawn on a
  // canvas at the device's pixel ratio, with a cursor readout of the nearest point; the format is the view id.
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
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let cursor = $state(-1); // the point under the cursor, −1 when none
  let observer: ResizeObserver | null = null;
  let size = $state({ width: 0, height: 0 });

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  const values = $derived(frame?.channels.find((candidate) => candidate.id === channel && candidate.complex)?.values ?? null);
  const frequencies = $derived(frame === null ? [] : axisValues(frame.header.x));
  const readout = $derived(readoutAt(cursor));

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
    draw(values, size, scheme, smith, cursor);
  });

  /** The centre and the radius of the unit circle in CSS pixels. */
  function geometry(width: number, height: number): { cx: number; cy: number; radius: number } {
    return { cx: width / 2, cy: height / 2, radius: Math.max(10, Math.min(width, height) / 2 - label_margin) };
  }

  /** Reads one colour from the CSS custom properties of the current scheme (src/styles.css). */
  function cssColor(name: string, fallback: string): string {
    const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return value === "" ? fallback : value;
  }

  /**
   * Draws the grid and the trace: the canvas holds one pixel per device pixel and draws in CSS pixels.
   *
   * @param trace the channel's re and im back to back, null before the first frame
   * @param area the box size in CSS pixels
   * @param _scheme the colour scheme, so a change redraws
   * @param isSmith whether the grid is the Smith chart's or the polar one
   * @param marked the point under the cursor, −1 for none
   */
  function draw(trace: Float32Array | null, area: { width: number; height: number }, _scheme: string, isSmith: boolean, marked: number): void {
    const el = canvas;
    if (el === null || area.width === 0 || area.height === 0) {
      return;
    }
    const ratio = window.devicePixelRatio || 1;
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
    const trace_color = cssColor("--uplot-trace-1", "#0057b8");
    ctx.font = `11px ${getComputedStyle(document.documentElement).getPropertyValue("--font-ui") || "system-ui"}`;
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
        ctx.fillText(String(r), cx + g.re * radius + (r === 0 ? 8 : 0), cy - 2);
      }
      ctx.textBaseline = "middle";
      for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
        const g = gammaOf(0, x);
        ctx.textAlign = g.re > 0.1 ? "left" : g.re < -0.1 ? "right" : "center";
        ctx.fillText(`${x > 0 ? "+" : "−"}j${Math.abs(x)}`, cx + g.re * (radius + 6), cy - g.im * (radius + 8));
      }
    } else {
      ctx.textAlign = "center";
      ctx.textBaseline = "bottom";
      for (const r of [0.2, 0.4, 0.6, 0.8]) {
        ctx.fillText(String(r), cx + r * radius - 8, cy - 2);
      }
      ctx.textBaseline = "middle";
      for (let angle = -150; angle <= 180; angle += 30) {
        const a = (angle * Math.PI) / 180;
        ctx.textAlign = Math.abs(Math.cos(a)) < 0.1 ? "center" : Math.cos(a) > 0 ? "left" : "right";
        ctx.fillText(`${angle}°`, cx + Math.cos(a) * (radius + 5), cy - Math.sin(a) * (radius + 8));
      }
    }
    el.dataset.points = "0";
    if (trace === null || trace.length < 2) {
      return;
    }
    ctx.strokeStyle = trace_color;
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    for (let index = 0; index < trace.length / 2; ++index) {
      const x = cx + trace[2 * index] * radius;
      const y = cy - trace[2 * index + 1] * radius;
      if (index === 0) {
        ctx.moveTo(x, y);
      } else {
        ctx.lineTo(x, y);
      }
    }
    ctx.stroke();
    ctx.fillStyle = trace_color;
    ctx.beginPath();
    ctx.arc(cx + trace[0] * radius, cy - trace[1] * radius, 3, 0, 2 * Math.PI);
    ctx.fill(); // the first point of the sweep, so the direction of the trace is visible
    if (marked >= 0 && marked < trace.length / 2) {
      ctx.strokeStyle = axis;
      circle(cx + trace[2 * marked] * radius, cy - trace[2 * marked + 1] * radius, 5);
    }
    el.dataset.points = String(trace.length / 2);
  }

  /**
   * The point nearest to the pointer, on the Γ plane.
   *
   * @param event the pointer event on the canvas
   */
  function track(event: PointerEvent): void {
    const el = canvas;
    if (el === null || values === null) {
      return;
    }
    const bounds = el.getBoundingClientRect();
    const { cx, cy, radius } = geometry(bounds.width, bounds.height);
    const re = (event.clientX - bounds.left - cx) / radius;
    const im = -(event.clientY - bounds.top - cy) / radius;
    cursor = Math.hypot(re, im) > 1.1 ? -1 : nearestPoint(values, re, im);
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
    const frequency = frequencies[index] === undefined ? "" : formatQuantity(frequencies[index], frame?.header.x.unit ?? "", 6);
    if (smith) {
      const z = impedance(re, im);
      return `${frequency}  Z ${z.r.toFixed(2)} ${z.x < 0 ? "−" : "+"} j${Math.abs(z.x).toFixed(2)} Ω`;
    }
    return `${frequency}  |${channel.toUpperCase()}| ${Math.hypot(re, im).toFixed(4)} ∠ ${((Math.atan2(im, re) * 180) / Math.PI).toFixed(1)}°`;
  }
</script>

<figure class="chart">
  <figcaption>
    <select aria-label="Channel" value={channel} onchange={(event) => onSettings({ channel: event.currentTarget.value })}>
      {#each channels as id (id)}
        <option value={id}>{id.toUpperCase()}</option>
      {/each}
    </select>
    {#if smith}<span class="note">Z0 50 Ω</span>{/if}
  </figcaption>
  <div bind:this={box} class="chart-box" data-stale={stale ? "true" : "false"}>
    <canvas
      bind:this={canvas}
      data-vna-view={view}
      data-stream={stream.id}
      data-channel={channel}
      onpointermove={track}
      onpointerleave={() => (cursor = -1)}
    ></canvas>
  </div>
  <!-- The cursor readout; the marker readout of the measurement layer (doc/plan.md#p6) takes its place beside it. -->
  <p class="readout" data-readout>{readout}</p>
  {#if session.detailsOpen}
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
  figcaption {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    font-size: 0.85em;
  }
  figcaption select {
    padding: 0 0.2rem;
  }
  .note {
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
    font-family: var(--font-readout);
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
