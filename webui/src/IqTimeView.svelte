<script lang="ts">
  import { getContext, onMount } from "svelte";
  import TracePlot from "./TracePlot.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import TraceReadout from "./TraceReadout.svelte";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { iqRange, iqViewChannels } from "./lib/iq";
  import { latestFrames } from "./lib/latest";
  import { measureOfFrame, placeMarker, plotLevel, plotX, type Readout } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { defaultLevelAxis, frameToPlotData, isStale, plotProvenance, stableLevelAxis, type PlotData, type PlotUnit } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // One quantity of an IQ capture against time: I and Q, amplitude, frequency or phase; the view id says which.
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
      const shown = [key, yUnit, data.x[data.x.length - 1], provenance["iqv.bandwidth"], provenance["iqv.offset"], provenance["iqv.rate"]].join(":");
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
  const place = (x: number): void => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, measure.active(streamId), x, channels[0]) });
</script>

<figure class="plot">
  <figcaption>
    {label}
    <span class="controls">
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
      <button aria-pressed={showProvenance} title="Show the full provenance of the shown frame" onclick={() => (showProvenance = !showProvenance)}>Provenance</button>
    </span>
  </figcaption>
  <div class="part">
    {#if unit !== null}
      <TracePlot
        {session}
        {unit}
        {scheme}
        {stale}
        streamId={stream.id}
        label={label}
        markers={measure.of(streamId).markers}
        activeId={measure.active(streamId)}
        frameXUnit="s"
        onDown={(id) => measure.pick(streamId, id)}
        onMove={(id, x) => void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) })}
        onUp={(id, x, dragged) => {
          if (!dragged && x !== null && id === "") {
            place(x);
          }
        }}
        onKey={(action) => {
          if (action.type === "markers") {
            void measure.update(streamId, { markers: action.markers });
          }
        }}
        onRange={setRange}
        onFit={fit}
        onAutoRange={() => onSettings({ autoscale: true, ranges: {} })}
        onResetRange={() => setRange(null)}
        onMenu={(event, x, hit, resetZoom, openRange) =>
          void menu?.open(event, {
            x,
            hit,
            frame,
            markable: true,
            channel: channels[0],
            autoscale: { on: autoscale, toggle: toggleAutoscale },
            axes: [
              { label: "Set Y range…", run: openRange },
              { label: "Fit Y once", run: fit },
              { label: "Reset Y range", run: () => setRange(null) },
            ],
            resetZoom,
          })}
      />
    {/if}
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <TraceReadout {frame} schema={session.schema as SchemaJson} deviceName={session.deviceName} memories={[]} />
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
  }
  .controls {
    float: right;
    display: flex;
    gap: 0.5rem;
    align-items: center;
    font-size: 0.85em;
  }
  .autoscale {
    display: flex;
    gap: 0.2rem;
    align-items: center;
  }
  button {
    padding: 0.05rem 0.4rem;
    font-size: 0.9em;
  }
  button[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
