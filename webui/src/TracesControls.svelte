<script lang="ts">
  import { measureOfFrame, memory_slots, trace_ids, trace_modes, type MeasureHeader } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Traces key's tab on a device card (doc/webui.md#layer-2): the layer-2 traces 1–6 of one stream, the device's
  // own trace parameters as device controls, and the memory rows. The stream select is shared with the Measure key.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const channels = $derived(streams.find((candidate) => candidate.id === stream)?.channels ?? []);
  let writeError = $state("");

  // The newest frame of the chosen stream, for the math's reason under the Math select.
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

  /** The parameter tagged `tag`, the first when the schema carries several. */
  function tagged(tag: string): SchemaParameter | undefined {
    return (schema?.parameters ?? []).find((parameter) => parameter.tag === tag);
  }

  /**
   * The detector control of a source channel (doc/webui.md#layer-2): the parameter tagged `spectrum.detector` whose
   * id is the channel's own `<id>.detector`, else the stream's `detector` for `trace[1]`; undefined when the schema
   * carries no detector parameter of its own.
   *
   * @param source the channel id
   *
   * @return the parameter, or undefined
   */
  function detectorFor(source: string): SchemaParameter | undefined {
    const own = (schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.detector" && parameter.id === `${source}.detector`);
    if (own !== undefined) {
      return own;
    }
    return source === "trace[1]" ? tagged("spectrum.detector") : undefined;
  }

  /** Writes one device parameter; a refusal is shown in the tab. */
  async function write(parameter: SchemaParameter | undefined, value: unknown): Promise<void> {
    if (parameter === undefined || !session.hasControl) {
      return;
    }
    writeError = "";
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, value]] });
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  /** The source a trace reads: its setting, the stream's first channel when unset. */
  function sourceOf(trace: { source?: string }): string {
    return trace.source === undefined || trace.source === "" ? (channels[0] ?? "") : trace.source;
  }
</script>

