<script lang="ts">
  import { onMount } from "svelte";
  import { errorMessage } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let { client }: { client: ProtocolClient } = $props();

  /** One entry of `devices.discover` (doc/protocol.md). */
  interface FoundDevice {
    address: string;
    label?: string;
    serial?: string;
    in_use?: boolean;
    open?: boolean;
  }

  /** One open device of `devices.list` (doc/protocol.md). */
  interface OpenDevice {
    device: string;
    address: string;
    label?: string;
    controller?: string | null;
  }

  let discovered = $state<FoundDevice[] | null>(null);
  let openDevices = $state<OpenDevice[]>([]);
  let error = $state<string | null>(null);
  let busy = $state(false);

  /** Loads the open devices and with them who controls each. */
  const listOpen = async (): Promise<void> => {
    try {
      const result = await client.request<{ devices: OpenDevice[] }>("devices.list");
      openDevices = result.devices;
    } catch (reason) {
      error = errorMessage(reason);
    }
  };

  onMount(listOpen);

  /** One discovery round; the server gives it a 5 s deadline (doc/server.md#threads). */
  const discover = async (): Promise<void> => {
    busy = true;
    error = null;
    try {
      const result = await client.request<{ devices: FoundDevice[] }>("devices.discover");
      discovered = result.devices;
      await listOpen();
    } catch (reason) {
      error = errorMessage(reason);
    }
    busy = false;
  };

  /** Opens a device and goes to its screen; an address that is open returns its id (doc/protocol.md). */
  const open = async (address: string): Promise<void> => {
    busy = true;
    error = null;
    try {
      const result = await client.request<{ device: string }>("device.open", { address });
      window.location.hash = `#/device/${result.device}`;
    } catch (reason) {
      error = errorMessage(reason);
    }
    busy = false;
  };

  /** The client id that controls the address, when an open device has one. */
  const controllerOf = (address: string): string | null =>
    openDevices.find((entry) => entry.address === address)?.controller ?? null;
</script>

<!-- The block wrapper keeps the buttons at their content width inside the flex column of the app. -->
<div class="devices-page">
  <h2>Devices</h2>
  {#if error !== null}
    <p role="alert">{error}</p>
  {/if}
  <button onclick={discover} disabled={busy}>Discover</button>
{#if discovered === null}
  <p>Press Discover to list the devices the plugins find.</p>
{:else}
  <table>
    <caption>Discovered devices</caption>
    <thead>
      <tr>
        <th>Address</th>
        <th>Label</th>
        <th>Serial</th>
        <th>In use</th>
        <th>Controller</th>
        <th>Actions</th>
      </tr>
    </thead>
    <tbody>
      {#each discovered as device (device.address)}
        <tr>
          <td>{device.address}</td>
          <td>{device.label ?? ""}</td>
          <td>{device.serial ?? ""}</td>
          <td>{device.in_use ? "yes" : "no"}</td>
          <td>{controllerOf(device.address) ?? "—"}</td>
          <td>
            <button aria-label={`Open ${device.address}`} onclick={() => open(device.address)} disabled={busy}>
              Open
            </button>
          </td>
        </tr>
      {/each}
    </tbody>
  </table>
{/if}

<h3>Open devices</h3>
{#if openDevices.length === 0}
  <p>No device is open.</p>
{:else}
  <table>
    <caption>Open devices</caption>
    <thead>
      <tr>
        <th>Device</th>
        <th>Address</th>
        <th>Label</th>
        <th>Controller</th>
      </tr>
    </thead>
    <tbody>
      {#each openDevices as entry (entry.device)}
        <tr>
          <td><a href={`#/device/${entry.device}`}>{entry.device}</a></td>
          <td>{entry.address}</td>
          <td>{entry.label ?? ""}</td>
          <td>{entry.controller ?? "—"}</td>
        </tr>
      {/each}
    </tbody>
  </table>
{/if}
</div>

<style>
  .devices-page {
    display: block;
  }
  h2 {
    margin-top: 0;
  }
  table {
    margin-bottom: var(--gap);
  }
  td a {
    font-weight: 600;
  }
</style>