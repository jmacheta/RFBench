<script lang="ts">
  import { writableParameter } from "./lib/rendered";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, window: shown, canSweep, left, low, onReset }: {
    session: DeviceSession;
    window: { min: number; max: number }; // in Hz where canSweep
    canSweep: boolean;
    left: number;                         // the plot area's left edge, CSS pixels
    low: boolean;                         // a badge stands in the top row
    onReset: () => void;
  } = $props();

  const start = $derived(writableParameter(session.schema, "spectrum.start", session.values));
  const stop = $derived(writableParameter(session.schema, "spectrum.stop", session.values));

  async function sweep(): Promise<void> {
    try {
      await session.writeAll([[start!.id, shown.min], [stop!.id, shown.max]]);
      onReset();
    } catch (reason) {
      session.commandError = reason instanceof Error ? reason.message : String(reason);
    }
  }
</script>

<div class="zoom" style:left="{left + 4}px" style:top={low ? "2.2rem" : "0.6rem"}>
  <button type="button" onclick={onReset}>Reset zoom</button>
  {#if canSweep && start !== undefined && stop !== undefined}
    <button type="button" title="Set start and stop to the zoomed range" onclick={() => void sweep()}>Sweep this range</button>
  {/if}
</div>

<style>
  .zoom {
    position: absolute;
    z-index: 4;
    display: flex;
    gap: 0.25rem;
    font-size: var(--t-s);
  }
  .zoom button {
    padding: 0.05rem 0.45rem;
  }
</style>
