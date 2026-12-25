<script lang="ts">
  import DeviceCard from "./DeviceCard.svelte";
  import { errorMessage } from "./lib/format";
  import type { OpenDevice } from "./lib/devices";
  import type { Tile } from "./lib/layout";
  import { railCards } from "./lib/rail";
  import { colorOf, seenNames } from "./lib/workspace_store";
  import type { ProtocolClient } from "./lib/protocol";

  // The device panel: one card per open device, the focused one unfolded and the others a line each, then the "not open"
  // cards of the active tab. Workspace places it beside the tiles; the tiles are views only.
  let {
    tiles,
    devices,
    focusedAddress,
    focusedStream,
    client,
    onOpened,
    folds,
    onFold,
    onClose,
  }: {
    tiles: Tile[];
    devices: OpenDevice[];
    focusedAddress: string | null;
    focusedStream: string;
    client: ProtocolClient;
    onOpened: () => void;
    folds: Record<string, boolean>;
    onFold: (address: string, folded: boolean) => void;
    onClose: () => void;
  } = $props();

  let cards = $derived(railCards(tiles, devices));
  // The device's first Time domain tile, by address: its Distance switch and channel decide the unit and the distance
  // rule the card's time boxes are typed in.
  const timeTiles = $derived.by(() => {
    const out = new Map<string, Tile>();
    for (const tile of tiles) {
      if (tile.view === "vna_time" && !out.has(tile.device)) {
        out.set(tile.device, tile); // the first in reading order
      }
    }
    return out;
  });
  // The address whose Open button is in flight and the refusal of one open, named by its address so that one card's
  // state never shows in another's.
  let opening = $state<string | null>(null);
  let failure = $state<{ address: string; message: string } | null>(null);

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

<aside class="rail" aria-label="Devices">
  <div class="rail-top">
    <h2>Controls</h2>
    <button class="quiet" aria-label="Hide the device rail" title="Collapse the panel" onclick={onClose}>«</button>
  </div>
  <div class="rail-cards">
    {#each cards as card (card.address)}
      {#if card.open && card.id !== null}
        {@const folded = folds[card.address] ?? (focusedAddress !== null && focusedAddress !== card.address)}
        <!-- The key is the session id: a reopened device gets a new id and a fresh card. -->
        {#key card.id}
          <DeviceCard deviceId={card.id} address={card.address} rung={focusedAddress === card.address} focusedStream={focusedAddress === card.address ? focusedStream : ""} timeTile={timeTiles.get(card.address)}
            color={colorOf(card.address, devices)} collapsed={folded} onCollapse={() => onFold(card.address, !folded)} />
        {/key}
      {:else}
        <section class="card closed" class:rung={focusedAddress === card.address} data-address={card.address} aria-label="Device {card.name}">
          <header class="cardhead">
            <span class="dot" style:background="var(--text-dim)"></span>
            <h2 title={card.address}>{seenNames[card.address] ?? card.name}</h2>
            <button onclick={() => openCard(card.address)} disabled={opening === card.address}>Open</button>
          </header>
          {#if failure !== null && failure.address === card.address}
            <p role="alert">{failure.message}</p>
          {/if}
        </section>
      {/if}
    {/each}
  </div>
</aside>

<style>
  .rail {
    display: flex;
    flex-direction: column;
    min-height: 0;
    min-width: 0;
    width: 100%;
    background: var(--surface);
    border-right: var(--border-w) solid var(--border);
  }
  .rail-top {
    display: flex;
    align-items: center;
    justify-content: space-between;
    flex: none;
    padding: var(--gap) var(--pad) var(--gap) 12px;
    border-bottom: var(--border-w) solid var(--border);
  }
  .rail-top h2 {
    margin: 0;
    font-size: var(--t-s);
    color: var(--text-dim);
  }
  .rail-cards {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    display: flex;
    flex-direction: column;
    gap: var(--pad);
    background: var(--bg);
  }
  .card {
    background: var(--surface);
    border-bottom: var(--border-w) solid var(--border);
    border-left: 4px solid var(--border-control);
    padding: var(--pad) var(--pad) var(--pad) 9px;
    flex: none;
  }
  .card.rung {
    border-left-color: var(--text-dim);
  }
  .cardhead {
    display: flex;
    align-items: center;
    gap: var(--pad);
  }
  .cardhead h2 {
    flex: 1;
    margin: 0;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .dot {
    flex: none;
    width: 8px;
    height: 8px;
    border-radius: 50%;
  }
</style>
