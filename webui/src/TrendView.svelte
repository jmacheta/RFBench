<script module lang="ts">
  import { Trend } from "./lib/trend";
  import type { DeviceSession } from "./lib/session.svelte";

  // The samples outlast a remount of the tile.
  const kept = new WeakMap<DeviceSession, Map<string, Trend>>();

  function trendOf(session: DeviceSession, key: string): Trend {
    const own = kept.get(session) ?? new Map<string, Trend>();
    kept.set(session, own);
    const trend = own.get(key) ?? new Trend();
    own.set(key, trend);
    return trend;
  }
</script>

<script lang="ts">
  import { getContext, onMount } from "svelte";
  import { axisSetting, niceRange, withAxis, type Range } from "./lib/axis";
  import { levelText, readoutText } from "./lib/format";
  import { latestFrames } from "./lib/latest";
  import { measureOfFrame, measurements } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { axisValues, seriesColor, seriesName, type PlotUnit } from "./lib/plot";
  import type { JsonValue, SchemaStream } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import { trendCsv, trendData, trendFacts, type Quantity } from "./lib/trend";
  import { markersOnChannel, referenceOhm, tileChannels } from "./lib/vna";
  import { channelLabel } from "./lib/views";
  import type { TileExports } from "./tile_ops";
  import TracePlot from "./TracePlot.svelte";
  import type { ViewPicture } from "./lib/picture";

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

  const vna = $derived(view === "vna_trend");
  const levels = $derived(view === "level_trend");
  const quantities = $derived<{ id: Quantity; label: string }[]>([
    { id: "level", label: "Level" },
    ...(vna ? [{ id: "phase" as const, label: "Phase" }] : []),
    { id: "x", label: "Frequency change" },
    { id: "measurement", label: "Measurement" },
  ]);
  const quantity = $derived(quantities.find((entry) => entry.id === settings.trend)?.id ?? "level");
  const measure = $derived(measureOf(session));
  const only = $derived(vna ? (tileChannels(view, settings, stream.channels ?? [])[0] ?? "") : "");
  const key = $derived(`${stream.id}:${only}`);
  let frame = $state.raw<DecodedFrame | null>(null);
  const trend = $derived(trendOf(session, key));

  /** A marker of a VNA tile is read on the tile's S-parameter. */
  function sample(next: DecodedFrame): void {
    if (next.header.swept !== undefined) {
      return;
    }
    if (levels) {
      trend.addLevels(Date.parse(next.header.time), next.channels.map((channel) => ({ name: channelLabel(stream, channel.id), unit: channel.unit, value: channel.values[0] })));
      return;
    }
    const header = measureOfFrame(next);
    const held = header?.markers ?? [];
    const markers = !vna ? held : markersOnChannel(held, only, () => undefined, (readout) => {
      const index = readout.memory !== undefined ? -1 : next.channels.findIndex((candidate) => candidate.id === only && candidate.complex);
      return index < 0 ? null : { xs: axisValues(next.header.x), values: next.channels[index].values, delay: header?.delay?.[index], z0: referenceOhm(next.header) };
    });
    if (markers.length > 0 || header?.measurement != null) {
      trend.add(Date.parse(next.header.time), next.header.x.unit ?? "", markers, header?.measurement ?? null);
    }
  }
  // Every sweep counts, also while the page is hidden and nothing is drawn.
  $effect(() => session.onFrame(stream.id, sample));
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next), true));

  const nameOf = (id: string): string => measurements.find((entry) => entry.id === id)?.label ?? id;
  const unit = $derived.by<PlotUnit | null>(() => {
    const data = frame === null ? null : trendData(trend, quantity);
    if (data === null) {
      return null;
    }
    const levels = data.series.flatMap((series) => Array.from(series.values).filter((value) => !Number.isNaN(value)));
    const low = levels.reduce((a, b) => Math.min(a, b));
    const high = levels.reduce((a, b) => Math.max(a, b));
    const own = axisSetting(settings, `trend_${quantity}`, data.series[0].unit);
    const room = Math.max((high - low) * 0.05, quantity === "x" ? 1 : 0.1);
    return {
      key: `trend:${quantity}`,
      data: { ...data, series: data.series.map((series) => (quantity === "measurement" ? { ...series, name: nameOf(series.id) } : series)) },
      axis: own !== null && own !== "auto" ? own : niceRange({ min: low - room, max: high + room }),
      markers: [],
      memoryNames: [],
      xs: [],
      readouts: [],
      yName: quantity === "x" ? "Frequency change" : undefined,
    };
  });

  const text = (value: number, of: string): string => (of === "Hz" || of === "s" ? readoutText(value, of, Math.abs(value) / 1e6 || 1) : levelText(value, of));
  const change = (value: number, of: string): string => `${value > 0 ? "+" : ""}${text(value, of.startsWith("dB") ? "dB" : of)}`;
  const facts = $derived(
    frame === null
      ? []
      : trendFacts(trend, quantity).map((one) => ({
          label: quantity === "measurement" ? nameOf(one.name) : one.name,
          value: `${text(one.now, one.unit)}, drift ${change(one.drift, one.unit)}, spread ${text(one.spread, one.unit.startsWith("dB") ? "dB" : one.unit)}`,
        })),
  );

  function setRange(range: Range | null): void {
    onSettings({ ranges: withAxis(settings, `trend_${quantity}`, range, unit?.data.series[0].unit ?? "") });
  }

  const tile = getContext<TileExports | undefined>("exports");
  let plot = $state<TracePlot | undefined>(undefined);
  const picture = (): ViewPicture | null =>
    frame === null || unit === null
      ? null
      : {
          subject: "",
          frame,
          stream,
          parts: [{ caption: "Trend", aspect: plot!.aspect(), draw: (width, height) => plot!.picture(width, height) }],
          traces: unit.data.series.map((series, index) => ({ key: seriesName(series), name: seriesName(series), color: seriesColor(series, index), what: "", sweeps: "" })),
          markers: [],
          facts,
        };
  const csv = (): string | null => (trend.times.length === 0 ? null : trendCsv(trend, [`device=${session.deviceName}`, `stream=${stream.id}`, ...(vna ? [`channel=${only}`] : [])]));
  onMount(() => tile?.tools({ controls: viewControls, menu: () => [], picture, csv }));
  const nothing = (): void => {};
