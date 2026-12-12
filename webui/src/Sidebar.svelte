<script lang="ts">
  import Panel from "./Panel.svelte";
  import SoftkeyBar from "./SoftkeyBar.svelte";
  import { deviceColor } from "./lib/name";
  import type { DeviceSession } from "./lib/session.svelte";

  // The sidebar of doc/plan.md#p5l for one device: the softkey keys and, under them, the fields of the open group; the
  // fields scroll on their own when a group has more of them than fit.
  let { session }: { session: DeviceSession } = $props();

  /** Closes the open group on Escape, as an analyzer's menu does. */
  function onKeydown(event: KeyboardEvent): void {
    if (event.key === "Escape" && session.openGroup !== null) {
      session.openGroup = null;
    }
  }
</script>

<svelte:window onkeydown={onKeydown} />

<aside class="sidebar" aria-label="Settings of {session.deviceName}" data-device={session.deviceId}>
  <div class="sidebar-device" title={session.deviceId}><span class="dot" style:background={deviceColor(session.deviceId)}></span>{session.deviceName}</div>
  <div class="key-zone">
    {#if session.schema !== null}
      <SoftkeyBar
        schema={session.schema}
        openGroup={session.openGroup}
        onToggle={session.toggleGroup}
        detailsOpen={session.detailsOpen}
        onToggleDetails={() => (session.detailsOpen = !session.detailsOpen)}
      />
    {/if}
  </div>
  <div class="fields-zone">
    {#if session.schema !== null && session.openGroup !== null}
      <Panel
        client={session.client}
        deviceId={session.deviceId}
        values={session.values}
        schema={session.schema}
        hasControl={session.hasControl}
        openGroup={session.openGroup}
        onSettingsSequence={session.noteWrite}
        onRun={(action) => session.runAction(action)}
      />
    {/if}
  </div>
</aside>

<style>
  .sidebar {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    min-height: 0;
    min-width: 0;
  }
  .sidebar-device {
    flex: none;
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .dot {
    display: inline-block;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
    margin-right: 0.4em;
  }
  .key-zone {
    flex: none;
    overflow-y: auto;
    max-height: 50%;
  }
  .fields-zone {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
  }
</style>
