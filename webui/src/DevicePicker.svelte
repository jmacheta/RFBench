<script lang="ts">
  import { untrack } from "svelte";
  import Popup from "./Popup.svelte";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileOps } from "./tile_ops";

  /** The device of a tile, and the list to pick another from. */
  let { ops, address, session, color }: { ops: TileOps; address: string; session: DeviceSession; color: string } = $props();

  let open = $state(false);
  const deviceName = $derived(ops.devices.find((candidate) => candidate.address === address)?.name ?? session.deviceName);
  // The serial only where two open devices share the model.
  const shortName = $derived.by(() => {
    const model = deviceName.split(" · ")[0];
    return ops.devices.filter((device) => device.name.split(" · ")[0] === model).length > 1 ? deviceName : model;
  });

  $effect(() => {
    if (open) {
      untrack(() => ops.onFind());
    }
  });
  const offered = $derived(ops.devices.filter((device) => device.plots));
</script>

<span class="devlist">
  <Popup
    label="Devices of tile {ops.index}"
    name="Device of tile {ops.index}"
    fromLeft
    onopen={(shown) => (open = shown)}
    attributes={{ class: "devbtn", title: deviceName, "aria-expanded": open, onfocus: ops.onDevices, ...{ "data-address": address } }}
  >
    {#snippet face()}
      <span class="device-mark" style:background={color} aria-hidden="true"></span>
      {#if ops.named}
        <span class="devname">{shortName}</span>
      {/if}
      <span class="devarrow" aria-hidden="true">▾</span>
    {/snippet}
    {#snippet children(close)}
      {#if open}
        {#each offered as device (device.id)}
          <button
            class="device-row"
            data-address={device.address}
            aria-current={device.address === address}
            title={device.name}
            onclick={() => {
              close();
              ops.onPatch({ device: device.address, stream: "" });
            }}>
            {device.name}
          </button>
        {/each}
        {#each ops.found as device (device.address)}
          <button
            class="device-row"
            data-address={device.address}
            title="Opens {device.name} and shows it here"
            onclick={() => {
              close();
              ops.onShow(device.address);
            }}>
            {device.name} <small>(not open)</small>
          </button>
        {/each}
        {#if !ops.devices.some((device) => device.address === address)}
          <!-- The list may not name it yet. -->
          <button class="device-row" aria-current="true" title={session.deviceName} onclick={close}>
            {session.deviceName}
          </button>
        {/if}
      {/if}
    {/snippet}
  </Popup>
</span>

<style>
  .devlist {
    min-width: 0;
    display: flex;
  }
  .devlist :global(.devbtn) {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    max-width: clamp(6rem, 40cqw, 16rem);
    min-width: 0;
    background: none;
    border-color: transparent;
    color: var(--text-dim);
  }
  .device-mark {
    flex: none;
    width: 9px;
    height: 9px;
    margin-right: 3px;
    border-radius: 2px;
  }
  .devname {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    min-width: 0;
  }
  .devarrow {
    flex: none;
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .device-row {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    flex: none;
  }
  .devlist :global(.device-row[aria-current="true"]) {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
</style>