</script>

{#snippet viewControls()}
  {#if !levels}
    <select aria-label="Trend of" value={quantity} onchange={(event) => onSettings({ trend: event.currentTarget.value })}>
      {#each quantities as entry (entry.id)}<option value={entry.id}>{entry.label}</option>{/each}
    </select>
  {/if}
  <button title="Forget the samples and start over" onclick={() => { trend.clear(); frame = null; }}>Restart</button>
{/snippet}

{#if unit === null}
  <p class="note">{quantity === "measurement" ? "No measurement" : !levels && measure.of(stream.id).markers.length === 0 ? "No markers" : levels ? "Waiting for a reading…" : "Waiting for a sweep…"}</p>
{:else}
  <TracePlot
    bind:this={plot}
    {session}
    {unit}
    {scheme}
    stale={false}
    streamId={stream.id}
    label="Trend"
    markers={[]}
    activeId=""
    frameXUnit="s"
    onDown={nothing}
    onMove={nothing}
    onKey={nothing}
    onMenu={nothing}
    onRange={setRange}
    onFit={() => setRange(null)}
    onAutoRange={() => setRange(null)}
    onResetRange={() => setRange(null)}
  />
  <dl data-testid="trend-facts">
    {#each facts as fact (fact.label)}<div><dt>{fact.label}</dt><dd>{fact.value}</dd></div>{/each}
  </dl>
{/if}

<style>
  .note {
    margin: auto;
    color: var(--text-dim);
  }
  dl {
    display: flex;
    flex-wrap: wrap;
    gap: 0.2rem 1.2rem;
    margin: 0;
    padding: 0.2rem 0.6rem;
    font-size: var(--t-s);
  }
  dl div {
    display: flex;
    gap: 0.4rem;
  }
  dt {
    font-weight: 600;
  }
  dd {
    margin: 0;
  }
</style>
