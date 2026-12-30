<script lang="ts">
  import { getContext, onMount } from "svelte";
  import { levelText } from "./lib/format";
  import { ccdfLevel, gaussianCcdf } from "./lib/iq";
  import { latestFrames } from "./lib/latest";
  import { axisValues, isStale, seriesColor, seriesName, type PlotUnit } from "./lib/plot";
  import type { JsonValue, SchemaStream } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";
  import type { ViewPicture } from "./lib/picture";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import TracePlot from "./TracePlot.svelte";

  let {
    session,
    stream,
    scheme,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    scheme: "light" | "dark";
  } = $props();

  let frame = $state.raw<DecodedFrame | null>(null);
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  const xs = $derived(frame === null ? [] : axisValues(frame.header.x));
  const curve = $derived(frame?.channels[0]?.values ?? []);
  // a log axis has no zero: the curve falls to below the axis and ends
  const drawn = (values: ArrayLike<number>): Float64Array =>
    Float64Array.from(values, (value, index) => (value > 0 ? value : values[index - 1] > 0 ? 1e-9 : Number.NaN));

  const unit = $derived.by<PlotUnit | null>(() =>
    frame === null
      ? null
      : {
          key: "ccdf",
          data: {
            x: Float64Array.from(xs),
            xUnit: "dB",
            series: [
              { id: "Signal", unit: "%", values: drawn(curve) },
              { id: "Gaussian noise", unit: "%", values: drawn(xs.map(gaussianCcdf)), dash: [4, 4], color: 4 },
            ],
          },
          axis: { min: 0.001, max: 100 },
          markers: [],
          memoryNames: [],
          xs: [],
          readouts: [],
          logY: true,
          xName: "Above the average (dB)",
          yName: "Probability",
        },
  );

  const rows = $derived.by(() => {
    const info = frame?.header.info ?? {};
    const power = String(info["ccdf.power_unit"] ?? "");
    const number = (id: string, of: string): string => (typeof info[id] === "number" ? levelText(info[id], of) : "–");
    return [
      { label: "Average", value: number("ccdf.average", power) },
      { label: "Peak", value: number("ccdf.peak", power) },
      { label: "Peak / average", value: number("ccdf.papr", "dB") },
      ...[10, 1, 0.1, 0.01].map((percent) => {
        const samples = Number(frame?.header.provenance["iqv.samples"] ?? 0);
        const level = percent * samples < 100 ? null : ccdfLevel(xs, curve, percent); // rarer than one sample
        return { label: `${percent} %`, value: level === null ? "–" : levelText(typeof info["ccdf.papr"] === "number" ? Math.min(level, info["ccdf.papr"]) : level, "dB") };
      }),
    ];
  });
  const warnings = $derived(frame?.header.overload === true ? ["overload"] : []);

  const tile = getContext<TileExports | undefined>("exports");
  let plot = $state<TracePlot | undefined>(undefined);
  const picture = (): ViewPicture | null =>
    frame === null || unit === null
      ? null
      : {
          subject: "",
          frame,
          stream,
          parts: [{ caption: "CCDF", aspect: plot!.aspect(), draw: (width, height) => plot!.picture(width, height) }],
          traces: unit.data.series.map((series, index) => ({ key: seriesName(series), name: seriesName(series), color: seriesColor(series, index), what: "", sweeps: "" })),
          markers: [],
          facts: rows,
        };
  onMount(() => tile?.tools({ menu: () => [], picture }));
  const nothing = (): void => {};
</script>

<div class="part">
  {#if unit === null}
    <p>Waiting for samples…</p>
  {:else}
    <TracePlot
      bind:this={plot}
      {session}
      {unit}
      {scheme}
      stale={isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence)}
      streamId={stream.id}
      label="CCDF"
      markers={[]}
      activeId=""
      frameXUnit="dB"
      onDown={nothing}
      onMove={nothing}
      onMenu={nothing}
      onRange={nothing}
      onFit={nothing}
      onAutoRange={nothing}
      onResetRange={nothing}
    />
    <ReadoutCorner rows={[]} results={rows} {warnings} />
  {/if}
</div>

<style>
  .part {
    display: flex;
    flex: 1;
    min-height: 0;
    min-width: 0;
    position: relative;
  }
  p {
    margin: auto;
    color: var(--text-dim);
  }
</style>
