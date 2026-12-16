<script lang="ts">
  import { onMount } from "svelte";
  import { BadgeHold, no_badges, type BadgeState } from "./lib/badges";
  import { formatQuantity } from "./lib/format";
  import type { DeviceSession } from "./lib/session.svelte";

  // The plot's top-left corner badges of doc/webui.md#screens: `OVLD` while the stream's newest frame carries
  // `overload` and for 1 s after, and the frame's `input_warning` beside it with the same hold. The state machine
  // is lib/badges.ts; every frame that arrives feeds it, not only the drawn ones.
  let {
    session,
    streamId,
    left = "0.4rem",
  }: {
    session: DeviceSession;
    streamId: string;
    left?: string;
  } = $props();

  let badges = $state<BadgeState>(no_badges);

  onMount(() => {
    const hold = new BadgeHold((next) => (badges = next));
    const off = session.onFrame(streamId, (frame) => hold.note(frame.header));
    return () => {
      off();
      hold.dispose();
    };
  });
</script>

{#if badges.overload || badges.input !== null}
  <div class="badges" style:left={left} data-testid="plot-badges">
    {#if badges.overload}
      <span class="badge ovld" data-testid="ovld-badge" title={`${session.deviceName} reports an overloaded input`}>
        OVLD
      </span>
    {/if}
    {#if badges.input !== null}
      <span
        class="badge input"
        class:over={badges.input.state === "over"}
        data-testid="input-badge"
        data-state={badges.input.state}
        title={`Input ${formatQuantity(badges.input.level, "dBm", 4)}, maximum ${formatQuantity(badges.input.max, "dBm", 4)}`}
      >
        {badges.input.state === "over" ? "INPUT MAX" : "INPUT"}
      </span>
    {/if}
  </div>
{/if}

<style>
  .badges {
    position: absolute;
    top: 0.4rem;
    z-index: 3;
    display: flex;
    gap: 0.3rem;
  }
  .badge {
    font-family: var(--font-readout);
    font-size: 0.72em;
    font-weight: 700;
    letter-spacing: 0.04em;
    padding: 0.05rem 0.35rem;
    border-radius: var(--radius);
    color: #fff;
    background: #b3261e;
    white-space: nowrap;
  }
  .input {
    background: #b28600;
  }
  .input.over {
    background: #b3261e;
  }
</style>