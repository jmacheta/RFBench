<script lang="ts">
  import { traceStreams } from "./lib/rendered";
  import Measurement from "./Measurement.svelte";
  import MonitorControls from "./MonitorControls.svelte";
  import Deembedding from "./Deembedding.svelte";
  import LimitLines from "./LimitLines.svelte";
  import RippleTables from "./RippleTables.svelte";
  import Transducers from "./Transducers.svelte";
  import { measureOf } from "./lib/measure.svelte";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { dataKind } from "./lib/data_kind";

  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));

  let frame = $state.raw<DecodedFrame | null>(null);
  $effect(() => {
    const current = stream;
    frame = null;
    if (current === "") {
      return;
    }
    return session.onFrame(current, (next) => (frame = next));
  });
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), frame?.header.x.unit ?? ""));
</script>

<div class="measure" role="group" aria-label="Measure">
  <Measurement {session} group="measure" />
  {#if schema?.streams?.some((candidate) => candidate.id === `${stream}.run`)}
    <MonitorControls {session} {stream} lines={measure.of(stream).limits?.length ?? 0} unit={frame?.header.channels[0]?.unit ?? "dBm"} />
  {/if}
  <LimitLines {session} {stream} {frame} {kind} />
  <Deembedding {session} {stream} {frame} {kind} />
  <Transducers {session} {stream} {frame} {kind} />
  <RippleTables {session} {stream} {frame} {kind} />
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
</div>

<style>
  .measure {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
  }
</style>
