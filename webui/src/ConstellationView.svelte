<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { numberText } from "./lib/format";
  import { largest } from "./lib/iq";
  import { latestFrames } from "./lib/latest";
  import type { ViewPicture } from "./lib/picture";
  import { cssColor, isStale, pixelRatio, plot_font, plotProvenance } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The constellation of an IQ capture: its points on the I/Q plane, a square with the same scale on both axes.
  let {
    session,
    stream,
    settings,
    onSettings,
    scheme,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
    scheme: "light" | "dark";
  } = $props();

  const tileId = getContext<string>("tileId");
  let frame = $state<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let size = $state({ width: 0, height: 0 });
  let showProvenance = $state(false);

  const points = $derived(frame?.channels.find((channel) => channel.complex)?.values ?? null);
  const unit = $derived(frame?.channels[0]?.unit ?? "");
  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, session.schema as SchemaJson));

  // The half width of both axes: the user's, the one of every frame with Autoscale, else the first capture's, held until
  // the capture's settings change.
  const manual = $derived(axisSetting(settings, "radius", unit));
  const full = $derived.by((): number => {
    if (manual !== null && manual !== "auto") {
      return manual.max;
    }
    const current = points;
    if (current === null) {
      return 1;
    }
    const fit = (): Range => ({ min: 0, max: largest([current]) });
    if (manual === "auto") {
      return fit().max;
    }
    const provenance = frame?.header.provenance ?? {};
    const shown = [unit, provenance["iqv.bandwidth"], provenance["iqv.offset"], provenance["iqv.rate"], provenance["iqv.samples"]].join(":");
    return holdRange(`${tileId}:radius`, shown, true, fit)?.max ?? 1;
  });
  const setRadius = (range: Range | "auto" | null): void => onSettings({ ranges: withAxis(settings, "radius", range, unit) });

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => (frame = next));
    const observer = new ResizeObserver(() => {
      if (box !== null) {
        size = { width: box.clientWidth, height: box.clientHeight };
      }
    });
    if (box !== null) {
      observer.observe(box);
    }
    return () => {
      off();
      observer.disconnect();
    };
  });

  $effect(() => {
    void scheme;
    if (canvas !== null) {
      draw(canvas, size, full, points);
    }
  });

  /** Draws the axes and the points: the canvas holds one pixel per device pixel and draws in CSS pixels. */
  function draw(el: HTMLCanvasElement, area: { width: number; height: number }, radius: number, current: ArrayLike<number> | null): void {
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
    const margin = 26;
    const half = Math.max(10, Math.min(area.width, area.height) / 2 - margin);
    const cx = area.width / 2;
    const cy = area.height / 2;
    ctx.lineWidth = 1;
    ctx.strokeStyle = cssColor("--uplot-grid", "#c9ccd2");
    ctx.fillStyle = cssColor("--uplot-axis", "#5a6068");
    ctx.font = `11px ${plot_font}`;
    ctx.textAlign = "center";
    for (const step of [-1, -0.5, 0, 0.5, 1]) {
      const x = cx + step * half;
      const y = cy - step * half;
      ctx.beginPath();
      ctx.moveTo(x, cy - half);
      ctx.lineTo(x, cy + half);
      ctx.moveTo(cx - half, y);
      ctx.lineTo(cx + half, y);
      ctx.stroke();
      const text = numberText(String(+(step * radius).toPrecision(3)));
      ctx.fillText(text, x, cy + half + 14);
      if (step !== -1) {
        ctx.textAlign = "right";
        ctx.fillText(text, cx - half - 4, y + 4);
        ctx.textAlign = "center";
      }
    }
    ctx.fillText(`I ${unit}`, cx + half - 12, cy - 4);
    ctx.fillText(`Q ${unit}`, cx + 14, cy - half + 12);
    let clipped = 0;
    ctx.fillStyle = cssColor("--uplot-trace-1", "#0057b8");
    for (let index = 0; current !== null && index + 1 < current.length; index += 2) {
      const re = current[index] / radius;
      const im = current[index + 1] / radius;
      if (Math.abs(re) > 1 || Math.abs(im) > 1) {
        ++clipped;
        continue;
      }
      ctx.fillRect(cx + re * half - 1, cy - im * half - 1, 2, 2);
    }
    if (clipped > 0) {
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillText(`${clipped} outside`, cx, cy - half - 8);
    }
    el.dataset.radius = String(radius);
    el.dataset.points = String(current === null ? 0 : current.length / 2);
    el.dataset.clipped = String(clipped);
  }

  function picture(): ViewPicture | null {
    if (frame === null || points === null) {
      return null;
    }
    const part = {
      caption: "Constellation",
      height: 520,
      draw: (width: number, height: number) => {
        const el = document.createElement("canvas");
        draw(el, { width, height }, full, points);
        return el;
      },
    };
    return { subject: "", frame, stream, parts: [part], traces: [], markers: [], facts: [] };
  }

  const tile = getContext<TileExports | undefined>("exports");
  onMount(() =>
    tile?.tools({
      picture,
      menu: () => [{ label: showProvenance ? "Hide provenance" : "Show provenance", run: () => (showProvenance = !showProvenance) }],
    }),
  );
</script>


<figure class="chart">
  <div bind:this={box} class="chart-box" data-stale={stale ? "true" : "false"}>
    <canvas
      bind:this={canvas}
      data-stream={stream.id}
      aria-label="Constellation"
      oncontextmenu={(event) => void menu?.open(event, { x: null, hit: "", frame, markable: false })}
    ></canvas>
    <AxisControl
      name="Radius"
      {unit}
      width={36}
      fromZero
      read={() => ({ min: 0, max: full, top: 0, height: size.height })}
      onSet={setRadius}
      onFit={() => setRadius(points === null ? null : { min: 0, max: largest([points]) })}
      onAuto={() => setRadius("auto")}
      onReset={() => setRadius(null)}
    />
    <PlotBadges {session} streamId={stream.id} />
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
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
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
