<script lang="ts">
  import { onMount } from "svelte";
  import { discover_interval_ms, scheduleDiscovery } from "./lib/discovery";
  import { errorMessage } from "./lib/format";
  import { controllerName, displayName } from "./lib/name";
  import type { ProtocolClient } from "./lib/protocol";
  import Recordings from "./Recordings.svelte";

  let { client, clientId }: { client: ProtocolClient; clientId: string } = $props();

  /** One entry of `devices.discover`. */
  interface FoundDevice {
    address: string;
    label?: string;
    serial?: string;
    in_use: boolean;
    open: boolean;
  }

  /** One open device of `devices.list`. */
  interface OpenDevice {
    device: string;
    address: string;
    label?: string;
    serial?: string;
    controller?: string | null;
  }

  /** The params of the `device.closed` event. */
  interface ClosedEvent {
    device: string;
    reason?: { code: string; message: string } | null;
  }

  let discovered = $state<FoundDevice[] | null>(null);
  let openDevices = $state<OpenDevice[]>([]);
  // A refused open or close; it stays until the next open or close, unlike the error of a discovery round.
  let error = $state<string | null>(null);
  let discoveryError = $state<string | null>(null);
  let busy = $state(false);
  // An open request in flight; the Open buttons stay disabled until it answers so a double click sends one open.
  let opening = $state(false);
  // What the driver says it is doing while the open runs (`device.opening`).
  let openingNote = $state("");
  let updatedAt = $state<string | null>(null);
  let lost = $state(false);
  // Why the server closed a device; it stays, unlike the error of a discovery round.
  let closedNotice = $state("");
  // An address typed by hand: discovery cannot list every device (a LAN instrument, a simulator's options).
  let address = $state("");

  /** Loads the open devices and with them who controls each. */
  const listOpen = async (): Promise<void> => {
    const result = await client.request<{ devices: OpenDevice[] }>("devices.list");
    openDevices = result.devices;
  };

  /** One discovery round; the server gives it a 5 s deadline. The open devices and who controls them are read with it. */
  const discoverOnce = async (): Promise<void> => {
    busy = true;
    try {
      const result = await client.request<{ devices: FoundDevice[] }>("devices.discover");
      discovered = result.devices.filter((found) => !found.address.startsWith("file:")); // the recordings have a table of their own
      await listOpen();
      discoveryError = null;
    } finally {
      busy = false;
    }
  };

  /** Opens a device and goes to its screen; an address that is open returns its id. */
  const open = async (address: string): Promise<void> => {
    opening = true;
    openingNote = "";
    error = null;
    try {
      const result = await client.request<{ device: string }>("device.open", { address });
      window.location.hash = `#/device/${result.device}`;
    } catch (reason) {
      error = errorMessage(reason);
    } finally {
      opening = false;
    }
  };

  /** Closes an open device; its `device.closed` event and the list answer both take it out of the table. */
  const close = async (device: string): Promise<void> => {
    error = null;
    try {
      await client.request("device.close", { device });
    } catch (reason) {
      error = errorMessage(reason);
    }
    try {
      await listOpen();
    } catch (reason) {
      error = errorMessage(reason);
    }
  };

  /** Who controls the open device at an address, in words (never a client id). */
  const controllerOf = (address: string): string =>
    controllerName(openDevices.find((entry) => entry.address === address)?.controller, clientId);

  /** The other addresses discovery found for the same instrument, one over the network and one over USB. */
  const alsoAt = (found: FoundDevice): string[] =>
    (discovered ?? []).filter((other) => found.serial && other.serial === found.serial && other.label === found.label && other.address !== found.address).map((other) => other.address);

  // `devices.list` carries the label and serial of each open device, so a row needs no discovery round to be named.
  const nameOf = (entry: OpenDevice): string => displayName(entry.label, entry.serial, entry.address);

  onMount(() => {
    // The open devices are listed whatever discovery does, so a failed round still shows them.
    listOpen().catch((reason: unknown) => {
      discoveryError = errorMessage(reason);
    });
    // Discovery runs on its own while the list is shown; leaving the page stops it.
    const stop = scheduleDiscovery(
      discoverOnce,
      () => {
        updatedAt = new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
      },
      (reason) => {
        discoveryError = errorMessage(reason);
      },
    );
    const offClosed = client.on("device.closed", (params) => {
      const event = params as ClosedEvent;
      const lost = openDevices.find((entry) => entry.device === event.device);
      if (lost !== undefined && event.reason != null) {
        closedNotice = `${nameOf(lost)} closed: ${event.reason.message}`;
      }
      openDevices = openDevices.filter((entry) => entry.device !== event.device);
    });
    const offOpening = client.on("device.opening", (params) => {
      openingNote = (params as { note?: string }).note ?? "";
    });
    const offLost = client.on("connection.lost", () => {
      stop();
      lost = true;
    });
    return () => {
      stop();
      offLost();
      offClosed();
      offOpening();
    };
  });
