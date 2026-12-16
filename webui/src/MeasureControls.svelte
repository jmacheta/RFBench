<script lang="ts">
  import { formatQuantity, parseQuantity } from "./lib/format";
  import { measurements, measureOfFrame, type MeasurementReadout, type MeasureHeader } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Measure chip of a device card (doc/webui.md#layer-2): the measurements layer 2 computes as a select plus
  // their settings, and the newest frame's result of the chosen one. Nothing mock: a measurement the server does not
  // compute is not listed.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  // The unit of the measurement's edges: the schema's start parameter's unit, Hz when it carries none.
  const edgeUnit = $derived((schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");
  let fieldError = $state("");

  // The newest frame of the chosen stream, for the measurement's result.
  let header = $state<MeasureHeader | null>(null);
  $effect(() => {
    const current = stream;
    if (current === "") {
      header = null;
      return;
    }
    return session.onFrame(current, (frame) => {
      header = measureOfFrame(frame);
    });
  });
  const result = $derived<MeasurementReadout | null>(header?.measurement ?? null);
  const chosen = $derived(measurements.find((descriptor) => descriptor.id === settings.measurement?.id) ?? null);

  /** The edges' defaults: the schema's current window when the settings carry none. */
  function edge(id: "start" | "stop"): number {
    const held = settings.measurement?.[id];
    if (typeof held === "number") {
      return held;
    }
    const parameter = (schema?.parameters ?? []).find((candidate) => candidate.tag === (id === "start" ? "spectrum.start" : "spectrum.stop"));
    const value = parameter === undefined ? undefined : session.values[parameter.id];
    return typeof value === "number" ? value : 0;
  }

  /** Picks the measurement of the select; none clears it. */
  function pick(id: string): void {
    fieldError = "";
    if (id === "") {
      void measure.update(stream, { measurement: undefined });
      return;
    }
    void measure.update(stream, { measurement: { id, start: edge("start"), stop: edge("stop") } });
  }

  /** Commits one edge field: an SI-prefixed text, sent on Enter. */
  function commitEdge(id: "start" | "stop", text: string): void {
    const parsed = parseQuantity(text, edgeUnit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    fieldError = "";
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    void measure.update(stream, { measurement: { ...held, [id]: parsed.value } });
  }
</script>

<div class="measure" role="group" aria-label="Measure">
  {#if streams.length > 1}
    <label>Stream
      <select value={stream} aria-label="Measure stream" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  <div class="pgrid">
    <div class="lab"><label for={`${session.deviceId}-measure-select`}>Measurement</label></div>
    <select
      class="box wide"
      id={`${session.deviceId}-measure-select`}
      aria-label="Measurement"
      value={settings.measurement?.id ?? ""}
      onchange={(event) => pick(event.currentTarget.value)}
    >
      <option value="">None</option>
      {#each measurements as descriptor (descriptor.id)}
        <option value={descriptor.id}>{descriptor.label}</option>
      {/each}
    </select>
    <span class="unitcol"></span>
    {#if chosen !== null}
      {#each chosen.fields as field (field.id)}
        <div class="lab"><label for={`${session.deviceId}-measure-${field.id}`}>{field.label}</label></div>
        <input
          class="box"
          type="text"
          inputmode="decimal"
          id={`${session.deviceId}-measure-${field.id}`}
          aria-label={`${field.label} of the measurement`}
          value={String(edge(field.id))}
          onkeydown={(event) => {
            if (event.key === "Enter") {
              commitEdge(field.id, event.currentTarget.value);
            }
          }}
        />
        <span class="unitcol">{edgeUnit}</span>
      {/each}
      <div class="lab"><span>{chosen.label}</span></div>
      <span class="box roval">{result?.value === undefined ? "—" : formatQuantity(result.value, result.unit, 4)}</span>
      <span class="unitcol">{result?.value === undefined ? "" : result.unit}</span>
      {#if result !== null && result.warnings.length > 0}
        <span class="message">{result.warnings.join("; ")}</span>
      {/if}
    {/if}
  </div>
  {#if fieldError !== ""}
    <p class="message">{fieldError}</p>
  {/if}
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
</div>

<style>
  .measure {
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    font-size: 0.85em;
  }
  .pgrid {
    display: grid;
    grid-template-columns: minmax(5rem, 1fr) 7rem 3.4rem;
    column-gap: 0.4rem;
    row-gap: 0.15rem;
    align-items: center;
  }
  .lab {
    display: flex;
    flex-direction: column;
    min-width: 0;
    color: var(--text-dim);
    font-size: 0.9em;
  }
  .lab label {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .box {
    width: 100%;
    min-width: 0;
    font-family: var(--font-readout);
    font-size: 0.85em;
    padding: 0.1rem 0.3rem;
    text-align: right;
  }
  .box.wide {
    grid-column: 2 / 4;
    width: 100%;
    text-align: left;
    font-family: inherit;
  }
  .roval {
    color: var(--text-dim);
  }
  .unitcol {
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .message {
    grid-column: 2 / 4;
    color: #b28600;
    font-size: 0.8em;
    margin: 0;
  }
  p.message {
    color: #d13c1e;
  }
</style>
