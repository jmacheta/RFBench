<script lang="ts">
  import { commaQuantity, errorMessage } from "./lib/format";
  import type { Method } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // Recording the device's IQ stream on the server: Record with a limit, or how far the running one is and Stop. Only
  // a device that delivers IQ in its current mode shows it, and only one where the center or the sample rate can be
  // set: where both are fixed the stream is a playback, and recording it would copy the file.
  let { session }: { session: DeviceSession } = $props();

  const iq = $derived((session.schema?.streams ?? []).find((stream) => stream.kind === "iq"));
  const fixed = $derived(["iq.center", "iq.sample_rate"].every((tag) => (session.schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access === "read")));
  const oneChannel = $derived((iq?.channels?.length ?? 0) === 1);
  const status = $derived(session.recording);
  const active = $derived(status?.active === true);

  let limit = $state(10);
  let unit = $state<"s" | "MB">("s");
  let refusal = $state("");

  const title = $derived(
    !session.hasControl ? `Take control of ${session.deviceName} to record` : !oneChannel ? "Recording takes one IQ channel: switch the device to one channel" : "Record the IQ stream on the server",
  );

  const bytes = (value: number): string => commaQuantity(value, "B", 4);
  const seconds = (value: number): string => commaQuantity(value, "s", 4);

  async function ask(method: Method, params: Record<string, unknown>): Promise<void> {
    refusal = "";
    try {
      await session.client.request(method, params);
    } catch (reason) {
      refusal = errorMessage(reason);
    }
  }

  const start = (): Promise<void> => ask("record.start", { device: session.deviceId, ...(unit === "s" ? { seconds: limit } : { bytes: Math.round(limit * 1e6) }) });
  const stop = (): Promise<void> => ask("record.stop", { device: session.deviceId });
</script>

{#if (iq !== undefined && !fixed) || active}
  <div class="record" role="group" aria-label="IQ recording">
    {#if active && status !== null}
      <span class="progress" role="status">
        <span class="dot"></span>
        Recording {bytes(status.bytes)}, {seconds(status.seconds)} of {status.limit_bytes !== undefined ? bytes(status.limit_bytes) : seconds(status.limit_seconds ?? 0)}{status.gaps > 0 ? `, ${status.gaps} gaps` : ""}
      </span>
      <button disabled={!session.hasControl} onclick={stop}>Stop recording</button>
    {:else}
      <label>
        Limit
        <input type="number" min="0" step="any" bind:value={limit} aria-label="Recording limit" />
      </label>
      <select bind:value={unit} aria-label="Unit of the recording limit">
        <option value="s">s</option>
        <option value="MB">MB</option>
      </select>
      <span {title}>
        <button disabled={!session.hasControl || !oneChannel || !(limit > 0)} onclick={start}>Record</button>
      </span>
      {#if status !== null}
        <span class="ended" role="status">{status.name}: {status.reason}, {bytes(status.bytes)}{status.gaps > 0 ? `, ${status.gaps} gaps` : ""}</span>
      {/if}
    {/if}
  </div>
  {#if refusal !== ""}
    <p role="alert">{refusal}</p>
  {/if}
{/if}

<style>
  .record {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.3rem;
    font-size: 0.85em;
  }
  input {
    width: 5rem;
  }
  .dot {
    display: inline-block;
    width: 0.6em;
    height: 0.6em;
    border-radius: 50%;
    background: #b3261e;
  }
  .ended {
    color: var(--text-dim);
    overflow-wrap: anywhere;
  }
</style>
