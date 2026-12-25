<script lang="ts">
  import { frameStep } from "./lib/plot";
  import {
    cornerRows,
    deleteMarker,
    markerKindLabel,
    marker_kinds,
    markerPlace,
    markerSummary,
    measureOfFrame,
    memory_slots,
    nextMarkerId,
    setMarkerTrace,
    setMarkerTraceNo,
    setReference,
    setTrack,
    trace_ids,
    windowCentre,
    writableParameter,
    type MarkerKind,
    type MarkerSetting,
    type MeasureHeader,
  } from "./lib/measure";
  import { deltaMarker } from "./lib/menu";
  import { numberText, formatParts, formatSI, parseQuantity } from "./lib/format";
  import { applies, dataKind } from "./lib/data_kind";
  import { measureOf } from "./lib/measure.svelte";
  import { markerActions as actionsOf, markerArguments, traceStreams } from "./lib/rendered";
  import { channelLabel } from "./lib/views";
  import { actionModel, type JsonValue, type SchemaAction, type SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Markers chip of a device card: "+ Add marker" with the chain rule the server applies, "Clear all", one
  // collapsible section per marker, and the schema's marker actions (the FSH's frequency counter, noise marker and N dB
  // down) inside their marker's section.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const current = $derived(streams.find((candidate) => candidate.id === stream));
  const channels = $derived(current?.channels ?? []);
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const active = $derived(measure.active(stream));
  let openSects = $state<Record<string, boolean>>({});

  // The newest frame of the chosen stream, for the actions' frequency, the kind changes' x and the marker writes.
  let header = $state<MeasureHeader | null>(null);
  let frameXUnit = $state("");
  let xStep = $state(0); // the distance of two points: what a marker's x resolves
  $effect(() => {
    const current = stream;
    if (current === "") {
      header = null;
      frameXUnit = "";
      return;
    }
    return session.onFrame(current, (frame) => {
      header = measureOfFrame(frame);
      frameXUnit = frame.header.x.unit ?? "";
      xStep = frameStep(frame);
    });
  });
  // What the stream delivers decides the marker kinds and functions (lib/data_kind.ts).
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), frameXUnit));
  // The marker actions of the schema's `markers` group, run with the marker's position.
  const markerActions = $derived(applies.marker_actions.includes(kind) ? actionsOf(schema) : []);
  const rows = $derived(cornerRows(header?.markers ?? [], frameXUnit || "Hz", active, xStep));
  const readOf = $derived(new Map(rows.filter((row) => row.found).map((row) => [row.id, row])));
  const activeReadout = $derived(header?.markers.find((marker) => marker.id === active) ?? null);
  const centerParameter = $derived(writableParameter(schema, "spectrum.center"));
  const refLevelParameter = $derived(writableParameter(schema, "spectrum.ref_level"));
  let writeError = $state("");
  let positionError = $state("");

  /** A marker position's box and unit column, as the schema fields show an x. */
  function positionParts(x: number, unit: string): { mantissa: string; unit: string } {
    return unit === "Hz" || unit === "s" ? formatSI(x, unit) : formatParts(x, unit);
  }

  /** Writes the active marker's x to the centre, or its level to the reference level; a refusal is shown. */
  async function writeTo(parameter: SchemaParameter | undefined, value: number | undefined): Promise<void> {
    if (value === undefined || parameter === undefined) {
      return;
    }
    writeError = "";
    try {
      await session.write(parameter.id, value);
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  const offered = $derived(marker_kinds.filter((entry) => entry !== "noise" || applies.noise_marker.includes(kind)));

  /** The searching kinds: the ones a track switch applies to. */
  function tracks(marker: MarkerSetting): boolean {
    return marker.kind === "peak" || marker.kind === "min" || marker.kind === "next_peak" || marker.kind === "peak_left" || marker.kind === "peak_right";
  }

  /** The x a marker reads on the newest frame: its readout's x when found, else its own x. */
  function readoutX(marker: MarkerSetting): number | undefined {
    const readout = header?.markers.find((candidate) => candidate.id === marker.id);
    if (readout !== undefined && readout.found && readout.x !== undefined) {
      return readout.x;
    }
    return marker.x;
  }

  /** Replaces one marker in the list and sends the settings. */
  function patchMarker(id: string, patch: Partial<MarkerSetting>): void {
    const markers = settings.markers.map((marker) => (marker.id === id ? { ...marker, ...patch } : marker));
    void measure.update(stream, { markers });
  }

  /** Sets the peak excursion of the peak searches, dB; a text that is no number of at least 0 keeps the current one. */
  function setExcursion(text: string): void {
    const parsed = Number.parseFloat(text.replace(",", "."));
    if (Number.isFinite(parsed) && parsed >= 0) {
      void measure.update(stream, { excursion: parsed });
    }
  }

  /** Adds a marker of the chain: the server places it at the next free peak of the trace. */
  function add(): void {
    const markers = settings.markers;
    const held = markers.find((marker) => marker.id === active);
    const added: MarkerSetting = { id: nextMarkerId(markers), kind: "peak" };
    if (held !== undefined) {
      added.trace_no = held.trace_no ?? 1;
      if (held.trace !== undefined) {
        added.trace = held.trace;
      }
    }
    void measure.update(stream, { markers: [...markers, added] });
  }

  /**
   * Sets a marker's kind from its section: an `x` or `noise` marker takes the x it reads, or the window's centre, and a
   * relative kind without an `of` takes the marker before it as its search base.
   *
   * @param marker the marker
   * @param kind the new kind
   */
  function setKind(marker: MarkerSetting, kind: MarkerKind): void {
    const patch: Partial<MarkerSetting> = { kind };
    if (kind === "x" || kind === "noise") {
      patch.x = readoutX(marker) ?? windowCentre(schema ?? { parameters: [] }, session.values);
    }
    const relative = kind === "next_peak" || kind === "peak_left" || kind === "peak_right" || kind === "ndb";
    const index = settings.markers.findIndex((candidate) => candidate.id === marker.id);
    if (relative && marker.of === undefined && index > 0) {
      patch.of = settings.markers[index - 1].id;
    }
    patchMarker(marker.id, patch);
  }

  /** Runs one of the schema's marker actions with the marker's position; the N dB down action takes its distance. */
  async function runMarkerAction(action: SchemaAction, marker: MarkerSetting): Promise<void> {
    const arguments_ = markerArguments(action, readoutX(marker) ?? windowCentre(schema ?? { parameters: [] }, session.values) ?? 0, marker.db ?? 3);
    await session.runAction(actionModel(action), arguments_);
  }
</script>

<div class="markers" role="group" aria-label="Markers">
  {#if streams.length > 1}
    <label>Stream
      <select value={stream} aria-label="Markers stream" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  <div class="bar">
    <button aria-label="Add marker" title="Adds a marker at the next free peak of the trace" onclick={add}>+ Add marker</button>
    <button aria-label="Clear all markers" title="Removes every marker of the stream" disabled={settings.markers.length === 0} onclick={() => void measure.update(stream, { markers: [] })}>
      Clear all
    </button>
    <label class="exc">
      Excursion
      <input
        class="box"
        type="text"
        inputmode="decimal"
        aria-label="Peak excursion"
        value={numberText(settings.excursion)}
        onchange={(event) => setExcursion(event.currentTarget.value)}
      />
      dB
    </label>
    {#if centerParameter !== undefined && frameXUnit === "Hz"}
      <button
        aria-label="Write the marker to the centre"
        title="Write the active marker's frequency to the centre"
        disabled={activeReadout?.x === undefined}
        onclick={() => void writeTo(centerParameter, activeReadout?.x)}
      >
        → Center
      </button>
    {/if}
    {#if refLevelParameter !== undefined && typeof activeReadout?.y === "number"}
      <button
        aria-label="Write the marker to the reference level"
        title="Write the active marker's level to the reference level"
        onclick={() => void writeTo(refLevelParameter, typeof activeReadout?.y === "number" ? activeReadout.y - (session.levelOffset ?? 0) : undefined)}
      >
        → Ref level
      </button>
    {/if}
  </div>
  {#each settings.markers as marker (marker.id)}
    {@const open = openSects[marker.id] === true}
    <div class="sect" data-marker={marker.id}>
      <div class="shead">
        <button
          class="shexpand"
          aria-expanded={open}
          onclick={() => {
            measure.pick(stream, marker.id);
            openSects[marker.id] = !open;
          }}
        >
          <span class="chevron" aria-hidden="true">{open ? "▾" : "▸"}</span>
          <span class="nm">{marker.id}</span>
          {#if marker.enabled !== false && readOf.has(marker.id)}
            {@const channel = header?.markers.find((candidate) => candidate.id === marker.id)?.channel ?? ""}
            {#if /^s\d\d$/.test(channel)}
              <span class="at">{channel.toUpperCase()}</span>
            {/if}
          {/if}
          <span class="st" title={markerSummary(marker)}>{markerSummary(marker)}</span>
          {#if marker.enabled !== false && readOf.get(marker.id) !== undefined}
            {@const read = readOf.get(marker.id)!}
            <span class="at">{read.x} {read.xu}</span>
            <span class="at">{read.y} {read.yu}</span>
          {/if}
        </button>
        <span class="sp">
          <button class="delta" aria-label={`Add a delta marker to ${marker.id}`} title={`Add a delta marker to ${marker.id}`} onclick={() => void measure.update(stream, { markers: deltaMarker(settings.markers, marker.id) })}>Δ</button>
          <input
            type="checkbox"
            class="switch"
            aria-label={`Marker ${marker.id} on`}
            checked={marker.enabled !== false}
            onchange={(event) => patchMarker(marker.id, { enabled: event.currentTarget.checked })}
          />
          <button class="trash" aria-label={`Delete ${marker.id}`} title={`Delete ${marker.id}`} onclick={() => void measure.update(stream, { markers: deleteMarker(settings.markers, marker.id) })}>
            🗑
          </button>
        </span>
      </div>
      {#if open}
        <div class="sbody">
          <div class="pgrid">
            <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-kind`}>Kind</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-marker-${marker.id}-kind`}
              aria-label={`Kind of ${marker.id}`}
              value={marker.kind}
              onchange={(event) => setKind(marker, event.currentTarget.value as MarkerKind)}
            >
              {#each offered as entry (entry)}
                <option value={entry}>{markerKindLabel(entry)}</option>
              {/each}
            </select>
            <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-trace`}>Trace</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-marker-${marker.id}-trace`}
              aria-label={`Trace of ${marker.id}`}
              value={markerPlace(marker)}
              onchange={(event) => {
                const place = event.currentTarget.value;
                void measure.update(stream, {
                  markers: place.startsWith("MEM") ? setMarkerTrace(settings.markers, marker.id, place) : setMarkerTraceNo(settings.markers, marker.id, Number.parseInt(place.slice(1), 10)),
                });
              }}
            >
              {#each trace_ids as id (`T${id}`)}
                <option value={`T${id}`}>{`T${id}`}</option>
              {/each}
              {#each memory_slots as slot (slot)}
                <option value={slot}>{slot}</option>
              {/each}
            </select>
            {#if marker.kind === "x" || marker.kind === "noise"}
              {@const unit = frameXUnit || "Hz"}
              {@const at = marker.x === undefined ? { mantissa: "", unit } : positionParts(marker.x, unit)}
              <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-x`}>Position</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-marker-${marker.id}-x`}
                aria-label={`Position of ${marker.id}`}
                value={at.mantissa}
                onchange={(event) => {
                  const parsed = parseQuantity(event.currentTarget.value, unit, at.unit);
                  positionError = parsed.ok ? "" : parsed.reason;
                  if (parsed.ok) {
                    patchMarker(marker.id, { x: parsed.value });
                  }
                }}
              />
              <span class="unitcol">{at.unit}</span>
            {/if}
            {#if channels.length > 1}
              <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-channel`}>Channel</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-marker-${marker.id}-channel`}
                aria-label={`Channel of ${marker.id}`}
                value={marker.channel ?? ""}
                onchange={(event) => patchMarker(marker.id, { channel: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
              >
                <option value="">The trace's</option>
                {#each channels as channel (channel)}
                  <option value={channel}>{channelLabel(current, channel)}</option>
                {/each}
              </select>
            {/if}
            {#if marker.kind === "next_peak" || marker.kind === "peak_left" || marker.kind === "peak_right" || marker.kind === "ndb"}
              <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-of`}>Searches from</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-marker-${marker.id}-of`}
                aria-label={`Search base of ${marker.id}`}
                value={marker.of ?? ""}
                onchange={(event) => patchMarker(marker.id, { of: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
              >
                <option value="">none</option>
                {#each settings.markers.filter((candidate) => candidate.id !== marker.id) as other (other.id)}
                  <option value={other.id}>{other.id}</option>
                {/each}
              </select>
            {/if}
            <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-ref`}>Delta reference</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-marker-${marker.id}-ref`}
              aria-label={`Delta reference of ${marker.id}`}
              value={marker.reference ?? ""}
              onchange={(event) => void measure.update(stream, { markers: setReference(settings.markers, marker.id, event.currentTarget.value) })}
            >
              <option value="">none</option>
              {#each settings.markers.slice(0, settings.markers.findIndex((candidate) => candidate.id === marker.id)) as earlier (earlier.id)}
                <option value={earlier.id}>Δ {earlier.id}</option>
              {/each}
            </select>
            {#if tracks(marker)}
              <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-track`}>Track</label></div>
              <input
                type="checkbox"
                class="switch"
                id={`${session.deviceId}-marker-${marker.id}-track`}
                aria-label={`Track ${marker.id}`}
                checked={marker.track !== false}
                onchange={(event) => void measure.update(stream, { markers: setTrack(settings.markers, marker.id, event.currentTarget.checked) })}
              />
              <span class="unitcol"></span>
            {/if}
            {#if marker.kind === "ndb"}
              <div class="lab"><label for={`${session.deviceId}-marker-${marker.id}-db`}>Distance</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-marker-${marker.id}-db`}
                aria-label={`Distance of ${marker.id}`}
                value={numberText(marker.db ?? 3)}
                onchange={(event) => {
                  const parsed = parseQuantity(event.currentTarget.value, "dB");
                  if (parsed.ok) {
                    patchMarker(marker.id, { db: parsed.value });
                  }
                  }}
              />
              <span class="unitcol">dB</span>
            {/if}
          </div>
          <div class="bar">
            <button aria-label={`Set ${marker.id} to peak`} onclick={() => patchMarker(marker.id, { kind: "peak", track: true })}>Set to peak</button>
            <button
              aria-label={`Set ${marker.id} to next peak`}
              disabled={settings.markers.findIndex((candidate) => candidate.id === marker.id) === 0}
              onclick={() => {
                const index = settings.markers.findIndex((candidate) => candidate.id === marker.id);
                const of = settings.markers[index - 1]?.id;
                patchMarker(marker.id, { kind: "next_peak", track: true, ...(of === undefined ? {} : { of }) });
              }}
            >
              Set to next peak
            </button>
            <button aria-label={`Set ${marker.id} to minimum`} onclick={() => patchMarker(marker.id, { kind: "min", track: true })}>Set to minimum</button>
          </div>
          {#if markerActions.length > 0}
            <div class="bar">
              {#each markerActions as action (action.id)}
                <button
                  aria-label={action.label ?? action.id}
                  title={action.description ?? ""}
                  onclick={() => void runMarkerAction(action, marker)}
                >
                  {action.label ?? action.id}
                </button>
              {/each}
            </div>
          {/if}
        </div>
      {/if}
    </div>
  {/each}
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
  {#if positionError !== ""}
    <p role="alert">{positionError}</p>
  {/if}
  {#if writeError !== ""}
    <p role="alert">{writeError}</p>
  {/if}
</div>

<style>
  .markers {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
  }
  /* The values wrap under the name rather than clip beside the row's buttons. */
  .shexpand {
    flex-wrap: wrap;
  }
  .chevron {
    color: var(--text-dim);
  }
  .delta {
    padding: 0 0.4rem;
  }
  .at {
    flex: none;
    font-family: var(--font-readout);
    font-size: var(--t-s);
  }
  .exc {
    display: flex;
    align-items: center;
    gap: 0.25rem;
    color: var(--text-dim);
  }
  .exc .box {
    width: 4rem;
    text-align: right;
    font-family: var(--font-readout);
  }
</style>
