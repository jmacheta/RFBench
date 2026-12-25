<script lang="ts">
  import { getContext, onMount } from "svelte";
  import { axisSetting, holdRange, levelRange, withAxis, type Range } from "./lib/axis";
  import { numberText, formatParts } from "./lib/format";
  import { latestFrames } from "./lib/latest";
  import { measureOfFrame, measurementHeadline, noiseLimitLine } from "./lib/measure";
  import { isStale, stableLevelAxis, type PlotData, type PlotUnit } from "./lib/plot";
  import type { JsonValue, SchemaStream } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";
  import TracePlot from "./TracePlot.svelte";
  import type { ViewPicture } from "./lib/picture";

  // L(f) of the stream's phase noise measurement: dBc/Hz against the offset from the carrier on a log axis, the
  // measured offsets marked.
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

  const unit_name = "dBc/Hz";
  const tileId = getContext<string>("tileId");
  let frame = $state<DecodedFrame | null>(null);
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  const autoscale = $derived(settings.autoscale === true);
  const result = $derived(measureOfFrame(frame)?.measurement ?? null);
  const curve = $derived(result?.id === "phase_noise" ? (result.curve ?? []).filter((point) => Number.isFinite(point.y) && point.x > 0) : []);
  // Why there is no curve.
  const note = $derived(
    result?.id !== "phase_noise" ? "Choose Phase noise in the Measure section of the device panel." : result.warnings.join("; ") || "Waiting for a sweep…",
  );

  const unit = $derived.by<PlotUnit | null>(() => {
    if (frame === null || curve.length < 2) {
      return null;
    }
    const data: PlotData = {
      x: Float64Array.from(curve, (point) => point.x),
      xUnit: "Hz",
      series: [{ id: "L(f)", unit: unit_name, values: Float64Array.from(curve, (point) => point.y) }],
    };
    const limits = noiseLimitLine(result?.noise_points);
    const own = axisSetting(settings, "phase_noise", unit_name);
    // Held from the first complete sweep of the window, so the axis does not move from sweep to sweep.
    const levels = [...data.series[0].values, ...limits.flatMap((piece) => [piece.y, piece.y2!])];
    // The limits belong to the window: a new one moves the axis.
    const shown = `${frame.header.x.start}:${frame.header.x.stop}:${limits.map((piece) => `${piece.y},${piece.y2}`).join()}`;
    const complete = frame.header.complete !== false;
    const axis = own !== null && own !== "auto" ? own : autoscale ? null : holdRange(`${tileId}:phase_noise`, shown, complete, () => levelRange(Math.min(...levels), Math.max(...levels), 40));
    const marks = (result?.noise_points ?? []).flatMap((point) => {
      if (point.level === undefined) {
        return [];
      }
      const offset = formatParts(point.offset, "Hz");
      return [{ x: point.offset, y: point.level, label: `${offset.mantissa} ${offset.unit}: ${point.at_most ? "≤ " : ""}${numberText(point.level.toFixed(1))}${point.passed === false ? " FAIL" : ""}` }];
    });
    return { key: "phase_noise", data, axis, markers: [], art: { bands: [], lines: [], segments: limits, marks }, memoryNames: [], xs: [], readouts: [], logX: true };
  });

  function setRange(range: Range | null): void {
    onSettings({ autoscale: false, ranges: withAxis(settings, "phase_noise", range, unit_name) });
  }

  const tile = getContext<TileExports | undefined>("exports");
  let plot = $state<TracePlot | undefined>(undefined);
  const picture = (): ViewPicture | null =>
    frame === null || unit === null ? null : { subject: "", frame, stream, parts: [{ caption: "Phase noise", height: 400, draw: (width, height) => plot!.picture(width, height) }], traces: [], markers: [], facts: [] };
  onMount(() => tile?.tools({ controls: viewControls, menu: () => [], picture }));
  const nothing = (): void => {};
</script>

{#snippet viewControls()}
  <label class="autoscale">
    <input type="checkbox" checked={autoscale} onchange={(event) => onSettings({ autoscale: event.currentTarget.checked, ranges: {} })} />
    Autoscale
  </label>
{/snippet}

{#if unit === null}
  <p class="note">{note}</p>
{:else}
  <TracePlot
    bind:this={plot}
    {session}
    {unit}
    {scheme}
    measurement={measurementHeadline(result)}
    stale={isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence)}
    streamId={stream.id}
    label="Phase noise"
    markers={[]}
    activeId=""
    frameXUnit="Hz"
    onDown={nothing}
    onMove={nothing}
    onKey={nothing}
    onMenu={nothing}
    onRange={setRange}
    onFit={() => unit !== null && setRange(stableLevelAxis(unit.data))}
    onAutoRange={() => onSettings({ autoscale: true, ranges: {} })}
    onResetRange={() => setRange(null)}
  />
{/if}

<style>
  .note {
    margin: auto;
    color: var(--text-dim);
    text-align: center;
  }
  .autoscale {
    display: flex;
    gap: 0.2rem;
    align-items: center;
  }
</style>
