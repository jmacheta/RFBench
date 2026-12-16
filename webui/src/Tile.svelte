<script lang="ts">
  import { getContext, onDestroy, onMount } from "svelte";
  import type { JsonValue } from "./lib/panel";
  import type { Tile } from "./lib/layout";
  import type { TileOps } from "./tile_ops";
  import { deviceColor } from "./lib/name";
  import type { SessionPool } from "./lib/session.svelte";
  import { offersOf, views, viewsFor } from "./lib/views";
  import { viewComponents } from "./view_components";

  // One tile of the workspace (doc/webui.md#workspace): a header with its controls, and the tile's view of the tile's
  // stream. It holds a share of its device's session for as long as it lives.
  let {
    tile,
    scheme,
    ops,
    sessionId,
  }: {
    tile: Tile;
    scheme: "light" | "dark";
    ops: TileOps;
    sessionId: string;
  } = $props();

  const pool = getContext<SessionPool>("pool");
  // The device of a tile does not change while the component lives: the tree keys its tiles by device and session id.
  // svelte-ignore state_referenced_locally
  const deviceId = sessionId;
  const session = pool.acquire(deviceId);
  onDestroy(() => pool.release(deviceId));

  const schema = $derived(session.schema);
  const stream = $derived((schema?.streams ?? []).find((candidate) => candidate.id === tile.stream));
  const View = $derived(viewComponents[tile.view]);
  const accepted = $derived(schema !== null && stream !== undefined && viewsFor(schema, stream).some((view) => view.id === tile.view));
  const offers = $derived(schema === null ? [] : offersOf(schema));
  const streamCount = $derived(schema?.streams?.length ?? 0);

  // A tile whose stream and view its device no longer offers together (a new device, a mode change, a saved layout)
  // takes an offer of its stream, else one with its view, else the first offer.
  $effect(() => {
    if (schema !== null && !accepted && offers.length > 0) {
      const next = offers.find((offer) => offer.stream === tile.stream) ?? offers.find((offer) => offer.view === tile.view) ?? offers[0];
      ops.onPatch({ stream: next.stream, view: next.view });
    }
  });

  /**
   * The text of one choice in the view select: the view's label, and the stream's when the device has several.
   *
   * @param offer the (stream, view) pair
   *
   * @return the label
   */
  function offerLabel(offer: { stream: string; view: string }): string {
    const view = views.find((candidate) => candidate.id === offer.view)?.label ?? offer.view;
    const named = (schema?.streams ?? []).find((candidate) => candidate.id === offer.stream);
    return streamCount > 1 ? `${view} · ${named?.label || offer.stream}` : view;
  }

  /** Whether the tile's own (stream, view) is among the offers; a select needs the current value among its options. */
  const current = $derived(offers.some((offer) => offer.stream === tile.stream && offer.view === tile.view));

  // The calibration state of the tile's stream, from the frames' `uncalibrated` flag (doc/webui.md#vna-views).
  let uncalibrated = $state(false);
  $effect(() => {
    const id = tile.stream;
    uncalibrated = false;
    return session.onFrame(id, (frame) => {
      uncalibrated = frame.header.uncalibrated;
    });
  });

  const onSettings = (patch: Record<string, JsonValue>): void => ops.onPatch({ settings: { ...tile.settings, ...patch } });

  // The device list of the header: a button with the readable name (ellipsized, the full name on hover) whose popup
  // lists the open devices; a press outside it or Escape closes the popup, and Escape returns the focus to the button.
  let devPop = $state(false);
  let devBtn = $state<HTMLButtonElement | undefined>(undefined);
  const deviceName = $derived(ops.devices.find((candidate) => candidate.address === tile.device)?.name ?? session.deviceName);
  function onDocMousedown(event: MouseEvent): void {
    if (devPop && (!(event.target instanceof Element) || event.target.closest(".devlist") === null)) {
      devPop = false;
    }
  }
  // Escape closes the popup from anywhere and returns the focus to the button; it stops there, so a rail open behind
  // the popup does not hide as well.
  function onDocKeydown(event: KeyboardEvent): void {
    if (devPop && event.key === "Escape") {
      devPop = false;
      devBtn?.focus();
      event.stopImmediatePropagation();
    }
  }
  onMount(() => {
    window.addEventListener("mousedown", onDocMousedown);
    window.addEventListener("keydown", onDocKeydown);
  });
  onDestroy(() => {
    window.removeEventListener("mousedown", onDocMousedown);
    window.removeEventListener("keydown", onDocKeydown);
  });

  /** Moves the focus to this tile when it is pressed or when focus enters it. */
  const focus = (): void => {
    if (!ops.focused) {
      ops.onFocus();
    }
  };
</script>

