<script lang="ts">
  import DeviceCard from "./DeviceCard.svelte";
  import { errorMessage } from "./lib/format";
  import type { OpenDevice } from "./lib/devices";
  import type { Tile } from "./lib/layout";
  import { deviceColor } from "./lib/name";
  import { railCards } from "./lib/rail";
  import { loadRailCollapsed, saveRailCollapsed } from "./lib/workspace_store";
  import type { ProtocolClient } from "./lib/protocol";

  // The device rail of doc/webui.md#workspace: one card per device the active tab shows, or the strip of dots and names
  // when it is collapsed. The tiles beside it are views only.
  let {
    tiles,
    devices,
    focusedAddress,
    client,
    onOpened,
  }: {
    tiles: Tile[];
    devices: OpenDevice[];
    focusedAddress: string | null;
    client: ProtocolClient;
    onOpened: () => void;
  } = $props();

  let collapsed = $state(loadRailCollapsed());
  let cards = $derived(railCards(tiles, devices));
  // The address whose Open button is in flight and the refusal of one open, named by its address so that one card's
  // state never shows in another's.
  let opening = $state<string | null>(null);
  let failure = $state<{ address: string; message: string } | null>(null);

  function toggle(): void {
    collapsed = !collapsed;
    saveRailCollapsed(collapsed);
  }

  /** Opens the device a "not open" card names; a refusal is shown in that card. */
  async function openCard(address: string): Promise<void> {
    opening = address;
    failure = null;
    try {
      await client.request("device.open", { address });
      onOpened();
    } catch (reason) {
      failure = { address, message: errorMessage(reason) };
    }
    opening = null;
  }
</script>

<aside class="rail" class:collapsed aria-label="Devices">
  <div class="rail-top">
    <button
      class="rail-collapse"
      aria-pressed={collapsed}
      aria-label={collapsed ? "Expand the device rail" : "Collapse the device rail"}
      title={collapsed ? "Show the device cards" : "Reduce the rail to its dots and names"}
      onclick={toggle}>≡</button
    >
    <button class="all-devices" onclick={() => (window.location.hash = "#/")}>All devices</button>
  </div>
  {#if collapsed}
    <div class="rail-strip">
      {#each cards as card (card.address)}
        <span class="strip-row" title={card.address}>
          <span class="dot" style:background={card.id === null ? "var(--text-dim)" : deviceColor(card.id)}></span>
          <span class="strip-name">{card.name}</span>
        </span>
      {/each}
    </div>
  {:else}
    <div class="rail-cards">
      {#each cards as card (card.address)}
        {#if card.open && card.id !== null}
          <!-- The key is the session id: a reopened device gets a new id and a fresh card. -->
          {#key card.id}
            <DeviceCard deviceId={card.id} address={card.address} rung={focusedAddress === card.address} />
          {/key}
        {:else}
          <section class="card closed" class:rung={focusedAddress === card.address} data-address={card.address} aria-label="Device {card.name}">
            <header class="cardhead">
              <span class="dot" style:background="var(--text-dim)"></span>
              <h2 title={card.address}>{card.name}</h2>
              <span class="spacer"></span>
              <button onclick={() => openCard(card.address)} disabled={opening === card.address}>Open</button>
            </header>
            {#if failure !== null && failure.address === card.address}
              <p role="alert">{failure.message}</p>
            {/if}
          </section>
        {/if}
      {/each}
    </div>
  {/if}
</aside>

<style>
  .rail {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    min-height: 0;
    min-width: 0;
    width: 17rem;
  }
  .rail.collapsed {
    width: 9rem;
  }
  .rail-top {
    display: flex;
    gap: var(--gap);
    flex: none;
  }
  .rail-top button {
    padding: 0.1rem 0.5rem;
    font-size: 0.85em;
  }
  .rail-collapse {
    flex: none;
  }
  .all-devices {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .rail-strip,
  .rail-cards {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
  }
  .strip-row {
    display: flex;
    align-items: center;
    gap: 0.35rem;
    flex: none;
    font-size: 0.8em;
  }
  .strip-name {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
  }
  .card {
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-left: 4px solid var(--text-dim);
    border-radius: var(--radius);
    padding: var(--pad);
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    flex: none;
  }
  .card.rung {
    box-shadow: 0 0 0 2px var(--text-dim);
  }
  .cardhead {
    display: flex;
    align-items: center;
    gap: 0.35rem;
  }
  .cardhead h2 {
    margin: 0;
    font-size: 0.95em;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    max-width: 100%;
  }
  .spacer {
    margin-left: auto;
  }
</style>