<script lang="ts">
  import { drawPlane, geometry, type PlaneLine } from "./lib/smith_chart";
  import { isLeftOut } from "./lib/picture_mode";
  import type { TileExports } from "./tile_ops";
  import { onMount, getContext } from "svelte";
  import AxisControl from "./AxisControl.svelte";
  import { axisSetting, withAxis, type Range } from "./lib/axis";
  import { axisValues, isStale, plotProvenance, frameStep, levelsOfChannel } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { channelText, memoryTrace, type ViewPicture } from "./lib/picture";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { cornerRows } from "./lib/readout";
  import { measureOfFrame } from "./lib/measure";
  import { placeMarker } from "./lib/markers";
  import { measureOf } from "./lib/measure.svelte";
    import { key_help } from "./lib/keys";
  import { applyKeyAction, markerKey, writeToCenter } from "./lib/plot_gestures";
  import { numberText, pointSpacing, readoutText } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { drawnMemories, drawnTraces, holds, traceOfMarker } from "./lib/traces";
  import { impedanceText, impedance, markersOnChannel, nearestPoint, referenceOhm, tileChannels, smith_readouts } from "./lib/vna";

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

  let frame = $state.raw<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let cursor = $state(-1); // −1 when none
  let observer: ResizeObserver | null = null;
  let size = $state({ width: 0, height: 0 });
  let dragId = "";
  let downX = 0;
  let downY = 0;
  let dragged = false;

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  const lines = $derived.by((): PlaneLine[] => {
    const current = frame;
    if (current === null) {
      return [];
    }
    const traces = measure.of(streamId).traces;
    const live = drawnTraces(current, traces, measure.hidden[streamId] ?? [], channels).filter((trace) => trace.source === channel && current.channels[trace.index].complex);
    const stored = drawnMemories(measure.memory.of(streamId), current, traces, channels).filter((memory) => memory.source === channel);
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
  const smithReadout = $derived((typeof settings.readout === "string" && settings.readout in smith_readouts ? settings.readout : "smith") as keyof typeof smith_readouts);
  const readouts = $derived(
    markersOnChannel(measureOfFrame(frame)?.markers ?? [], channel, (id) => measure.of(streamId).markers.find((marker) => marker.id === id)?.reference, (readout) => {
      const index = readout.memory !== undefined ? -1 : (frame?.channels.findIndex((candidate) => candidate.id === channel && candidate.complex) ?? -1);
      return frame === null || index < 0 ? null : { xs: axisValues(frame.header.x), values: frame.channels[index].values, delay: measureOfFrame(frame)?.delay?.[index], unwrap: measureOfFrame(frame)?.unwrap?.[index], z0: referenceOhm(frame.header) };
    }),
  );
  const corner = $derived(cornerRows(readouts, frame?.header.x.unit ?? "", measure.active(streamId), frameStep(frame), smith ? smithReadout : "polar"));
  let showProvenance = $state(false);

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

  const markerDots = $derived(
    readouts.flatMap((readout) => {
      const y = readout.y;
      if (readout.channel !== channel || y === undefined || typeof y !== "object") {
        return [];
      }
      const setting = measure.of(streamId).markers.find((marker) => marker.id === readout.id);
      if (readout.memory !== undefined && !lines.some((line) => line.stored !== null && holds(line.stored, setting, channels))) {
        return [];
      }
      return [{ id: readout.id, re: y.re, im: y.im }];
    }),
  );

  $effect(() => {
    // the colours come from the style sheet
    void scheme;
    if (canvas !== null) {
      drawPlane(canvas, { lines, dots: markerDots, area: size, smith, marked: cursor, top: full, z0 });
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
          square: true,
          draw: (width, height) => {
            const el = document.createElement("canvas");
            drawPlane(el, { lines: lines.filter((line) => !isLeftOut(line.name)), dots: markerDots, area: { width, height }, smith, marked: -1, top: full, z0 });
            return el;
          },
        },
      ],
      traces: lines.map(({ id, name, stored }) => (stored !== null ? memoryTrace(name, stored, `--uplot-trace-${id}`) : { key: name, name, color: `--uplot-trace-${id}`, ...channelText(current, schema, channel, id) })),
      markers: cornerRows(readouts, current.header.x.unit ?? "", "", frameStep(current), smith ? smithReadout : "polar").map((row) => ({ row, on: channel.toUpperCase() })),
      facts: smith ? [{ label: "Reference impedance", value: `${numberText(z0)} Ω` }] : [],
    };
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

  function onKeyDown(event: KeyboardEvent): void {
    if (frequencies.length >= 2) {
      markerKey(event, frequencies, measure.of(streamId).markers, measure.active(streamId), measureOfFrame(frame)?.markers ?? [], (action) =>
        applyKeyAction(measure, streamId, action, (x) => void writeToCenter(session, x)),
      );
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
      return `${frequency}  ${impedanceText(impedance(re, im, z0))}`;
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
      <AxisControl name="Radius" unit="" width={36} fromZero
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