<section class="tile" class:focused={ops.focused} data-tile-id={tile.id} data-focused={ops.focused ? "true" : "false"} aria-label="Tile {ops.index}" onpointerdown={focus} onfocusin={focus}>
  <header class="thead">
    <span class="index">{ops.index}</span>
    <span class="dot" title={session.deviceName} style:background={deviceColor(session.deviceId)}></span>
    <span class="devlist">
      <button
        class="devbtn"
        bind:this={devBtn}
        title={deviceName}
        data-address={tile.device}
        aria-label="Device of tile {ops.index}"
        aria-haspopup="listbox"
        aria-expanded={devPop}
        onfocus={ops.onDevices}
        onclick={() => (devPop = !devPop)}>
        <span class="devname">{deviceName}</span>
        <span class="devarrow" aria-hidden="true">▾</span>
      </button>
      {#if devPop}
        <span class="devpop" role="listbox" aria-label="Devices of tile {ops.index}">
          {#each ops.devices as device (device.id)}
            <button
              role="option"
              data-address={device.address}
              aria-selected={device.address === tile.device}
              title={device.name}
              onclick={() => {
                devPop = false;
                ops.onPatch({ device: device.address, stream: "" });
              }}>
              {device.name}
            </button>
          {/each}
          {#if !ops.devices.some((device) => device.address === tile.device)}
            <!-- The tile's own device when the list does not name it (a not-yet-listed open device). -->
            <button role="option" aria-selected="true" title={session.deviceName} onclick={() => (devPop = false)}>
              {session.deviceName}
            </button>
          {/if}
        </span>
      {/if}
    </span>
    <select
      aria-label="View of tile {ops.index}"
      value={`${tile.stream}|${tile.view}`}
      onchange={(event) => {
        const [streamId, viewId] = event.currentTarget.value.split("|");
        ops.onPatch({ stream: streamId, view: viewId, settings: {} });
      }}
    >
      {#if !current}
        <option value={`${tile.stream}|${tile.view}`}>{tile.view === "" ? "No view" : tile.view}</option>
      {/if}
      {#each offers as offer (`${offer.stream}|${offer.view}`)}
        <option value={`${offer.stream}|${offer.view}`}>{offerLabel(offer)}</option>
      {/each}
    </select>
    {#if uncalibrated}
      <span class="uncal" title="The shown frame was measured without error correction">uncalibrated</span>
    {/if}
    {#if session.hasControl}
      <span class="in-control" title="You control {session.deviceName}">in control</span>
    {/if}
    <span class="spacer"></span>
    <button aria-label="Split tile {ops.index} side by side" title="Split side by side" onclick={() => ops.onSplit("row")}>⬌</button>
    <button aria-label="Split tile {ops.index} stacked" title="Split top and bottom" onclick={() => ops.onSplit("col")}>⬍</button>
    <button
      aria-label={ops.maximized ? `Restore tile ${ops.index}` : `Maximize tile ${ops.index}`}
      title={ops.maximized ? "Restore (Alt+M)" : "Maximize (Alt+M)"}
      aria-pressed={ops.maximized}
      onclick={ops.onMaximize}>⤢</button
    >
    <button aria-label="Close tile {ops.index}" title="Close tile" disabled={!ops.canClose} onclick={ops.onClose}>×</button>
  </header>
  <div class="tile-body">
    {#if session.error !== null}
      <p role="alert">{session.error}</p>
    {:else if schema === null}
      <p>Waiting for the device schema…</p>
    {:else if stream === undefined}
      <p>No trace streams.</p>
    {:else if !accepted || View === undefined}
      <p>The view {tile.view} does not show the stream {stream.id}.</p>
    {:else}
      <View {session} {stream} settings={tile.settings} {onSettings} {scheme} view={tile.view} />
    {/if}
  </div>
</section>

<style>
  .tile {
    flex: 1;
    min-width: 0;
    min-height: 0;
    display: flex;
    flex-direction: column;
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    overflow: hidden;
  }
  .tile.focused {
    border-color: var(--accent);
    box-shadow: inset 0 0 0 2px var(--accent);
  }
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
  }
  .in-control {
    font-size: 0.75em;
    padding: 0 0.4em;
    border-radius: var(--radius);
    background: var(--accent);
    color: var(--surface);
  }
  .uncal {
    font-size: 0.75em;
    padding: 0 0.4em;
    border-radius: var(--radius);
    border: 1px solid var(--text-dim);
    color: var(--text-dim);
    white-space: nowrap;
  }
  .thead {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    padding: 0.15rem 0.3rem;
    background: var(--surface-2);
    flex: none;
    font-size: 0.85em;
  }
  .thead select {
    padding: 0.05rem 0.2rem;
    font-size: 0.9em;
    min-width: 0;
    max-width: 11rem;
  }
  /* The device list: a button wide enough for the instrument name, an ellipsis for a longer one and its full name on
     hover; the arrow makes it read as a list (doc/webui.md#workspace). */
  .devlist {
    position: relative;
    min-width: 0;
    display: flex;
  }
  .devbtn {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    max-width: 16rem;
    min-width: 0;
    padding: 0.05rem 0.3rem;
    font-size: 0.9em;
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
  .devpop {
    position: absolute;
    top: 100%;
    left: 0;
    z-index: 40;
    display: flex;
    flex-direction: column;
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    box-shadow: 2px 4px 10px rgb(0 0 0 / 0.3);
    min-width: 12rem;
    max-width: 16rem;
  }
  .devpop button {
    display: block;
    width: 100%;
    text-align: left;
    border: none;
    border-radius: 0;
    padding: 0.15rem 0.4rem;
    font-size: 0.9em;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .devpop button[aria-selected="true"] {
    color: var(--accent);
    font-weight: 600;
  }
  .thead button {
    padding: 0 0.4rem;
  }
  .index {
    color: var(--text-dim);
    font-size: 0.8em;
  }
  .spacer {
    margin-left: auto;
  }
  .tile-body {
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
    padding: var(--pad);
  }
</style>
