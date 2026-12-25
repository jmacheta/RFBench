<script module lang="ts">
  /** One entry of `devices.discover`. */
  interface FoundDevice {
    address: string;
    label?: string;
    serial?: string;
    in_use: boolean;
    open: boolean;
  }

  // Outlives the page: coming back shows the list at once.
  let discovered = $state<FoundDevice[] | null>(null);
</script>

<script lang="ts">
  import { onMount } from "svelte";
  import { discover_interval_ms, scheduleDiscovery } from "./lib/discovery";
  import { errorMessage } from "./lib/format";
  import { displayName } from "./lib/name";
  import type { ProtocolClient } from "./lib/protocol";
  import Recordings from "./Recordings.svelte";
  import SettingsMenu from "./SettingsMenu.svelte";
  import TabBar from "./TabBar.svelte";
  import { deviceLink } from "./lib/devices";
  import { tilesOf } from "./lib/layout";
  import { loadWorkspace, saveWorkspace, tabTitles } from "./lib/workspace_store";
  import type { SessionPool } from "./lib/session.svelte";
  import type { SchemeChoice } from "./lib/theme";

  let { client, pool, schemeChoice, onScheme }: { client: ProtocolClient; pool: SessionPool | null; schemeChoice: SchemeChoice; onScheme: (choice: SchemeChoice) => void } = $props();

  /** One open device of `devices.list`. */
  interface OpenDevice {
    device: string;
    address: string;
    label?: string;
    serial?: string;
  }

  /** The params of the `device.closed` event. */
  interface ClosedEvent {
    device: string;
    reason?: { code: string; message: string } | null;
  }

  let openDevices = $state<OpenDevice[]>([]);
  // A refused open or close; it stays until the next open or close, unlike the error of a discovery round.
  let error = $state<string | null>(null);
  // The address form's own refusal, told beside its field.
  let addressError = $state<string | null>(null);
  let discoveryError = $state<string | null>(null);
  let opening = $state<string | null>(null); // the address being opened
  // What the driver says it is doing while the open runs (`device.opening`).
  let openingNote = $state("");
  // Why the server closed a device; it stays, unlike the error of a discovery round.
  let closedNotice = $state("");
  // How many others used a device this page left open with Close, by device id.
  let others = $state<Record<string, number>>({});
  // An address typed by hand: discovery cannot list every device (a LAN instrument, a simulator's options).
  let address = $state("");

  // The layouts left open: one click goes back to them.
  const workspace = loadWorkspace();

  /** Goes to a tab of the workspace, by the first device it shows. */
  function showTab(index: number): void {
    saveWorkspace({ ...workspace, active: index });
    window.location.hash = deviceLink(tilesOf(workspace.tabs[index].root)[0].device);
  }

  /** Loads the open devices and with them who controls each. */
  const listOpen = async (): Promise<void> => {
    const result = await client.request<{ devices: OpenDevice[] }>("devices.list");
    openDevices = result.devices;
  };

  /** One discovery round; the server gives it a 5 s deadline. The open devices and who controls them are read with it. */
  const discoverOnce = async (): Promise<void> => {
    const result = await client.request<{ devices: FoundDevice[] }>("devices.discover");
    await listOpen();
    discovered = result.devices.filter((found) => !found.address.startsWith("file:")); // recordings have their own table
    discoveryError = null;
  };

  /** Opens a device and goes to its screen; an address that is open returns its id. */
  const open = async (address: string, typed = false): Promise<void> => {
    opening = address;
    openingNote = "";
    error = addressError = null;
    try {
      const result = await client.request<{ device: string }>("device.open", { address });
      delete others[result.device];
      await listOpen(); // one device may be reachable at two addresses: the list has the one it is open at
      window.location.hash = deviceLink(openDevices.find((entry) => entry.device === result.device)?.address ?? address);
    } catch (reason) {
      if (typed) {
        addressError = errorMessage(reason);
      } else {
        error = errorMessage(reason);
      }
    } finally {
      opening = null;
    }
  };

  /**
   * Ends this page's use of a device. It closes when nobody else uses it, or with `force` for everyone; its
   * `device.closed` event and the list answer both take it out of the table.
   */
  const close = async (device: string, force = false): Promise<void> => {
    error = null;
    try {
      const result = await client.request<{ closed?: boolean; users?: number }>("device.close", { device, ...(force && { force }) });
      if (result.closed === false) {
        pool?.peek(device)?.leave();
        others[device] = result.users ?? 1;
      } else {
        delete others[device];
      }
    } catch (reason) {
      error = errorMessage(reason);
    }
    try {
      await listOpen();
    } catch (reason) {
      error = errorMessage(reason);
    }
  };

  /** The other addresses discovery found for the same instrument, one over the network and one over USB. */
  const alsoAt = (found: FoundDevice): string[] =>
    (discovered ?? []).filter((other) => found.serial && other.serial === found.serial && other.label === found.label && other.address !== found.address).map((other) => other.address);

  // One list: what discovery finds, and what is open beyond that (an address typed by hand).
  const rows = $derived([
    ...(discovered ?? []).map((found) => ({ found, held: openDevices.find((entry) => entry.address === found.address) })),
    ...openDevices.filter((entry) => !(discovered ?? []).some((found) => found.address === entry.address)).map((held) => ({ found: undefined, held })),
  ]);

  // `devices.list` carries the label and serial of each open device, so a row needs no discovery round to be named.
  const nameOf = (entry: OpenDevice): string => displayName(entry.label, entry.serial, entry.address);

  onMount(() => {
    document.title = "RFBench";
    // The open devices are listed whatever discovery does, so a failed round still shows them.
    listOpen().catch((reason: unknown) => {
      discoveryError = errorMessage(reason);
    });
    // Discovery runs on its own while the list is shown; leaving the page stops it.
    const stop = scheduleDiscovery(
      discoverOnce,
      () => {},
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
      delete others[event.device];
    });
    const offOpening = client.on("device.opening", (params) => {
      openingNote = (params as { note?: string }).note ?? "";
    });
    const offLost = client.on("connection.lost", () => {
      stop();
    });
    return () => {
      stop();
      offLost();
      offClosed();
      offOpening();
    };
  });
