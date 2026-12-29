<script lang="ts">
  import { frameStep } from "./lib/plot";
  import {
    cornerRows,
    deleteMarker,
    markerKindLabel,
    marker_kinds,
    markerSummary,
    measureOfFrame,
    nextMarkerId,
    setReference,
    setTrack,
    windowCentre,
    type MarkerKind,
    type MarkerSetting,
    type MeasureHeader,
  } from "./lib/measure";
  import { deltaMarker } from "./lib/menu";
  import { markerTraceNo, memoryName, setMarkerTrace, traceName } from "./lib/traces";
  import { numberText, formatParts, formatSI, parseQuantity } from "./lib/format";
  import { applies, dataKind } from "./lib/data_kind";
  import { measureOf } from "./lib/measure.svelte";
  import { markerActions as actionsOf, markerArguments, traceStreams, writableParameter } from "./lib/rendered";
  import { actionModel, type JsonValue, type SchemaAction, type SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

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

  let header = $state<MeasureHeader | null>(null);
  let frameXUnit = $state("");
  let levelUnit = $state("");
  let xStep = $state(0); // the distance of two points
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
      levelUnit = frame.channels[0]?.unit ?? "";
      xStep = frameStep(frame);
    });
  });
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), frameXUnit));
  const markerActions = $derived(applies.marker_actions.includes(kind) ? actionsOf(schema) : []);
  const lineText = $derived(measure.displayLines[stream] === undefined ? "" : numberText(measure.displayLines[stream]));
  const rows = $derived(cornerRows(header?.markers ?? [], frameXUnit || "Hz", active, xStep));
  const readOf = $derived(new Map(rows.filter((row) => row.found).map((row) => [row.id, row])));
  const activeReadout = $derived(header?.markers.find((marker) => marker.id === active) ?? null);
  const centerParameter = $derived(writableParameter(schema, "spectrum.center", session.values));
  const refLevelParameter = $derived(writableParameter(schema, "spectrum.ref_level", session.values));
  let writeError = $state("");
  let positionError = $state("");

  function positionParts(x: number, unit: string): { mantissa: string; unit: string } {
    return unit === "Hz" || unit === "s" ? formatSI(x, unit) : formatParts(x, unit);
  }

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

  function tracks(marker: MarkerSetting): boolean {
    return marker.kind === "peak" || marker.kind === "min" || marker.kind === "next_peak" || marker.kind === "peak_left" || marker.kind === "peak_right";
  }

  /** Its own x until it is found. */
  function readoutX(marker: MarkerSetting): number | undefined {
    const readout = header?.markers.find((candidate) => candidate.id === marker.id);
    if (readout !== undefined && readout.found && readout.x !== undefined) {
      return readout.x;
    }
    return marker.x;
  }

  function patchMarker(id: string, patch: Partial<MarkerSetting>): void {
    const markers = settings.markers.map((marker) => (marker.id === id ? { ...marker, ...patch } : marker));
    void measure.update(stream, { markers });
  }

  /** dB */
  function setExcursion(text: string): void {
    const parsed = Number.parseFloat(text.replace(",", "."));
    if (Number.isFinite(parsed) && parsed >= 0) {
      void measure.update(stream, { excursion: parsed });
    }
  }

  /** Empty removes it; a text that is no level goes back. */
  function setDisplayLine(field: HTMLInputElement): void {
    const parsed = parseQuantity(field.value, levelUnit);
    if (field.value.trim() === "") {
      measure.setDisplayLine(stream, null);
    } else if (parsed.ok) {
      measure.setDisplayLine(stream, parsed.value);
    }
    field.value = lineText;
  }

  const places = $derived([
    ...settings.traces.map((trace) => ({ value: String(trace.id), label: traceName(trace, channels) })),
    ...measure.memoriesOf(stream).map(({ trace, slot }) => ({ value: `${trace}M${slot}`, label: memoryName(trace, slot, settings.traces, channels, measure.memoriesOf(stream)) })),
  ]);
  const placeOf = (marker: MarkerSetting): string => `${markerTraceNo(marker, channels)}${marker.memory === undefined ? "" : `M${marker.memory}`}`;

  function placeText(marker: MarkerSetting): string {
    return places.length < 2 ? "" : (places.find((place) => place.value === placeOf(marker))?.label ?? "");
  }

  /** The server places it at the next free peak. */
  function add(): void {
    const markers = settings.markers;
    const held = markers.find((marker) => marker.id === active);
    const added: MarkerSetting = { id: nextMarkerId(markers), kind: "peak" };
    if (held !== undefined) {
      added.trace_no = markerTraceNo(held, channels);
      added.memory = held.memory;
    }
    void measure.update(stream, { markers: [...markers, added] });
  }

  /** A fixed marker takes the x it reads; a relative one the marker before it as its search base. */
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

  async function runMarkerAction(action: SchemaAction, marker: MarkerSetting): Promise<void> {
    const arguments_ = markerArguments(action, readoutX(marker) ?? windowCentre(schema ?? { parameters: [] }, session.values) ?? 0, marker.db ?? 3);
    await session.runAction(actionModel(action), arguments_);
  }
