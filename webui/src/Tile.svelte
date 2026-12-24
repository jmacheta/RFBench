<script lang="ts">
  import { getContext, onDestroy, onMount, setContext, untrack } from "svelte";
  import type { JsonValue } from "./lib/panel";
  import type { Tile } from "./lib/layout";
  import TileHandle from "./TileHandle.svelte";
  import type { TileExports, TileOps } from "./tile_ops";
  import { outputOn } from "./lib/rail";
  import { deviceColor } from "./lib/name";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";
  import DeviceCard from "./DeviceCard.svelte";
  import { noDataText, offersOf, views, viewsFor } from "./lib/views";
  import { isStale } from "./lib/plot";
  import { viewComponents } from "./view_components";
  import type { DecodedFrame } from "./lib/protocol";
  import { measureOf } from "./lib/measure.svelte";
  import { unsuited } from "./lib/measure";
  import { dataKind } from "./lib/data_kind";
  import { csvPlan, exportFileName, processingLines, tileCsvText, touchstonePlan, touchstoneText, type CsvInput, type TouchstonePlan } from "./lib/export";
  import { downloadBlob } from "./lib/download";
  import { tilePngBlob } from "./lib/screenshot";

  // One tile of the workspace: a header with its controls, and the tile's view of the tile's stream. It holds a share
  // of its device's session for as long as it lives.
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
  // The device of a tile does not change while the component lives: the workspace keys its tiles by device and session id.
  // svelte-ignore state_referenced_locally
  const deviceId = sessionId;
  const session = pool.acquire(deviceId);
  // Only a tile draws frames; a card without one needs the values alone.
  onDestroy(session.showFrames());

  const schema = $derived(session.schema);
  const stream = $derived((schema?.streams ?? []).find((candidate) => candidate.id === tile.stream));
  const View = $derived(viewComponents[tile.view]);
  const accepted = $derived(schema !== null && stream !== undefined && viewsFor(schema, stream).some((view) => view.id === tile.view));
  const offers = $derived(schema === null ? [] : offersOf(schema));
  // A device with nothing to plot (a calibration module, a generator mode) shows its controls instead of a view.
  const plotless = $derived(schema !== null && offers.length === 0);
  const streamCount = $derived(schema?.streams?.length ?? 0);
  const computed = $derived(stream?.source === undefined ? "" : stream.id);

  // The server computes the streams of IQ only for who asks; this tile asks while it shows one.
  $effect(() => {
    if (computed !== "") {
      return untrack(() => session.showComputed(computed));
    }
  });

  // A tile whose stream and view its device no longer offers together (a new device, a mode change, a saved layout)
  // takes an offer of its stream, else one with its view, else the first offer.
  // A changed offer of the whole device first moves the tiles of the tab, so the tiles do not all take the same view.
  $effect(() => {
    const now = schema;
    if (now !== null && untrack(() => ops.onSchema(now))) {
      return;
    }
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

  // The calibration state of the tile's stream, from the frames' `uncalibrated` flag; the last frame itself is what
  // the export actions write out — the frame on screen.
  let uncalibrated = $state(false);
  let frame = $state<DecodedFrame | null>(null);
  $effect(() => {
    const id = tile.stream;
    uncalibrated = false;
    frame = null;
    return session.onFrame(id, (next) => {
      uncalibrated = next.header.uncalibrated;
      frame = next;
      dropUnsuited(id, next);
    });
  });

  /** Drops the measurement or marker kind the stream's data can no longer answer, as after a change to a zero span. */
  function dropUnsuited(id: string, next: DecodedFrame): void {
    const measure = measureOf(session);
    const patch = unsuited(measure.of(id), dataKind(schema, stream, next.header.x.unit ?? ""));
    if (patch !== null) {
      void measure.update(id, patch);
    }
  }

  const isVna = $derived(tile.view.startsWith("vna_"));
  const csvTile = $derived(tile.view === "trace" || tile.view.startsWith("iq_") || isVna);
  const touchstone = $derived<TouchstonePlan>(frame === null ? { kind: null, reason: null, reflection: "", leftOut: [] } : touchstonePlan(frame));
  // Why the Touchstone action cannot run: no frame, or a frame that fits no kind. Empty when it can run.
  const touchstoneReason = $derived(frame === null ? "no frame yet" : touchstone.kind === null ? (touchstone.reason ?? "the frame fits no kind") : "");
  const touchstoneTitle = $derived(
    touchstoneReason !== ""
      ? `Export Touchstone — ${touchstoneReason}`
      : touchstone.kind === "s1p" && touchstone.leftOut.length > 0
        ? `Export Touchstone (.s1p) — ${touchstone.leftOut.join(" and ")} ${touchstone.leftOut.length === 1 ? "is" : "are"} left out`
        : `Export Touchstone (.${touchstone.kind === "s2p" ? "s2p" : "s1p"})`,
  );

  // The tile's element, for the screenshot's canvases.
  let tileEl = $state<HTMLElement | null>(null);

  /** The CSV input of the frame on screen: the memories and the stream settings the export reads. */
  function csvInput(frame: DecodedFrame): CsvInput {
    const measure = measureOf(session);
    const memories: { slot: string; frame: DecodedFrame }[] = [];
    for (const slot of measure.shownSlots(tile.stream)) {
      const file = measure.fileOf(tile.stream, slot);
      if (file !== undefined) {
        memories.push({ slot, frame: file });
      }
    }
    const settings = measure.of(tile.stream);
    return {
      frame,
      device: session.deviceName,
      stream: tile.stream,
      view: tile.view,
      channels: stream?.channels ?? [],
      schema: session.schema,
      traces: settings.traces,
      hidden: measure.hidden[tile.stream] ?? [],
      memories,
      settings: tile.settings,
      unwrap: tile.settings.unwrap === true,
      timeDb: tile.settings.time_db === true && settings.time_domain?.mode === "bandpass",
      timeDistance: tile.settings.time_distance === true,
    };
  }

  // The CSV plan of the frame on screen: null without a frame or on a tile that exports none. The action disables
  // itself on its reason, which the wrapper's title shows and the button's label names for assistive technology.
  const csv = $derived(csvTile && frame !== null ? csvPlan(csvInput(frame)) : null);
  const csvReason = $derived(frame === null ? "no frame yet" : (csv?.reason ?? ""));
  const csvTitle = $derived(csvReason === "" ? "Export CSV" : `Export CSV — ${csvReason}`);
  const csvDisabled = $derived(csvReason !== "");

  /** The CSV of the frame on screen: the columns the tile draws under a comment block naming device, stream and time. */
  function exportCsv(): void {
    if (frame === null) {
      return;
    }
    downloadBlob(new Blob([tileCsvText(csvInput(frame))], { type: "text/csv" }), exportFileName(session.deviceName, tile.stream, frame.header.time, "csv"));
  }

  /** The Touchstone of the frame on screen: the raw complex data as layer 2 delivered it, .s1p or .s2p as the frame's channels allow, with the active processing named in its `!` header. */
  function exportTouchstone(): void {
    if (frame === null || touchstone.kind === null) {
      return;
    }
    const text = touchstoneText(frame, touchstone, session.deviceName, processingLines(measureOf(session).of(tile.stream), frame.header.provenance ?? {}));
    downloadBlob(new Blob([text], { type: "text/plain" }), exportFileName(session.deviceName, tile.stream, frame.header.time, touchstone.kind));
  }

  /** The tile's screenshot: its plot canvases with a header line and the readout corner's text, as a PNG. */
  async function exportPng(): Promise<void> {
    if (tileEl === null) {
      return;
    }
    const time = frame?.header.time ?? new Date().toISOString();
    const blob = await tilePngBlob(tileEl, { device: session.deviceName, stream: tile.stream, time });
    if (blob !== null) {
      downloadBlob(blob, exportFileName(session.deviceName, tile.stream, time, "png"));
    }
  }

  // No current data on the plot: nothing yet, or only what was swept before the last write.
  const outdated = $derived(frame === null || isStale(frame.header.settings_sequence, session.lastWriteSequence));

  // The views key their held axis ranges by their tile, so a remount (a group, another workspace tab) keeps them.
  // svelte-ignore state_referenced_locally
  setContext("tileId", tile.id);

  setContext<TileExports>("exports", {
    items: () => [
      ...(csvTile ? [{ label: "Export CSV", reason: csvDisabled ? csvReason : undefined, run: exportCsv }] : []),
      { label: "Save PNG", run: () => void exportPng() },
      ...ops.moves(),
    ],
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
  // While the popup is open the other devices' sessions are held, to leave out those with nothing to plot.
  let listedSessions = $state<Record<string, DeviceSession>>({});
  $effect(() => {
    if (!devPop) {
      return;
    }
    const ids = ops.devices.map((device) => device.id);
    untrack(() => (listedSessions = Object.fromEntries(ids.map((id) => [id, pool.acquire(id)]))));
  });
  const offered = $derived(
    ops.devices.filter((device) => {
      const listed = listedSessions[device.id]?.schema;
      return listed === undefined || listed === null || offersOf(listed).length > 0;
    }),
  );

  onDestroy(() => {
    window.removeEventListener("mousedown", onDocMousedown);
    window.removeEventListener("keydown", onDocKeydown);
  });

  let handle = $state<ReturnType<typeof TileHandle> | undefined>(undefined);

  /** Moves the focus to this tile when it is pressed or when focus enters it. */
  const focus = (): void => {
    if (!ops.focused) {
      ops.onFocus();
    }
  };
</script>

<section bind:this={tileEl} class="tile" class:focused={ops.focused} data-tile-id={tile.id} data-focused={ops.focused ? "true" : "false"} aria-label="Tile {ops.index}" onpointerdown={focus} onfocusin={focus}>
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <header class="thead" onpointerdown={ops.onDrag} oncontextmenu={(event) => handle?.open(event)}>
    <TileHandle bind:this={handle} {ops} />
    <span class="dot" title={session.deviceName} style:background={deviceColor(session.deviceId)}></span>
    {#if outputOn(schema, session.values)}
      <span class="output-mark" title="The generator output is on">output on</span>
    {/if}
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
          {#each offered as device (device.id)}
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
    {#if !plotless}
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
    {/if}
    {#if uncalibrated}
      <span class="uncal" title="The shown frame was measured without error correction">uncalibrated</span>
    {/if}
    {#if session.hasControl}
      <span class="in-control" title="You control {session.deviceName}">in control</span>
    {/if}
    <span class="spacer"></span>
    {#if csvTile}
      <!-- The title sits on the wrapper — a disabled button shows no tooltip of its own — and the label carries the reason, so assistive technology reads it. -->
      <span title={csvTitle}>
        <button
          data-offline
          aria-label={`Export CSV of tile ${ops.index}${csvReason === "" ? "" : ` — ${csvReason}`}`}
          disabled={csvDisabled}
          onclick={exportCsv}
        >
          CSV
        </button>
      </span>
    {/if}
    {#if isVna}
      <!-- The title sits on the wrapper: a disabled button shows no tooltip of its own; the label carries the reason, and the title the s1p note on what it leaves out. -->
      <span title={touchstoneTitle}>
        <button
          data-offline
          aria-label={`Export Touchstone of tile ${ops.index}${touchstone.kind === null ? ` — ${touchstoneReason}` : ""}`}
          disabled={touchstone.kind === null}
          onclick={exportTouchstone}
        >
          {touchstone.kind === null ? "TS" : touchstone.kind.toUpperCase()}
        </button>
      </span>
    {/if}
    {#if !plotless}
    <button data-offline aria-label={`Save PNG of tile ${ops.index}`} title="Save PNG" onclick={() => void exportPng()}>PNG</button>
    <button aria-label="Split tile {ops.index} side by side" title="Split side by side" onclick={() => ops.onSplit("row")}>⬌</button>
    <button aria-label="Split tile {ops.index} stacked" title="Split top and bottom" onclick={() => ops.onSplit("col")}>⬍</button>
    <button
      aria-label={ops.maximized ? `Restore tile ${ops.index}` : `Maximize tile ${ops.index}`}
      title={ops.maximized ? "Restore (Alt+M)" : "Maximize (Alt+M)"}
      aria-pressed={ops.maximized}
      onclick={ops.onMaximize}>⤢</button
    >
    {/if}
    <button aria-label="Close tile {ops.index}" title="Close tile" disabled={!ops.canClose} onclick={ops.onClose}>×</button>
  </header>
  <div class="tile-body">
    {#if session.error !== null}
      <p role="alert">{session.error}</p>
    {:else if schema === null}
      <p>Waiting for the device schema…</p>
    {:else if plotless}
      <div class="panel-only">
        <DeviceCard deviceId={session.deviceId} address={tile.device} rung={false} expanded />
      </div>
    {:else if stream === undefined}
      <p>No trace streams.</p>
    {:else if !accepted || View === undefined}
      <p>The view {tile.view} does not show the stream {stream.id}.</p>
    {:else}
      <!-- a view reads one stream; another one gets a fresh view, not the last stream's frame -->
      {#key stream.id}
        <View {session} {stream} settings={tile.settings} {onSettings} {scheme} view={tile.view} />
      {/key}
      {#if outdated}
        <!-- Appears after a second: a fast sweep shows no flicker. -->
        <div class="nodata" role="status" data-testid="no-data">
          <span>{noDataText(frame !== null, session.continuous, session.progress, session.busy !== null && session.busy.until === null ? session.busy.note : "")}</span>
          {#if session.progress !== null}
            <progress value={session.progress.fraction ?? undefined} max={1}></progress>
          {/if}
        </div>
      {/if}
    {/if}
  </div>
</section>

<style>
  .tile {
    container-type: inline-size;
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
  .tile-body {
    position: relative;
  }
  .nodata {
    position: absolute;
    top: 45%;
    left: 50%;
    transform: translate(-50%, -50%);
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 0.3rem;
    max-width: 90%;
    padding: 0.3rem 0.6rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    color: var(--text-dim);
    pointer-events: none;
    z-index: 5;
    animation: appear 0s linear 1s backwards;
  }
  @keyframes appear {
    from {
      visibility: hidden;
    }
  }
  .panel-only {
    flex: 1;
    min-height: 0;
    overflow: auto;
    display: flex;
    flex-direction: column;
    align-items: center;
    padding: 0.5rem;
  }
  .panel-only > :global(.card) {
    width: min(40rem, 100%);
  }
  .tile.focused {
    border-color: var(--accent);
    box-shadow: inset 0 0 0 2px var(--accent);
  }
  .output-mark {
    background: #b3261e;
    color: #fff;
    font-weight: 700;
    border-radius: var(--radius);
    padding: 0 0.3rem;
    white-space: nowrap;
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
    cursor: grab;
    user-select: none;
    touch-action: none;
    font-size: 0.85em;
  }
  .thead select {
    padding: 0.05rem 0.2rem;
    font-size: 0.9em;
    min-width: 6.5rem;
    max-width: 11rem;
  }
  /* The device list: a button wide enough for the instrument name, an ellipsis for a longer one and its full name on
     hover; the arrow makes it read as a list. */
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
  .spacer {
    margin-left: auto;
  }
  /* A narrow tile: the header takes a second line instead of squeezing the view select to its arrow. */
  @container (max-width: 30rem) {
    .thead {
      flex-wrap: wrap;
    }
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
