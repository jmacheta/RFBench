<script lang="ts">
  import DeviceCard from "./DeviceCard.svelte";
  import { errorMessage } from "./lib/format";
  import type { OpenDevice } from "./lib/devices";
  import type { Tile } from "./lib/layout";
  import { presets } from "./lib/layout";
  import { deviceColor } from "./lib/name";
  import { railCards } from "./lib/rail";
  import type { SchemeChoice } from "./lib/theme";
  import type { ProtocolClient } from "./lib/protocol";

  // The device panel: the General card (the colour scheme, the layout presets and the actions) over one card per open
  // device, and the "not open" cards of the active tab. Workspace places it; the tiles beside it are views only.
  let {
    tiles,
    devices,
    focusedAddress,
    client,
    onOpened,
    schemeChoice,
    onScheme,
    onPreset,
    onSaveDefault,
    onReset,
    onExport,
    onImport,
    notice,
    kind,
    layoutReady,
    pinned,
    onPin,
    collapsed,
    onCollapse,
    onClose,
  }: {
    tiles: Tile[];
    devices: OpenDevice[];
    focusedAddress: string | null;
    client: ProtocolClient;
    onOpened: () => void;
    schemeChoice: SchemeChoice;
    onScheme: (choice: SchemeChoice) => void;
    onPreset: (id: string) => void;
    onSaveDefault: () => void;
    onReset: () => void;
    onExport: () => void;
    onImport: (file: File) => void;
    notice: string | null;
    kind: string | null;
    layoutReady: boolean;
    pinned: boolean;
    onPin: () => void;
    collapsed: string[];
    onCollapse: (address: string) => void;
    onClose: () => void;
  } = $props();

  const scheme_choices: SchemeChoice[] = ["auto", "light", "dark"];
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
  let fileInput = $state<HTMLInputElement | null>(null);

  /** Escape hides an unpinned panel; a card with an open chip takes the key first (DeviceCard stops its propagation). */
  function onKeydown(event: KeyboardEvent): void {
    if (event.key === "Escape" && !pinned) {
      onClose();
    }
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

<svelte:window onkeydown={onKeydown} />

<aside class="rail" aria-label="Devices">
  <div class="rail-top">
    <button class="all-devices" onclick={() => (window.location.hash = "#/")}>All devices</button>
    <button aria-pressed={pinned} title={pinned ? "Let the panel lie over the plots" : "Keep the panel beside the plots"} onclick={onPin}>Pin</button>
    <button aria-label="Hide the device rail" title="Hide the panel" onclick={onClose}>×</button>
  </div>
  <div class="rail-cards">
    <section class="card general" data-address="general" aria-label="General">
      <header class="cardhead">
        <span class="dot" style:background="var(--accent)"></span>
        <h2>General</h2>
        <span class="spacer"></span>
      </header>
      <div class="prow">
        <span class="lab" id="scheme-label">Colour scheme</span>
        <span class="seg" role="group" aria-labelledby="scheme-label">
          {#each scheme_choices as choice (choice)}
            <button aria-pressed={schemeChoice === choice} onclick={() => onScheme(choice)}>
              {choice[0].toUpperCase() + choice.slice(1)}
            </button>
          {/each}
        </span>
      </div>
      <div class="subhead">Layout presets</div>
      <div class="bar">
        {#each presets as preset (preset.id)}
          <button aria-label={`Preset ${preset.label}`} title={`Preset ${preset.label}`} disabled={!layoutReady} onclick={() => onPreset(preset.id)}>
            {preset.label}
          </button>
        {/each}
      </div>
      <div class="bar">
        <button onclick={onSaveDefault} disabled={!layoutReady || kind === null} title="Keep this layout for devices of kind {kind ?? ''}">Save as default for this kind</button>
        <button onclick={onReset} disabled={!layoutReady || kind === null} title="Back to the default of this kind">Reset</button>
        <button onclick={onExport}>Export</button>
        <button onclick={() => fileInput?.click()}>Import</button>
        <input bind:this={fileInput} type="file" accept="application/json,.json" hidden aria-label="Layout file" onchange={(event) => {
          const file = event.currentTarget.files?.[0];
          event.currentTarget.value = "";
          if (file !== undefined) {
            onImport(file);
          }
        }} />
      </div>
      {#if notice !== null}
        <p class="notice" role="status">{notice}</p>
      {/if}
    </section>
    {#each cards as card (card.address)}
      {#if card.open && card.id !== null}
        <!-- The key is the session id: a reopened device gets a new id and a fresh card. -->
        {#key card.id}
          <DeviceCard deviceId={card.id} address={card.address} rung={focusedAddress === card.address} timeTile={timeTiles.get(card.address)}
            collapsed={collapsed.includes(card.address)} onCollapse={() => onCollapse(card.address)} />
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
</aside>

<style>
  .rail {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    min-height: 0;
    min-width: 0;
    width: 100%;
    background: var(--bg);
    box-shadow: 2px 0 12px rgb(0 0 0 / 0.35);
  }
  .rail-top {
    display: flex;
    gap: var(--gap);
    flex: none;
    padding: 0 0.45rem;
  }
  .rail-top button[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .rail-top button {
    padding: 0.1rem 0.5rem;
    font-size: 0.85em;
  }
  .all-devices {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .rail-cards {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    padding: 0 0.45rem 0.45rem;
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
  .card.general {
    border-left-color: var(--accent);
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
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
  }
  .prow {
    display: flex;
    align-items: center;
    gap: 0.45rem;
    min-height: 1.5rem;
  }
  .prow .lab {
    flex: 1 1 auto;
    color: var(--text-dim);
    font-size: 0.88em;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .seg {
    display: inline-flex;
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    overflow: hidden;
    flex: none;
  }
  .seg button {
    border: none;
    border-radius: 0;
    background: var(--surface);
    padding: 0.1rem 0.55rem;
    font-size: 0.85em;
  }
  .seg button + button {
    border-left: var(--border-w) solid var(--border);
  }
  .seg button[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .subhead {
    font-size: 0.76em;
    letter-spacing: 0.06em;
    text-transform: uppercase;
    color: var(--text-dim);
    margin: 0.3rem 0 0;
  }
  .bar {
    display: flex;
    flex-wrap: wrap;
    gap: 0.25rem;
    align-items: center;
  }
  .bar button {
    padding: 0.1rem 0.5rem;
    font-size: 0.85em;
  }
  .notice {
    margin: 0;
    color: var(--text-dim);
    font-size: 0.85em;
  }
</style>