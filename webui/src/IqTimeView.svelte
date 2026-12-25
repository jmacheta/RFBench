<script lang="ts">
  import type { TileExports } from "./tile_ops";
  import { getContext, onMount } from "svelte";
  import TracePlot from "./TracePlot.svelte";
  import type { ViewPicture } from "./lib/picture";
  import { seriesColor, frameStep } from "./lib/plot";
  import { channelLabel } from "./lib/views";
  import PlotMenu from "./PlotMenu.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import TraceReadout from "./TraceReadout.svelte";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { demodReadout, iqRange, iqViewChannels } from "./lib/iq";
  import { latestFrames } from "./lib/latest";
  import { cornerRows, measureOfFrame, placeMarker, plotLevel, plotX, type Readout } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { defaultLevelAxis, frameToPlotData, isStale, plotProvenance, stableLevelAxis, type PlotData, type PlotUnit } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // One quantity of an IQ capture against time (I and Q, amplitude, frequency, phase or the demodulated signal) or the
  // spectrum of the demodulated signal; the view id says which.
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

  const tileId = getContext<string>("tileId");
  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  const channels = $derived(iqViewChannels(view, settings));
  const label = $derived(stream.label || stream.id);
  const autoscale = $derived(settings.autoscale === true);
  let frame = $state<DecodedFrame | null>(null);
  const demodulated = $derived(view === "iq_demod" || view === "iq_audio");
  // with the demodulation off no frames come, and the last one would stand as if it were current
  const off = $derived(demodulated && (measure.of(streamId).iq_view?.demod ?? "off") === "off");
  const readout = $derived(demodulated && frame !== null ? demodReadout((frame.header.info ?? {}) as Record<string, JsonValue>, String(frame.header.provenance?.["iqv.demod"])) : null);
  let menu = $state<PlotMenu | null>(null);
  let showProvenance = $state(false);
  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, session.schema as SchemaJson));

  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  const unit = $derived.by((): PlotUnit | null => {
    const current = frame;
    const all = current === null ? null : frameToPlotData(current);
    if (current === null || all === null) {
      return null;
    }
    const data: PlotData = {
      x: all.x,
      xUnit: all.xUnit,
      // I and Q take the first two trace colours, a single quantity the first
      series: channels.flatMap((id, index) => all.series.filter((series) => series.id === id).map((series) => ({ ...series, color: index + 1 }))),
    };
    const key = channels.length === 1 ? channels[0] : "iq";
    const yUnit = data.series[0]?.unit ?? "";
    const provenance = current.header.provenance ?? {};
    const own = axisSetting(settings, key, yUnit);
    let axis: Range | null;
    if (own !== null && own !== "auto") {
      axis = own;
    } else if (autoscale) {
      axis = null;
    } else {
      // held until the capture's settings change, so the axis stands still from frame to frame
      const shown = [key, yUnit, data.x[data.x.length - 1], provenance["iqv.bandwidth"], provenance["iqv.offset"], provenance["iqv.rate"],
        provenance["iqv.low_pass"], provenance["iqv.high_pass"], provenance["iqv.deemphasis"]].join(":");
      const values = data.series.map((series) => series.values);
      axis = holdRange(`${tileId}:${key}`, shown, true, () => iqRange(view, values, provenance["iqv.bandwidth"]) ?? defaultLevelAxis(data));
    }
    // a marker stands on the channel it was placed on, and shows in the view that draws it
    const readouts: Readout[] = (measureOfFrame(current)?.markers ?? []).filter((readout) => channels.includes(readout.channel ?? ""));
    const markers = readouts.flatMap((readout) => {
      const y = plotLevel(readout.y);
      return readout.found && readout.x !== undefined && y !== null ? [{ id: readout.id, x: plotX(readout.x, data.xUnit), y, noise: readout.noise, unit: readout.unit }] : [];
    });
    return { key, data, axis, markers, art: null, memoryNames: [], xs: Array.from(data.x), readouts };
  });

  function setRange(range: Range | null): void {
    onSettings({ autoscale: false, ranges: withAxis(settings, unit?.key ?? "", range, unit?.data.series[0]?.unit ?? "") });
  }

  const fit = (): void => setRange(unit === null ? null : stableLevelAxis(unit.data));
  const toggleAutoscale = (): void => onSettings({ autoscale: !autoscale, ranges: {} });

  let plot = $state<TracePlot | undefined>(undefined);

  function picture(): ViewPicture | null {
    if (off || frame === null || unit === null) {
      return null;
    }
    return {
      subject: "",
      frame,
      stream,
      parts: [{ caption: label, height: 400, draw: (width, height) => plot!.picture(width, height) }],
      traces: unit.data.series.map((series, index) => ({ name: channelLabel(stream, series.id), color: seriesColor(series, index), what: "One capture", sweeps: "" })),
      markers: cornerRows(unit.readouts, frame.header.x.unit ?? "", "", frameStep(frame)).map((row, at) => ({ row, on: channelLabel(stream, unit.readouts[at].channel ?? "") })),
      facts: (readout?.rows ?? []).map((row) => ({ label: row.label, value: row.value })),
    };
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
  {#if view === "iq_amplitude"}
        <label>
          Scale
          <select aria-label="Amplitude scale" value={settings.amplitude_db === true ? "db" : "linear"} onchange={(event) => onSettings({ amplitude_db: event.currentTarget.value === "db" })}>
            <option value="linear">Linear</option>
            <option value="db">dB</option>
          </select>
        </label>
      {/if}
      <label class="autoscale">
        <input type="checkbox" checked={autoscale} onchange={toggleAutoscale} />
        Autoscale
      </label>
{/snippet}

<figure class="plot">
  <div class="part">
    {#if off}
      <p class="message">Demodulation is off: choose AM, FM or PM under IQ views in the Traces chip.</p>
    {:else if unit !== null}
      <TracePlot
        bind:this={plot}
        {session}
        {unit}
        {scheme}
        {stale}
        streamId={stream.id}
        label={label}
        markers={measure.of(streamId).markers}
        activeId={measure.active(streamId)}
        frameXUnit={view === "iq_audio" ? "Hz" : "s"}
        onDown={(id) => measure.pick(streamId, id)}
        onMove={(id, x) => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) })}
        onKey={(action) => {
          if (action.type === "markers") {
            void measure.update(streamId, { markers: action.markers });
          }
        }}
        onRange={setRange}
        onFit={fit}
        onAutoRange={() => onSettings({ autoscale: true, ranges: {} })}
        onResetRange={() => setRange(null)}
        onMenu={(event, x, hit, resetZoom) => void menu?.open(event, { x, hit, frame, markable: true, channel: channels[0], resetZoom })}
      />
      {#if readout !== null}
        <ReadoutCorner rows={[]} results={readout.rows} warnings={readout.warnings} />
      {/if}
    {/if}
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <TraceReadout {frame} schema={session.schema as SchemaJson} memories={[]} />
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
  .part {
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
    min-width: 0;
    position: relative;
  }
  .autoscale {
    display: flex;
    gap: 0.2rem;
    align-items: center;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
