<script lang="ts">
  import { onMount } from "svelte";
  import { BadgeHold, no_badges, type BadgeState } from "./lib/badges";
  import { formatQuantity } from "./lib/format";
  import { limitTooltip, rippleTooltip } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { DeviceSession } from "./lib/session.svelte";

  // The plot's top-left corner badges: `OVLD` while the stream's newest frame carries `overload` and for 1 s after, and
  // the frame's `input_warning` beside it with the same hold. The state machine is lib/badges.ts; every frame that
  // arrives feeds it, not only the drawn ones. `onVisible` tells the plot whether any badge stands, so its own top-left
  // art can start below the badge row.
  let {
    session,
    streamId,
    left = "0.4rem",
    onVisible,
  }: {
    session: DeviceSession;
    streamId: string;
    left?: string;
    onVisible?: (visible: boolean) => void;
  } = $props();

  let badges = $state<BadgeState>(no_badges);
  // The verdict badges belong to the stream's limit lines and ripple tables: with none set, a stale verdict from before
  // the deletion is not shown.
  const measure = $derived(measureOf(session));
  const hasLines = $derived((measure.of(streamId).limits?.length ?? 0) > 0);
  const hasRipple = $derived((measure.of(streamId).ripple?.length ?? 0) > 0);
  const showing = $derived(
    badges.overload || badges.partial || badges.gap || badges.input !== null || (badges.limits !== null && hasLines) || (badges.ripple !== null && hasRipple) || badges.gated !== null,
  );
  $effect(() => {
    onVisible?.(showing);
  });

  onMount(() => {
    const hold = new BadgeHold((next) => (badges = next));
    const off = session.onFrame(streamId, (frame) => hold.note(frame.header));
    return () => {
      off();
      hold.dispose();
    };
  });
</script>

{#if showing}
  <div class="badges" style:left={left} data-testid="plot-badges">
    {#if badges.overload}
      <span class="badge ovld" data-testid="ovld-badge" title={`${session.deviceName} reports an overloaded input`}>
        OVLD
      </span>
    {/if}
    {#if badges.partial}
      <span class="badge" data-testid="partial-badge" title="The frame holds only a part of the sweep">PARTIAL</span>
    {/if}
    {#if badges.gap}
      <span class="badge ovld" data-testid="gap-badge" title="Data was lost before this frame">GAP</span>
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
    {#if badges.limits !== null && hasLines}
      <span
        class="badge limits"
        class:pass={badges.limits.passed === true}
        class:skipped={badges.limits.passed === undefined}
        data-testid="limit-badge"
        data-passed={badges.limits.passed === undefined ? "none" : String(badges.limits.passed)}
        title={limitTooltip(badges.limits)}
      >
        {badges.limits.passed === undefined ? "NOT EVALUATED" : badges.limits.passed ? "PASS" : "FAIL"}
      </span>
    {/if}
    {#if badges.ripple !== null && hasRipple}
      <span
        class="badge limits"
        class:pass={badges.ripple.passed === true}
        class:skipped={badges.ripple.passed === undefined}
        data-testid="ripple-badge"
        data-passed={badges.ripple.passed === undefined ? "none" : String(badges.ripple.passed)}
        title={rippleTooltip(badges.ripple)}
      >
        {badges.ripple.passed === undefined ? "NOT EVALUATED" : badges.ripple.passed ? "PASS" : "FAIL"}
      </span>
    {/if}
    {#if badges.gated !== null}
      <span
        class="badge gated"
        data-testid="gated-badge"
        data-start={badges.gated.start}
        data-stop={badges.gated.stop}
        title={`Time gate on, ${formatQuantity(badges.gated.start, "s", 4)} to ${formatQuantity(badges.gated.stop, "s", 4)}`}
      >
        GATED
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
  .limits {
    background: #b3261e;
  }
  .limits.pass {
    background: #2f9e44;
  }
  .limits.skipped {
    background: #5a6068;
  }
  .gated {
    background: #b28600;
  }
</style>