<div class="traces" role="group" aria-label="Traces">
  {#if streams.length > 1}
    <label>Stream
      <select value={stream} aria-label="Traces stream" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  {#each trace_ids as id (`T${id}`)}
    {@const trace = settings.traces.find((candidate) => candidate.id === id) ?? { id, mode: "blank" as const, count: 10 }}
    {@const source = sourceOf(trace)}
    {@const detector = detectorFor(source)}
    <div class="row trace-row">
      <span class="trace-no" style="color: var(--uplot-trace-{id})">T{id}</span>
      <label>
        Source
        <select
          aria-label="Source of trace {id}"
          value={source}
          onchange={(event) => void measure.updateTrace(stream, id, { source: event.currentTarget.value })}
        >
          {#each channels as channel (channel)}
            <option value={channel}>{channel}</option>
          {/each}
        </select>
      </label>
      {#if detector !== undefined}
        <label>
          {detector.label || detector.id}
          <select
            aria-label={`Detector of trace ${id}`}
            value={(session.values[detector.id] as string) ?? ""}
            disabled={!session.hasControl}
            title={session.hasControl ? undefined : "Take control to write the device"}
            onchange={(event) => void write(detector, event.currentTarget.value)}
          >
            {#each detector.choices ?? [] as choice (choice.id)}
              <option value={choice.id}>{choice.label || choice.id}</option>
            {/each}
          </select>
        </label>
      {/if}
      <label>
        Mode
        <select
          aria-label="Mode of trace {id}"
          value={trace.mode}
          onchange={(event) => void measure.updateTrace(stream, id, { mode: event.currentTarget.value as typeof trace.mode })}
        >
          {#each trace_modes as mode (mode.id)}
            <option value={mode.id}>{mode.label}</option>
          {/each}
        </select>
      </label>
      {#if trace.mode === "average"}
        <label>
          Count
          <input
            class="count"
            type="number"
            min="2"
            max="10000"
            aria-label="Average count of trace {id}"
            value={trace.count ?? 10}
            onchange={(event) => void measure.updateTrace(stream, id, { count: Math.round(Number(event.currentTarget.value)) })}
          />
        </label>
      {/if}
      <label class="show">
        <input
          type="checkbox"
          aria-label="Show trace {id}"
          checked={measure.shownTraces(stream).includes(id)}
          disabled={trace.mode === "blank"}
          onchange={() => measure.toggleTrace(stream, id)}
        />show
      </label>
    </div>
  {/each}
  <div class="row">
    <button onclick={() => void measure.reset(stream)}>Reset</button>
  </div>
  <!-- The device's own rows, as device controls labelled as the device's (doc/webui.md#layer-2): every device channel
       but trace[1], which is always delivered and has no switch. -->
  {#each channels.filter((candidate) => candidate !== "trace[1]") as channel (channel)}
    {@const enable = (schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.trace_enabled" && parameter.id === `${channel}.enabled`)}
    {@const detector = detectorFor(channel)}
    {#if enable !== undefined || detector !== undefined}
      <div class="row device-row">
        {#if enable !== undefined}
          <label>
            {enable.label || enable.id}
            <input
              type="checkbox"
              aria-label={enable.label || enable.id}
              checked={session.values[enable.id] === true}
              disabled={!session.hasControl}
              title={session.hasControl ? undefined : "Take control to write the device"}
              onchange={(event) => void write(enable, event.currentTarget.checked)}
            />
          </label>
        {/if}
        {#if detector !== undefined}
          <label>
            {detector.label || detector.id}
            <select
              aria-label={`Detector of ${channel}`}
              value={(session.values[detector.id] as string) ?? ""}
              disabled={!session.hasControl}
              title={session.hasControl ? undefined : "Take control to write the device"}
              onchange={(event) => void write(detector, event.currentTarget.value)}
            >
              {#each detector.choices ?? [] as choice (choice.id)}
                <option value={choice.id}>{choice.label || choice.id}</option>
              {/each}
            </select>
          </label>
        {/if}
      </div>
    {/if}
  {/each}
  {#if tagged("spectrum.trace_mode") !== undefined || tagged("spectrum.average_count") !== undefined}
    {@const deviceMode = tagged("spectrum.trace_mode")}
    {@const deviceCount = tagged("spectrum.average_count")}
    {#if deviceMode !== undefined}
      <div class="row device-row">
        <label>
          {deviceMode.label || deviceMode.id}
          <select
            aria-label={deviceMode.label || deviceMode.id}
            value={(session.values[deviceMode.id] as string) ?? ""}
            disabled={!session.hasControl}
            title={session.hasControl ? undefined : "Take control to write the device"}
            onchange={(event) => void write(deviceMode, event.currentTarget.value)}
          >
            {#each deviceMode.choices ?? [] as choice (choice.id)}
              <option value={choice.id}>{choice.label || choice.id}</option>
            {/each}
          </select>
        </label>
      </div>
    {/if}
    {#if deviceCount !== undefined}
      <div class="row device-row">
        <label>
          {deviceCount.label || deviceCount.id}
          <input
            class="count"
            type="number"
            aria-label={deviceCount.label || deviceCount.id}
            value={(session.values[deviceCount.id] as number) ?? 0}
            disabled={!session.hasControl}
            title={session.hasControl ? undefined : "Take control to write the device"}
            onchange={(event) => void write(deviceCount, Number(event.currentTarget.value))}
          />
        </label>
      </div>
    {/if}
  {/if}
  <div class="row memories" role="group" aria-label="Memories">
    <label>
      Store from
      <select
        aria-label="Store from"
        value={measure.storeTrace(stream)}
        onchange={(event) => measure.pickStoreTrace(stream, Number(event.currentTarget.value))}
      >
        {#each trace_ids as id (`T${id}`)}
          <option value={id}>{`T${id}`}</option>
        {/each}
      </select>
    </label>
    {#each memory_slots as slot (slot)}
      <span class="slot">
        <span class="slot-name">{slot}</span>
        <button aria-label={`Store ${slot}`} onclick={() => void measure.store(stream, slot, measure.storeTrace(stream))}>Store</button>
        <button aria-label={`Clear ${slot}`} onclick={() => void measure.clear(stream, slot)} disabled={measure.fileOf(stream, slot) === undefined}>Clear</button>
        <label class="show">
          <input type="checkbox" aria-label={`Show ${slot}`} checked={measure.shownSlots(stream).includes(slot)} onchange={() => measure.toggleShow(stream, slot)} />show
        </label>
        <button aria-label={`Save ${slot}`} onclick={() => void measure.save(stream, slot)} disabled={measure.fileOf(stream, slot) === undefined}>Save</button>
        <label class="load">
          Load
          <input
            type="file"
            aria-label={`Load ${slot}`}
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
  </div>
  <div class="row">
    <label>
      Math
      <select
        aria-label="Trace math"
        value={settings.memory_math ?? ""}
        onchange={(event) => void measure.update(stream, { memory_math: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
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
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
  {#if writeError !== ""}
    <p role="alert">{writeError}</p>
  {/if}
</div>

<style>
  .traces {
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
  .trace-row label,
  .device-row label {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    white-space: nowrap;
  }
  .trace-no {
    font-weight: bold;
    min-width: 1.6em;
  }
  .count {
    width: 5em;
  }
  .show {
    display: flex;
    align-items: center;
    gap: 0.15rem;
  }
  .memories {
    gap: 0.6rem;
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
  .load {
    display: flex;
    align-items: center;
    gap: 0.2rem;
  }
  .load input {
    max-width: 8em;
    font-size: 0.8em;
  }
  .message {
    color: #d13c1e;
  }
</style>
