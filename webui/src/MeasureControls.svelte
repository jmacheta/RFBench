<script lang="ts">
  import { formatQuantity, parseQuantity } from "./lib/format";
  import { addMarker, deleteMarker, mayWrite, measureOfFrame, memory_slots, setMarkerTrace, setReference, setTrack, trace_modes, windowCentre, writableParameter, type MarkerKind, type MarkerSetting, type MeasureHeader, type TraceMode } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Measure key's fields on a device card (doc/webui.md#layer-2): the layer-2 trace mode and the markers of one trace
  // stream. A watcher sets its own; no control is needed, except the Marker → Center and Reference level writes.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const streams = $derived((session.schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  let chosen = $state("");
  const stream = $derived(streams.some((candidate) => candidate.id === chosen) ? chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const active = $derived(measure.active(stream));
  let db = $state("3");
  let at = $state("");
  let atError = $state("");
  let writeError = $state("");

  // The newest frame of the chosen stream, so Marker → Center and Reference level can write the active marker's readout.
  let header = $state<MeasureHeader | null>(null);
  let frameXUnit = $state(""); // the shown frame's x unit: Center writes a frequency, so it shows only on a Hz axis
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
    });
  });
  const activeReadout = $derived(header?.markers.find((marker) => marker.id === active) ?? null);

  const centerParameter = $derived(writableParameter(session.schema ?? null, "spectrum.center"));
  const refLevelParameter = $derived(writableParameter(session.schema ?? null, "spectrum.ref_level"));

  /** Writes the active marker's x to the centre, or its level to the reference level; a refusal is shown. */
  async function writeTo(parameter: SchemaParameter | undefined, value: number | undefined): Promise<void> {
    if (value === undefined || !mayWrite(parameter, session.hasControl)) {
      return;
    }
    writeError = "";
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, value]] });
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  /**
   * A marker's rule as text: `peak`, `next peak of M1`, `3 dB down of M1`, `at 100 MHz`; `, fixed` when it does not track.
   *
   * @param marker the marker
   *
   * @return the text
   */
  function ruleText(marker: MarkerSetting): string {
    const fixed = marker.track === false ? ", fixed" : "";
    switch (marker.kind) {
      case "peak":
        return `peak${fixed}`;
      case "min":
        return `min${fixed}`;
      case "next_peak":
        return `next peak of ${marker.of}${fixed}`;
      case "peak_left":
        return `peak left of ${marker.of}${fixed}`;
      case "peak_right":
        return `peak right of ${marker.of}${fixed}`;
      case "ndb":
        return `${marker.db} dB down of ${marker.of}`;
      case "x":
        return `at ${formatQuantity(marker.x ?? 0, "Hz", 6)}`;
      case "noise":
        return `noise at ${formatQuantity(marker.x ?? 0, "Hz", 6)}`;
    }
  }

  /**
   * Adds a marker of a kind, relative to the active marker; the new marker becomes the active one.
   *
   * @param kind the kind
   * @param value the x or the dB
   */
  function add(kind: MarkerKind, value?: number): void {
    const markers = addMarker(settings.markers, kind, value, active);
    measure.pick(stream, "");
    void measure.update(stream, { markers });
  }

  /** Adds a delta marker: the next peak of the active marker, as a delta to it. */
  function addDelta(): void {
    const of = active;
    const markers = addMarker(settings.markers, "next_peak", undefined, of).map((marker, index) => (index === settings.markers.length ? { ...marker, reference: of } : marker));
    measure.pick(stream, "");
    void measure.update(stream, { markers });
  }

  /**
   * Sets the peak excursion of next peak.
   *
   * @param text the field's text
   */
  function setExcursion(text: string): void {
    const parsed = Number.parseFloat(text);
    void measure.update(stream, { excursion: Number.isFinite(parsed) && parsed >= 0 ? parsed : 6 });
  }

  /** Adds an N dB down marker with the dB field's value. */
  function addNdb(): void {
    const parsed = Number.parseFloat(db);
    add("ndb", Number.isFinite(parsed) && parsed > 0 ? parsed : 3);
  }

  /** Adds an `x` marker at the frequency field's value. */
  function addAt(): void {
    const parsed = parseQuantity(at, "Hz");
    if (!parsed.ok) {
      atError = parsed.reason;
      return;
    }
    atError = "";
    add("x", parsed.value);
  }

  /** Adds a noise marker at the window's centre, fixed there for the user to drag onto the noise. */
  function addNoise(): void {
    const markers = addMarker(settings.markers, "noise", windowCentre(session.schema ?? { parameters: [] }, session.values));
    measure.pick(stream, "");
    void measure.update(stream, { markers });
  }
