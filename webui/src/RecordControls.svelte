<script lang="ts">
  import { errorMessage, formatQuantity, parseQuantity } from "./lib/format";
  import { recordable, recordedText } from "./lib/rendered";
  import type { Method } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // Recording the device's IQ stream on the server: Record with a limit, or how far the running one is and Stop. Only
  // a device that delivers IQ in its current mode shows it, and only one where the center or the sample rate can be
  // set: where both are fixed the stream is a playback, and recording it would copy the file.
  let { session }: { session: DeviceSession } = $props();

  const status = $derived(session.recording);
  const active = $derived(status?.active === true);

  let unit = $state<"s" | "MB">("s");
  let text = $state("10");
  const typed = $derived(parseQuantity(text, unit));
  const limit = $derived(typed.ok ? typed.value : 0);
  let refusal = $state("");

  const bytes = (value: number): string => formatQuantity(value, "B", 4);
  const seconds = (value: number): string => formatQuantity(value, "s", 4);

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

{#if recordable(session.schema, active)}
  <div class="record" role="group" aria-label="IQ recording">
    <span class="what">{recordedText(session.schema, session.values)}</span>
    {#if active && status !== null}
      <span class="progress" role="status">
        <span class="dot"></span>
        Recording {bytes(status.bytes)}, {seconds(status.seconds)} of {status.limit_bytes !== undefined ? bytes(status.limit_bytes) : seconds(status.limit_seconds ?? 0)}{status.gaps > 0 ? `, ${status.gaps} gaps` : ""}
      </span>
      <button onclick={stop}>Stop recording</button>
    {:else}
      <label>
        Limit
        <input type="text" inputmode="decimal" bind:value={text} aria-label="Recording limit" />
      </label>
      <select bind:value={unit} aria-label="Unit of the recording limit">
        <option value="s">s</option>
        <option value="MB">MB</option>
      </select>
      <button title="Record the IQ stream on the server" disabled={!(limit > 0)} onclick={start}>Record</button>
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
  .what {
    flex-basis: 100%;
    color: var(--text-dim);
  }
  .ended {
    color: var(--text-dim);
    overflow-wrap: anywhere;
  }
</style>