</script>

<!-- The block wrapper keeps the buttons at their content width inside the flex column of the app. -->
<div class="devices-page">
  <h2>Devices</h2>
  {#if error !== null}
    <p role="alert">{error}</p>
  {/if}
  {#if discoveryError !== null}
    <p role="alert">{discoveryError}</p>
  {/if}
  {#if closedNotice !== ""}
    <p role="alert">{closedNotice}</p>
  {/if}
  <form
    class="address"
    onsubmit={(event) => {
      event.preventDefault();
      if (address.trim() !== "") {
        void open(address.trim());
      }
    }}
  >
    <label for="device-address">Address</label>
    <input id="device-address" type="text" bind:value={address} placeholder="plugin:address" />
    <button type="submit" disabled={opening || address.trim() === ""}>Open address</button>
    {#if opening}
      <span class="opening" role="status">Opening… {openingNote}</span>
    {/if}
  </form>
  <p class="discovery-state" role="status">
    {#if busy}
      <span class="discovery-busy" aria-label="Discovering devices">Discovering…</span>
    {/if}
    {#if updatedAt !== null}
      <span class="discovery-updated">last updated {updatedAt}</span>
    {/if}
    {#if !lost}
      <span class="discovery-interval">every {discover_interval_ms / 1000} s</span>
    {/if}
  </p>
{#if discovered === null}
  <p>Looking for the devices the plugins find…</p>
{:else}
  <table>
    <caption>Discovered devices</caption>
    <thead>
      <tr>
        <th>Device</th>
        <th>In use</th>
        <th>Controller</th>
        <th>Actions</th>
      </tr>
    </thead>
    <tbody>
      {#each discovered as device (device.address)}
        <tr>
          <td>
            <span class="device-name">{displayName(device.label, device.serial, device.address)}</span>
            <span class="device-detail">{device.address}</span>
            {#if alsoAt(device).length > 0}
              <span class="device-detail">same device as {alsoAt(device).join(", ")}</span>
            {/if}
          </td>
          <td>{device.in_use ? "yes" : "no"}</td>
          <td>{controllerOf(device.address)}</td>
          <td>
            <button aria-label={`Open ${device.address}`} onclick={() => open(device.address)} disabled={opening}>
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
    <caption class="sr-only">Open devices</caption>
    <thead>
      <tr>
        <th>Device</th>
        <th>Controller</th>
        <th>Actions</th>
      </tr>
    </thead>
    <tbody>
      {#each openDevices as entry (entry.device)}
        <tr>
          <td title={entry.device}>
            <a href={`#/device/${entry.device}`}>{nameOf(entry)}</a>
            <span class="device-detail">{entry.address}</span>
          </td>
          <td>{controllerName(entry.controller, clientId)}</td>
          <td>
            <button aria-label={`Close ${nameOf(entry)}`} onclick={() => close(entry.device)}>
              Close
            </button>
          </td>
        </tr>
      {/each}
    </tbody>
  </table>
{/if}

<h3>Recordings</h3>
<Recordings {client} onOpen={open} {opening} />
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
  .address {
    display: flex;
    gap: 0.5rem;
    align-items: baseline;
    margin-bottom: var(--gap);
  }
  .address input {
    width: 24rem;
    max-width: 100%;
  }
  .discovery-state {
    display: flex;
    gap: 1rem;
    align-items: baseline;
    color: var(--text-dim);
    font-size: 0.85em;
    margin: 0 0 var(--gap);
  }
  .discovery-busy {
    font-weight: 600;
  }
  .device-name {
    display: block;
    font-weight: 600;
  }
  .device-detail {
    display: block;
    color: var(--text-dim);
    font-size: 0.85em;
  }
</style>