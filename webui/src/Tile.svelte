<script lang="ts">
  import { levelBadge } from "./lib/level";
  import { getContext, onDestroy, onMount, setContext, untrack } from "svelte";
  import type { JsonValue } from "./lib/panel";
  import type { Tile } from "./lib/layout";
  import TileHandle from "./TileHandle.svelte";
  import type { TileExports, TileOps, TileTools } from "./tile_ops";
  import Popup from "./Popup.svelte";
  import { outputOn } from "./lib/rail";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";
  import { noDataText, offersOf, views, viewsFor } from "./lib/views";
  import { isStale } from "./lib/plot";
  import { viewComponents } from "./view_components";
  import type { DecodedFrame } from "./lib/protocol";
  import { measureOf } from "./lib/measure.svelte";
  import { unsuited } from "./lib/measure";
  import { dataKind } from "./lib/data_kind";
  import { csvPlan, exportFileName, processingLines, tileCsvText, touchstonePlan, touchstoneText, type CsvInput, type TouchstonePlan } from "./lib/export";
  import { downloadBlob } from "./lib/download";
  import { pictureBlob, type TilePicture } from "./lib/picture";

  // One tile of the workspace: a header with its controls, and the tile's view of the tile's stream. It holds a share
  // of its device's session for as long as it lives.
  let {
    tile,
    scheme,
    ops,
    sessionId,
    color,
  }: {
    tile: Tile;
    scheme: "light" | "dark";
    ops: TileOps;
    sessionId: string;
    color: string; // the device's, as on its card in the panel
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

  const level = $derived(levelBadge(session.level, tile.stream));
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

  /** What the tile shows, for a picture of it; null while it has no data. */
  function picture(): TilePicture | null {
    const drawn = viewTools?.picture() ?? null;
    if (drawn === null || schema === null) {
      return null;
    }
    const view = views.find((candidate) => candidate.id === tile.view)?.label ?? tile.view;
    return { ...drawn, title: `${drawn.subject} ${view}`.trim(), device: session.deviceName, schema, values: session.values };
  }
  // svelte-ignore state_referenced_locally
  onDestroy(ops.onPicture(picture));

  /** The picture of the tile as a PNG, everything that was measured in it. */
  async function exportPng(): Promise<void> {
    const time = picture()?.frame.header.time;
    const blob = time === undefined ? null : await pictureBlob(() => [picture()!], session.client.server);
    if (time !== undefined && blob !== null) {
      downloadBlob(blob, exportFileName(session.deviceName, tile.stream, time, "png"));
    }
  }

  // No current data on the plot: nothing yet, or only what was swept before the last write.
  const outdated = $derived(frame === null || isStale(frame.header.settings_sequence, session.lastWriteSequence));

  // The views key their held axis ranges by their tile, so a remount (a group, another workspace tab) keeps them.
  // svelte-ignore state_referenced_locally
  setContext("tileId", tile.id);

  // What the view of this tile adds to the tool row; a fresh view sets it before the old one takes its own back.
  let viewTools = $state.raw<TileTools | null>(null);

  setContext<TileExports>("exports", {
    tools: (tools) => {
      viewTools = tools;
      return () => {
        if (viewTools === tools) {
          viewTools = null;
        }
      };
    },
  });

  const onSettings = (patch: Record<string, JsonValue>): void => ops.onPatch({ settings: { ...tile.settings, ...patch } });

  // The device list of the header: a button with the readable name (ellipsized, the full name on hover) whose popup
  // lists the open devices; a press outside it or Escape closes the popup, and Escape returns the focus to the button.
  let devPop = $state(false);
  let devBtn = $state<HTMLButtonElement | undefined>(undefined);
  const deviceName = $derived(ops.devices.find((candidate) => candidate.address === tile.device)?.name ?? session.deviceName);
  // The row has room for the model; the serial stands beside it only where two open devices share the model.
  const shortName = $derived.by(() => {
    const model = deviceName.split(" · ")[0];
    return ops.devices.filter((device) => device.name.split(" · ")[0] === model).length > 1 ? deviceName : model;
  });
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
  // The markers, traces, limits and measurement an earlier page left on this device, once its streams are known.
  $effect(() => {
    if (session.schema !== null && session.listed !== null) {
      untrack(() => void measureOf(session).restore());
    }
  });
  // While the popup is open the other devices' sessions are held, to leave out those with nothing to plot.
  let listedSessions = $state<Record<string, DeviceSession>>({});
  $effect(() => {
    if (!devPop) {
      return;
    }
    untrack(() => ops.onFind());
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

{#snippet exports(close: () => void)}
  {#if csvTile}
    <!-- The title sits on the wrapper — a disabled button shows no tooltip of its own — and the label carries the reason, so assistive technology reads it. -->
    <span title={csvTitle}>
      <button data-offline aria-label={`Export CSV of tile ${ops.index}${csvReason === "" ? "" : ` — ${csvReason}`}`} disabled={csvDisabled} onclick={() => { close(); exportCsv(); }}>CSV</button>
    </span>
  {/if}
  {#if isVna}
    <!-- The title sits on the wrapper: a disabled button shows no tooltip of its own; the label carries the reason, and the title the s1p note on what it leaves out. -->
    <span title={touchstoneTitle}>
      <button data-offline aria-label={`Export Touchstone of tile ${ops.index}${touchstone.kind === null ? ` — ${touchstoneReason}` : ""}`} disabled={touchstone.kind === null} onclick={() => { close(); exportTouchstone(); }}>
        {touchstone.kind === null ? "Touchstone" : `Touchstone (.${touchstone.kind})`}
      </button>
    </span>
  {/if}
  <button data-offline aria-label={`Save PNG of tile ${ops.index}`} disabled={frame === null} title={frame === null ? "No data yet" : undefined} onclick={() => { close(); void exportPng(); }}>PNG picture</button>
{/snippet}

<section class="tile" class:focused={ops.focused} class:many={ops.canClose} data-tile-id={tile.id} data-focused={ops.focused ? "true" : "false"} aria-label="Tile {ops.index}" onpointerdown={focus} onfocusin={focus}>
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <header class="thead" onpointerdown={ops.onDrag} oncontextmenu={(event) => handle?.open(event)}>
    <TileHandle bind:this={handle} {ops} />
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
        <span class="device-mark" style:background={color} aria-hidden="true"></span>
        {#if ops.named}
          <span class="devname">{shortName}</span>
        {/if}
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
          {#each ops.found as device (device.address)}
            <button
              role="option"
              data-address={device.address}
              aria-selected="false"
              title="Opens {device.name} and shows it here"
              onclick={() => {
                devPop = false;
                ops.onShow(device.address);
              }}>
              {device.name} <small>(not open)</small>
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
    {#if level === "calibrated"}
      <span class="uncal calibrated" title="The levels are calibrated to dBm">calibrated</span>
    {:else if level === "outside"}
      <span class="uncal" title="The calibration does not cover what is shown">dBFS: outside calibration</span>
    {/if}
    {#if uncalibrated}
      <span class="uncal" title="The shown frame was measured without error correction">uncalibrated</span>
    {/if}
    <span class="right">
    {#if viewTools?.controls !== undefined && !plotless}
      <span class="view-tools">{@render viewTools.controls()}</span>
      {#if viewTools.extra !== undefined}
        <span class="view-tools wide-only">{@render viewTools.extra()}</span>
      {/if}
    {/if}
    {#if !plotless}
      <span class="wide-only">
        <Popup offline label="Export tile {ops.index}" name="Export tile {ops.index}" text="Export ▾">
          {#snippet children(close)}
            {@render exports(close)}
          {/snippet}
        </Popup>
      </span>
    {/if}
    <Popup offline label="More for tile {ops.index}" name="More for tile {ops.index}" text="⋯">
      {#snippet children(close)}
        {#if !plotless}
          {#each viewTools?.menu() ?? [] as item (item.label)}
            <button onclick={() => { close(); item.run(); }}>{item.label}</button>
          {/each}
          <button aria-label="Split tile {ops.index} side by side" onclick={() => { close(); ops.onSplit("row"); }}>Split side by side</button>
          <button aria-label="Split tile {ops.index} stacked" onclick={() => { close(); ops.onSplit("col"); }}>Split top and bottom</button>
          <button aria-label={ops.maximized ? `Restore tile ${ops.index}` : `Maximize tile ${ops.index}`} title="Alt+M" onclick={() => { close(); ops.onMaximize(); }}>{ops.maximized ? "Restore" : "Maximize"}</button>
          <hr />
          {#if viewTools?.extra !== undefined}
            <span class="view-tools narrow-only">{@render viewTools.extra()}<hr /></span>
          {/if}
          <!-- A narrow tile has no Export key: its entries are here. -->
          <span class="narrow-only">{@render exports(close)}<hr /></span>
        {/if}
        <button aria-label="Close tile {ops.index}" disabled={!ops.canClose} onclick={() => { close(); ops.onClose(); }}>Close tile</button>
      {/snippet}
    </Popup>
    </span>
  </header>
  <div class="tile-body">
    {#if session.error !== null}
      <p role="alert">{session.error}</p>
    {:else if schema === null}
      <p>Waiting for the device schema…</p>
    {:else if plotless}
      <p class="panel-only">No data to plot: the controls of {session.deviceName} are in the device panel.</p>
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
    margin: auto;
    padding: 0.5rem;
    color: var(--text-dim);
    text-align: center;
  }
  /* Which tile the keys act on: said only where there is another one. */
  .tile.focused.many {
    border-color: var(--accent);
  }
  .narrow-only,
  .view-tools.narrow-only {
    display: none;
  }
  /* One row from two plots side by side up: the device name gives way. */
  @container (width >= 480px) {
    .tile .thead,
    .tile .right,
    .tile .view-tools {
      flex-wrap: nowrap;
    }
    .tile .devlist {
      flex: 0 1 auto;
      min-width: 3rem;
    }
  }
  @container (width < 640px) {
    .wide-only,
    .view-tools.wide-only {
      display: none;
    }
    .narrow-only,
    .view-tools.narrow-only {
      display: contents;
    }
  }
  .output-mark {
    background: #b3261e;
    color: #fff;
    font-size: var(--t-s);
    font-weight: 700;
    border-radius: var(--radius);
    padding: 0 6px;
    white-space: nowrap;
  }
  .uncal {
    font-size: var(--t-s);
    padding: 0 6px;
    border-radius: var(--radius);
    background: color-mix(in srgb, var(--warn) 12%, transparent);
    color: var(--warn);
    white-space: nowrap;
  }
  .uncal.calibrated {
    background: color-mix(in srgb, var(--ok) 12%, transparent);
    color: var(--ok);
  }
  /* One tool row: the device name gives way first; where the tools still do not fit, they take a row of their own. */
  .thead {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--gap);
    min-height: 36px;
    padding: var(--gap) var(--pad);
    border-bottom: var(--border-w) solid var(--border);
    flex: none;
    cursor: grab;
    user-select: none;
    touch-action: none;
  }
  .right {
    display: flex;
    flex-wrap: wrap;
    justify-content: flex-end;
    align-items: center;
    gap: var(--gap);
    margin-left: auto;
  }
  .thead select {
    field-sizing: content;
    max-width: 16rem;
    padding: 2px 22px 2px 6px;
    border-color: transparent;
    background-color: transparent;
    font-weight: 600;
  }
  .thead select:hover {
    background-color: var(--surface-2);
  }
  .view-tools {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--pad);
  }
  .view-tools :global(label) {
    display: flex;
    align-items: center;
    gap: var(--gap);
    color: var(--text-dim);
    white-space: nowrap;
  }
  .view-tools :global(select) {
    color: var(--text);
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
    box-shadow: var(--shadow);
    min-width: 12rem;
    max-width: 24rem;
  }
  .devpop button {
    display: block;
    width: 100%;
    text-align: left;
    border: none;
    border-radius: 0;
    padding: 4px 8px;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .devpop button[aria-selected="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .tile-body {
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
    padding: 4px 8px 6px;
  }
</style>