</script>

<div class="markers" role="group" aria-label="Markers">
  <div class="bar">
    <button aria-label="Add marker" onclick={add}>+ Add marker</button>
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
        title="Center on the active marker"
        disabled={activeReadout?.x === undefined}
        onclick={() => void writeTo(centerParameter, activeReadout?.x)}
      >
        → Center
      </button>
    {/if}
    {#if refLevelParameter !== undefined && typeof activeReadout?.y === "number"}
      <button
        aria-label="Write the marker to the reference level"
        title="Reference level = active marker"
        onclick={() => void writeTo(refLevelParameter, typeof activeReadout?.y === "number" ? activeReadout.y - (session.levelOffset ?? 0) - (header?.level_offset ?? 0) : undefined)}
      >
        → Ref level
      </button>
    {/if}
  </div>
  {#if applies.display_line.includes(kind)}
    <div class="bar">
      <label class="exc">
        Display line
        <input class="box" type="text" inputmode="decimal" aria-label="Display line" placeholder="off" value={lineText} onchange={(event) => setDisplayLine(event.currentTarget)} />
        {levelUnit}
      </label>
      {#if centerParameter !== undefined && kind === "spectrum" && frameXUnit === "Hz"}
        <label class="exc track" title="The center follows the active marker">
          Signal track
          <input type="checkbox" class="switch" aria-label="Signal track" checked={measure.tracked === stream} onchange={(event) => measure.track(event.currentTarget.checked ? stream : "")} />
        </label>
      {/if}
    </div>
  {/if}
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
          <span class="st" title={markerSummary(marker, placeText(marker))}>{markerSummary(marker, placeText(marker))}</span>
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
          <button class="trash" aria-label={`Delete ${marker.id}`} title={`Delete ${marker.id}`} onclick={() => void measure.update(stream, { markers: deleteMarker(settings.markers, marker.id) })}></button>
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
              value={placeOf(marker)}
              onchange={(event) => {
                const place = event.currentTarget.value;
                void measure.update(stream, { markers: setMarkerTrace(settings.markers, marker.id, Number.parseInt(place, 10), Number(place.split("M")[1] ?? 0)) });
              }}
            >
              {#each places as place (place.value)}
                <option value={place.value}>{place.label}</option>
              {/each}
              {#if !places.some((place) => place.value === placeOf(marker))}
                <option value={placeOf(marker)}>none</option>
              {/if}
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
  /* The values wrap under the name rather than clip beside the buttons. */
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
    font-size: var(--t-s);
  }
  .exc {
    display: flex;
    align-items: center;
    gap: 0.25rem;
    color: var(--text-dim);
  }
  .track {
    margin-left: auto;
  }
  .exc .box {
    width: 4rem;
    text-align: right;
  }
</style>