</script>

<TabBar titles={tabTitles(workspace)} active={null} onSelect={showTab}>
  <SettingsMenu {schemeChoice} {onScheme} />
</TabBar>
<!-- The block wrapper keeps the buttons at their content width inside the flex column of the app. -->
<div class="devices-page">
  {#if error !== null}
    <p role="alert">{error}</p>
  {/if}
  {#if discoveryError !== null}
    <p role="alert">{discoveryError}</p>
  {/if}
  {#if closedNotice !== ""}
    <p role="alert">{closedNotice}</p>
  {/if}

  <div class="head">
    <h2>Devices</h2>
    <form
      class="address"
      onsubmit={(event) => {
        event.preventDefault();
        if (address.trim() !== "") {
          void open(address.trim(), true);
        }
      }}
    >
      <input type="text" bind:value={address} placeholder="Address, e.g. fsh:192.168.1.20" aria-label="Address" aria-invalid={addressError !== null} aria-describedby={addressError === null ? undefined : "address-error"} oninput={() => (addressError = null)} />
      <button type="submit" disabled={opening !== null || address.trim() === ""}>Open address</button>
    </form>
  </div>
  {#if addressError !== null}
    <p id="address-error" class="address-error" role="alert">{addressError}</p>
  {/if}
  {#if opening !== null && openingNote !== ""}
    <p role="status">{openingNote}</p>
  {/if}
  {#if discovered === null && openDevices.length === 0}
    <p class="searching" role="status">Searching…</p>
  {:else if rows.length === 0}
    <p>No devices found.</p>
  {:else}
    <table>
      <caption class="sr-only">Devices</caption>
      <thead class="sr-only">
        <tr><th>Device</th><th>State</th><th>Actions</th></tr>
      </thead>
      <tbody>
        {#each rows as { found, held } (held?.address ?? found!.address)}
          {@const at = held?.address ?? found!.address}
          {@const name = held !== undefined ? nameOf(held) : displayName(found!.label, found!.serial, at)}
          {@const state = held !== undefined ? "open" : found!.in_use ? "in use" : ""}
          <tr>
            <td class="who" title={held?.device}>
              {#if held !== undefined}
                <a class="device-name" href={deviceLink(held.address)}>{name}</a>
              {:else}
                <span class="device-name">{name}</span>
              {/if}
              <span class="device-detail">{at}</span>
              {#if found !== undefined && alsoAt(found).length > 0}
                <span class="device-detail">same device as {alsoAt(found).join(", ")}</span>
              {/if}
            </td>
            <td class="state {state.replace(" ", "-")}">{state}</td>
            <td class="act">
              {#if held !== undefined && others[held.device] !== undefined}
                <span class="others" role="status">in use by {others[held.device]} {others[held.device] === 1 ? "other" : "others"}</span>
                <button class="quiet" aria-label={`Close ${name} for everyone`} onclick={() => close(held.device, true)}>Close for everyone</button>
              {:else if held !== undefined}
                <button class="quiet" aria-label={`Close ${name}`} onclick={() => close(held.device)}>Close</button>
              {/if}
              <button aria-label={`${held !== undefined ? "Show" : "Open"} ${at}`} onclick={() => open(at)} disabled={opening !== null}>{opening === at ? "Opening…" : held !== undefined ? "Show" : "Open"}</button>
            </td>
          </tr>
        {/each}
      </tbody>
    </table>
  {/if}

  {#if discovered !== null}
    <Recordings {client} onOpen={open} opening={opening !== null} />
  {/if}
</div>

<style>
  .devices-page {
    position: relative;
    width: min(66rem, 100%);
    margin: 0 auto;
    padding: 20px 16px 16px;
  }
  h2 {
    margin: 0;
    font-size: 16px;
  }
  table {
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    border-collapse: separate;
    border-spacing: 0;
  }
  tr:last-child td {
    border-bottom: none;
  }
  /* The name takes what the other columns leave, and is cut there. */
  .who {
    width: 100%;
    max-width: 0;
  }
  .address-error {
    margin: 4px 0;
    color: var(--danger);
  }
  .state {
    min-width: 6rem;
    white-space: nowrap;
    color: var(--text-dim);
  }
  .state:not(:empty)::before {
    content: "";
    display: inline-block;
    width: 8px;
    height: 8px;
    margin-right: 6px;
    border-radius: 50%;
    background: currentColor;
  }
  .state.in-use {
    color: var(--warn);
  }
  .state.open {
    color: var(--ok);
  }
  .act {
    text-align: right;
    white-space: nowrap;
  }
  .others {
    margin-right: var(--pad);
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .act button {
    min-width: 5.5rem;
  }
  .head {
    display: flex;
    gap: var(--pad);
    align-items: center;
    justify-content: space-between;
    margin-bottom: 10px;
  }
  .address {
    display: flex;
    gap: var(--pad);
  }
  .address input {
    width: 20rem;
  }
  tbody tr:hover td {
    background: var(--surface-2);
  }
  a.device-name {
    color: var(--text);
    text-decoration: none;
  }
  a.device-name:hover {
    text-decoration: underline;
  }
  .device-name {
    display: block;
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .device-detail {
    display: block;
    color: var(--text-dim);
    font-size: var(--t-s);
    overflow: hidden;
    text-overflow: ellipsis;
  }
</style>
