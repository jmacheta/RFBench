<script lang="ts">
  import { deviceColor } from "./lib/name";
  import type { DeviceSession } from "./lib/session.svelte";

  // The top bar, the settings line and the status strip of one device (doc/webui.md#screens).
  let { session }: { session: DeviceSession | null } = $props();
</script>

  <div class="device-topbar">
    {#if session !== null}
      <h2 title={session.deviceId}><span class="dot" style:background={deviceColor(session.deviceId)}></span>{session.deviceName}</h2>
    {/if}
    <button class="all-devices" onclick={() => (window.location.hash = "#/")}>All devices</button>
    <span class="spacer"></span>
    {#if session !== null}
      {#if session.runParameter !== null}
        <!-- The title sits on a span: a disabled button shows none in every browser. -->
        <span title={session.hasControl ? `${session.continuous === false ? "Run" : "Stop"} the sweep of ${session.deviceName} (Alt+R)` : `Take control of ${session.deviceName} to run or stop it`}>
          <button class="run-stop" disabled={!session.hasControl} onclick={() => session.setContinuous(session.continuous !== true)}>{session.continuous === false ? "Run" : "Stop"}</button>
        </span>
      {/if}
      {#if session.singleAction !== null}
        <span title={session.hasControl ? `One sweep of ${session.deviceName} (Alt+S)` : `Take control of ${session.deviceName} to start a single sweep`}>
          <button class="single" disabled={!session.hasControl} onclick={() => session.runSingle()}>Single</button>
        </span>
      {/if}
      {#if session.hasControl}
        <button onclick={() => session.releaseControl()}>Release control of {session.deviceName}</button>
      {:else}
        <button onclick={() => session.takeControl()}>Take control of {session.deviceName}</button>
      {/if}
      <button onclick={() => session.refresh()} disabled={session.refreshing}>Refresh</button>
    {/if}
  </div>
{#if session !== null}
  {#if session.error !== null}
    <p role="alert">{session.error}</p>
  {/if}
  {#if session.takeError !== null}
    <p role="alert">{session.takeError}</p>
  {/if}
  {#if session.settings.length > 0 || session.deviceState !== null}
    <p class="settings-line" aria-label="Current settings">
      <span class="setting-device"><span class="dot" style:background={deviceColor(session.deviceId)}></span>{session.deviceName}</span>
      {#each session.settings as setting (setting.label)}
        <span class="setting">
          <span class="setting-label">{setting.label}</span>
          <span class="setting-value">{setting.text}</span>
        </span>
      {/each}
      {#if session.deviceState !== null}
        <span class="setting">
          <span class="setting-label">State</span>
          <span class="setting-value">{session.deviceState}</span>
        </span>
      {/if}
    </p>
  {/if}
  <!-- The status strip under the settings line: the busy countdown, the running operations with their Cancel keys
       and the outcome of the last one, visible whichever group is open or closed (doc/plan.md#p5l). -->
  {#if session.stripVisible}
    <div class="status-strip" role="status" aria-label="Operation status">
      {#if session.busy !== null}
        <span class="busy">{session.busyText}</span>
      {/if}
      {#each Object.entries(session.running) as [operationId, op] (operationId)}
        <span class="operation">
          <span>{op.label}</span>
          {#if op.fraction !== null}
            <progress value={op.fraction} max={1}></progress>
          {:else}
            <progress></progress>
          {/if}
          {#if op.note !== ""}
            <span class="note">{op.note}</span>
          {/if}
          {#if op.cancellable}
            <button onclick={() => session.cancelOperation(operationId)}>Cancel</button>
          {/if}
        </span>
      {/each}
      {#if session.operationStatus !== null}
        <span class={session.operationStatus.error ? "operation-error" : "operation-result"}>
          {session.operationStatus.label}: {session.operationStatus.text}
        </span>
      {/if}
    </div>
  {/if}
{/if}

<style>
  .device-topbar {
    display: flex;
    align-items: center;
    gap: var(--gap);
    flex-wrap: wrap;
    flex: none;
  }
  .device-topbar h2 {
    margin: 0;
  }
  .dot {
    display: inline-block;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
    margin-right: 0.4em;
  }
  .setting-device {
    white-space: nowrap;
    font-weight: 600;
  }
  .spacer {
    margin-left: auto;
  }
  .settings-line {
    display: flex;
    flex-wrap: wrap;
    gap: 0.25rem 1.25rem;
    background: var(--readout-bg);
    color: var(--readout-text);
    font-family: var(--font-readout);
    border-radius: var(--radius);
    padding: 0.4rem 0.8rem;
    margin: 0;
    flex: none;
  }
  .setting {
    white-space: nowrap;
  }
  .setting-label {
    opacity: 0.7;
    margin-right: 0.4em;
    font-size: 0.85em;
  }
  .setting-value {
    font-weight: 600;
  }
  .status-strip {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.5rem 1.25rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.25rem 0.8rem;
    margin: 0;
    flex: none;
  }
  .operation {
    display: flex;
    gap: 0.5rem;
    align-items: center;
  }
  .note {
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .operation-error {
    color: #d13c1e;
  }
  .operation-result {
    color: var(--text-dim);
  }
  .busy {
    color: var(--text-dim);
    font-size: 0.9em;
  }
</style>