</script>

<div class="measure" role="group" aria-label="Measure">
  {#if streams.length > 1}
    <label>Stream
      <select bind:value={chosen} aria-label="Measure stream">
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  <div class="row">
    <label>Trace
      <select aria-label="Layer-2 trace mode" value={settings.trace_mode} onchange={(event) => measure.update(stream, { trace_mode: event.currentTarget.value as TraceMode })}>
        {#each trace_modes as mode (mode.id)}
          <option value={mode.id}>{mode.label}</option>
        {/each}
      </select>
    </label>
    {#if settings.trace_mode === "average"}
      <label>Count
        <input
          class="count"
          type="number"
          min="2"
          max="10000"
          aria-label="Average count"
          value={settings.average_count}
          onchange={(event) => measure.update(stream, { average_count: Math.round(Number(event.currentTarget.value)) })}
        />
      </label>
    {/if}
    <button onclick={() => measure.reset(stream)} disabled={settings.trace_mode === "clear_write"}>Reset</button>
  </div>
  <div class="row" role="group" aria-label="Marker">
    <span class="menu-label">Marker →</span>
    {#if centerParameter !== undefined && frameXUnit === "Hz"}
      <button onclick={() => writeTo(centerParameter, activeReadout?.x)} disabled={!session.hasControl || activeReadout?.x === undefined} title="Write the marker's frequency to the centre">Center</button>
    {/if}
    {#if refLevelParameter !== undefined && typeof activeReadout?.y === "number"}
      <button
        onclick={() => writeTo(refLevelParameter, typeof activeReadout?.y === "number" ? activeReadout.y : undefined)}
        disabled={!session.hasControl}
        title="Write the marker's level to the reference level">Reference level</button
      >
    {/if}
    <button onclick={() => add("peak")}>Peak</button>
    <button onclick={() => add("next_peak")} disabled={active === ""}>Next peak</button>
    <button onclick={() => add("peak_left")} disabled={active === ""}>Peak left</button>
    <button onclick={() => add("peak_right")} disabled={active === ""}>Peak right</button>
    <button onclick={() => add("min")}>Min</button>
  </div>
  <div class="row">
    <button onclick={addDelta} disabled={active === ""}>Delta</button>
    <button onclick={addNdb} disabled={active === ""}>N dB down</button>
    <button onclick={addNoise}>Noise</button>
    <input class="db" aria-label="N dB" bind:value={db} />
    <span>dB</span>
  </div>
  <div class="row">
    <label>Excursion
      <input class="db" aria-label="Peak excursion" value={settings.excursion} onchange={(event) => setExcursion(event.currentTarget.value)} />
    </label>
    <span>dB</span>
  </div>
  <div class="row" role="group" aria-label="Memory">
    {#each memory_slots as slot (slot)}
      <span class="slot">
        <span class="slot-name">{slot}</span>
        <button aria-label="Store {slot}" onclick={() => measure.store(stream, slot)}>Store</button>
        <button aria-label="Clear {slot}" onclick={() => measure.clear(stream, slot)} disabled={measure.fileOf(stream, slot) === undefined}>Clear</button>
        <label class="show">
          <input type="checkbox" aria-label="Show {slot}" checked={measure.shownSlots(stream).includes(slot)} onchange={() => measure.toggleShow(stream, slot)} />show
        </label>
        <button aria-label="Save {slot}" onclick={() => measure.save(stream, slot)} disabled={measure.fileOf(stream, slot) === undefined}>Save</button>
        <label class="load">
          Load
          <input
            type="file"
            aria-label="Load {slot}"
            onchange={(event) => {
              const file = event.currentTarget.files?.[0];
              event.currentTarget.value = "";
              if (file !== undefined) {
                void measure.load(stream, slot, file);
              }
            }}
          />
        </label>
      </span>
    {/each}
    <label>
      Math
      <select
        aria-label="Trace math"
        value={settings.memory_math ?? ""}
        onchange={(event) => measure.update(stream, { memory_math: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
      >
        <option value="">none</option>
        {#each memory_slots as slot (slot)}
          <option value={slot}>{slot}</option>
        {/each}
      </select>
    </label>
  </div>
  {#if header?.memory_math != null && header.memory_math.reason !== ""}
    <p class="message">{header.memory_math.reason}</p>
  {/if}
  <div class="row">
    <input class="at" aria-label="Marker frequency" placeholder="frequency" bind:value={at} onkeydown={(event) => event.key === "Enter" && addAt()} />
    <button onclick={addAt}>Add at</button>
    {#if atError !== ""}
      <span class="message">{atError}</span>
    {/if}
  </div>
  {#if settings.markers.length > 0}
    <ul class="markers" aria-label="Markers">
      {#each settings.markers as marker, index (marker.id)}
        <li class:active={marker.id === active}>
          <button class="name" aria-label="Activate {marker.id}" aria-pressed={marker.id === active} onclick={() => measure.pick(stream, marker.id)}>{marker.id}</button>
          <span class="rule">{ruleText(marker)}</span>
          <span class="tools">
            {#if marker.kind === "peak" || marker.kind === "min" || marker.kind === "next_peak" || marker.kind === "peak_left" || marker.kind === "peak_right"}
              <label class="track">
                <input
                  type="checkbox"
                  aria-label="Track {marker.id}"
                  checked={marker.track !== false}
                  onchange={(event) => measure.update(stream, { markers: setTrack(settings.markers, marker.id, event.currentTarget.checked) })}
                />track
              </label>
            {/if}
            <select
              aria-label="Delta of {marker.id}"
              value={marker.reference ?? ""}
              onchange={(event) => measure.update(stream, { markers: setReference(settings.markers, marker.id, event.currentTarget.value) })}
            >
              <option value="">no Δ</option>
              {#each settings.markers.slice(0, index) as earlier (earlier.id)}
                <option value={earlier.id}>Δ {earlier.id}</option>
              {/each}
            </select>
            <select
              aria-label="Trace of {marker.id}"
              value={marker.trace ?? ""}
              onchange={(event) => measure.update(stream, { markers: setMarkerTrace(settings.markers, marker.id, event.currentTarget.value) })}
            >
              <option value="">live</option>
              {#each memory_slots as slot (slot)}
                <option value={slot}>{slot}</option>
              {/each}
            </select>
            <button aria-label="Delete {marker.id}" onclick={() => measure.update(stream, { markers: deleteMarker(settings.markers, marker.id) })}>×</button>
          </span>
        </li>
      {/each}
    </ul>
  {/if}
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
  {#if writeError !== ""}
    <p role="alert">{writeError}</p>
  {/if}
</div>

<style>
  .measure {
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    font-size: 0.85em;
  }
  .row {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.3rem;
  }
  .count {
    width: 5em;
  }
  .db {
    width: 3em;
  }
  .at {
    width: 8em;
  }
  .message {
    color: #d13c1e;
  }
  .menu-label {
    color: var(--text-dim);
    white-space: nowrap;
  }
  .markers {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 0.15rem;
  }
  .markers li {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.35rem;
  }
  .rule {
    flex: 1;
    white-space: nowrap;
    color: var(--text-dim);
  }
  .name {
    font-weight: bold;
    min-width: 2.5em;
  }
  .active .name {
    outline: 2px solid var(--accent);
  }
  .tools {
    display: flex;
    align-items: center;
    gap: 0.35rem;
    margin-left: auto;
  }
  .track {
    display: flex;
    align-items: center;
    gap: 0.15rem;
  }
  .slot {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    white-space: nowrap;
  }
  .slot-name {
    font-weight: bold;
  }
  .show {
    display: flex;
    align-items: center;
    gap: 0.15rem;
  }
  .load {
    display: flex;
    align-items: center;
    gap: 0.2rem;
  }
  .load input {
    max-width: 8em;
    font-size: 0.8em;
  }
</style>
