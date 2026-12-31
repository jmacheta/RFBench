<script lang="ts">
  import { levelBadge } from "./lib/level";
  import { getContext, onDestroy, setContext, untrack } from "svelte";
  import type { JsonValue } from "./lib/panel";
  import type { Tile } from "./lib/layout";
  import TileHandle from "./TileHandle.svelte";
  import type { TileExports, TileOps, TileTools } from "./tile_ops";
  import Popup from "./Popup.svelte";
  import { outputOn } from "./lib/rail";
  import type { SessionPool } from "./lib/session.svelte";
  import { baseStream, dataOf, isRunStream, noDataText, offersOf, runStream, viewLabel, views, viewsFor } from "./lib/views";
  import type { ViewId } from "./lib/views";
  import { isStale } from "./lib/plot";
  import { viewComponents } from "./view_components";
  import type { DecodedFrame } from "./lib/protocol";
  import { measureOf } from "./lib/measure.svelte";
    import RunStrip from "./RunStrip.svelte";
  import { time_defaults, unsuited } from "./lib/measure";
  import { dataKind } from "./lib/data_kind";
  import { all_channels, tileChannels, viewFits } from "./lib/vna";
  import { exportFileName, processingLines, tileCsvText, touchstoneText, type CsvInput } from "./lib/export";
  import { csvState, touchstoneState } from "./lib/tile_export";
  import DevicePicker from "./DevicePicker.svelte";
  import { forgetRanges } from "./lib/axis";
  import { downloadBlob } from "./lib/download";
  import type { TilePicture } from "./lib/picture";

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
    color: string;
  } = $props();

  const pool = getContext<SessionPool>("pool");
  // The device of a tile does not change while the component lives: the workspace keys its tiles by device and session id.
  // svelte-ignore state_referenced_locally
  const deviceId = sessionId;
  const session = pool.acquire(deviceId);
  // Only a tile draws frames; a card alone needs the values.
  onDestroy(session.showFrames());

  const schema = $derived(session.schema);
  const stream = $derived((schema?.streams ?? []).find((candidate) => candidate.id === tile.stream));
  const View = $derived(viewComponents[tile.view as ViewId]);
  const accepted = $derived(schema !== null && stream !== undefined && viewsFor(schema, stream).some((view) => view.id === tile.view));
  const offers = $derived(schema === null ? [] : offersOf(schema));
  const isVna = $derived(tile.view.startsWith("vna_"));
  const channels = $derived(stream?.channels ?? []);
  const channel = $derived.by(() => {
    const shown = tileChannels(tile.view, tile.settings, channels);
    return shown.length > 1 ? all_channels : (shown[0] ?? "");
  });
  const fitting = $derived(isVna ? offers.filter((offer) => viewFits(offer.view, channel)) : offers.filter((offer) => dataOf(offer.view) === dataOf(tile.view)));
  const both = $derived(!isVna && new Set(offers.map((offer) => dataOf(offer.view))).size > 1);
  const plotless = $derived(schema !== null && offers.length === 0);
  const streamCount = $derived((schema?.streams ?? []).filter((candidate) => !isRunStream(schema, candidate.id)).length);
  const result = $derived(runStream(schema, tile.stream));
  const onResult = $derived(isRunStream(schema, tile.stream));
  const hasRun = $derived(result !== "" && (session.runs.status !== null || session.runs.plan !== null));
  const computed = $derived(stream?.source === undefined ? "" : stream.id);

  // The server computes the streams of IQ only for who asks.
  $effect(() => {
    if (computed !== "") {
      return untrack(() => session.showComputed(computed));
    }
  });

  $effect(() => {
    const now = schema;
    if (now !== null && untrack(() => ops.onSchema(now))) {
      return;
    }
    if (accepted && isVna && !viewFits(tile.view, channel)) {
      ops.onPatch({ view: "vna_logmag" });
    }
    if (schema !== null && !accepted && offers.length > 0) {
      const next = offers.find((offer) => offer.stream === tile.stream) ?? offers.find((offer) => offer.view === tile.view) ?? offers[0];
      ops.onPatch({ stream: next.stream, view: next.view });
    }
  });

  function pickChannel(id: string): void {
    ops.onPatch({ view: viewFits(tile.view, id) ? tile.view : "vna_logmag", settings: { ...tile.settings, channel: id } });
  }

  function pickData(data: string): void {
    const next = offers.find((offer) => dataOf(offer.view) === data);
    if (next !== undefined) {
      ops.onPatch({ ...next, settings: {} });
    }
  }

  /** The S-parameter stays when the format changes. */
  function pickView(streamId: string, view: string): void {
    ops.onPatch({ stream: streamId, view, settings: isVna && view.startsWith("vna_") ? { channel } : {} });
    const measure = measureOf(session);
    const time = measure.of(streamId).time_domain ?? time_defaults;
    if (view === "vna_time" && time.mode === "off") {
      void measure.update(streamId, { time_domain: { ...time, mode: "bandpass" } });
    }
  }

  function offerLabel(offer: { stream: string; view: string }): string {
    const view = views.find((candidate) => candidate.id === offer.view)?.label ?? offer.view;
    const named = (schema?.streams ?? []).find((candidate) => candidate.id === offer.stream);
    const stream = named?.label || offer.stream;
    return streamCount > 1 && stream !== view ? `${view} · ${stream}` : view;
  }

  /** The result stands in the view list as its base. */
  const listed = $derived(onResult ? baseStream(schema, tile.stream) : tile.stream);
  const current = $derived(offers.some((offer) => offer.stream === listed && offer.view === tile.view));

  function showStream(stream: string): void {
    if (stream !== tile.stream) {
      ops.onPatch({ stream, view: "trace", settings: {} });
    }
  }

  // A start from this page shows its result where the live trace was.
  // svelte-ignore state_referenced_locally
  let runsSeen = session.runStarts;
  $effect(() => {
    if (session.runStarts !== runsSeen) {
      runsSeen = session.runStarts;
      untrack(() => {
        if (result !== "" && tile.view === "trace") {
          showStream(result);
        }
      });
    }
  });

  const level = $derived(levelBadge(session.level, tile.stream));
  let uncalibrated = $state(false);
  let frame = $state.raw<DecodedFrame | null>(null);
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

  function dropUnsuited(id: string, next: DecodedFrame): void {
    const measure = measureOf(session);
    const patch = unsuited(measure.methods, measure.of(id), dataKind(schema, stream, next.header.x.unit ?? ""));
    if (patch !== null) {
      void measure.update(id, patch);
    }
  }

  // A fresh view sets it before the old one takes its own back.
  let viewTools = $state.raw<TileTools | null>(null);
  const csvTile = $derived(viewTools?.csv !== undefined || tile.view === "trace" || tile.view.startsWith("iq_") || isVna);
  const touchstone = $derived(touchstoneState(frame));

  function csvInput(frame: DecodedFrame): CsvInput {
    const measure = measureOf(session);
    const settings = measure.of(tile.stream);
    return {
      frame,
      device: session.deviceName,
      stream: tile.stream,
      view: tile.view,
      channels: stream?.channels ?? [],
      traces: settings.traces,
      hidden: measure.hidden[tile.stream] ?? [],
      memories: measure.memory.of(tile.stream),
      settings: tile.settings,
      unwrap: tile.settings.unwrap === true,
      timeDb: tile.settings.time_db === true && settings.time_domain?.mode === "bandpass",
      timeDistance: tile.settings.time_distance === true,
    };
  }

  const csv = $derived(csvState(csvTile && frame !== null ? csvInput(frame) : null));

  function exportCsv(): void {
    if (frame === null) {
      return;
    }
    const own = viewTools?.csv?.();
    downloadBlob(new Blob([own ?? tileCsvText(csvInput(frame))], { type: "text/csv" }), exportFileName(session.deviceName, tile.stream, frame.header.time, "csv"));
  }

  function exportTouchstone(): void {
    const { plan } = touchstone;
    if (frame === null || plan.kind === null) {
      return;
    }
    const text = touchstoneText(frame, plan, session.deviceName, processingLines(measureOf(session).of(tile.stream), frame.header.provenance ?? {}, plan.kind === "s2p" ? (stream?.channels ?? []) : [plan.reflection]));
    downloadBlob(new Blob([text], { type: "text/plain" }), exportFileName(session.deviceName, tile.stream, frame.header.time, plan.kind));
  }

  function picture(): TilePicture | null {
    const drawn = viewTools?.picture() ?? null;
    if (drawn === null || schema === null) {
      return null;
    }
    const view = views.find((candidate) => candidate.id === tile.view)?.label ?? tile.view;
    return { ...drawn, id: tile.id, title: `${drawn.subject} ${view}`.trim(), device: session.deviceName, schema, values: session.values };
  }
  // svelte-ignore state_referenced_locally
  onDestroy(ops.onPicture(picture));

  // Nothing yet, or only what was swept before the last write.
  // A result is never outdated by a write, and it stands before its first sweep.
  const outdated = $derived(onResult ? frame === null && !hasRun : frame === null || isStale(frame.header.settings_sequence, session.lastWriteSequence));

  // The views key their held axis ranges by their tile, so a remount (a group, another workspace tab) keeps them.
  // svelte-ignore state_referenced_locally
  setContext("tileId", tile.id);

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

  // The view itself starts over with `session.freshStarts` below.
  // svelte-ignore state_referenced_locally
  let startsSeen = session.freshStarts;
  $effect(() => {
    if (session.freshStarts !== startsSeen) {
      startsSeen = session.freshStarts;
      forgetRanges(tile.id);
      untrack(() => onSettings({ ranges: {}, autoscale: false }));
    }
  });

  const onSettings = (patch: Record<string, JsonValue>): void => ops.onPatch({ settings: { ...tile.settings, ...patch } });

  $effect(() => {
    if (session.schema !== null && session.listed !== null) {
      untrack(() => void measureOf(session).restore());
    }
  });
  let handle = $state<ReturnType<typeof TileHandle> | undefined>(undefined);

  const focus = (): void => {
    if (!ops.focused) {
      ops.onFocus();
    }
  };
</script>

{#snippet exports(close: () => void)}
  {#if csvTile}
    <!-- A disabled button shows no tooltip of its own. -->
    <span title={csv.title}>
      <button data-offline aria-label={`Export CSV of tile ${ops.index}${csv.reason === "" ? "" : ` — ${csv.reason}`}`} disabled={csv.reason !== ""} onclick={() => { close(); exportCsv(); }}>CSV</button>
    </span>
  {/if}
  {#if isVna}
    <!-- A disabled button shows no tooltip of its own. -->
    <span title={touchstone.title}>
      <button data-offline aria-label={`Export Touchstone of tile ${ops.index}${touchstone.reason === "" ? "" : ` — ${touchstone.reason}`}`} disabled={touchstone.plan.kind === null} onclick={() => { close(); exportTouchstone(); }}>
        {touchstone.plan.kind === null ? "Touchstone" : `Touchstone (.${touchstone.plan.kind})`}
      </button>
    </span>
  {/if}
  <button data-offline aria-label={`Export PNG of tile ${ops.index}`} disabled={frame === null} title={frame === null ? "No data yet" : undefined} onclick={() => { close(); ops.onExport(); }}>PNG…</button>
{/snippet}

<section class="tile" class:focused={ops.focused} class:many={ops.canClose} data-tile-id={tile.id} data-focused={ops.focused ? "true" : "false"} aria-label="Tile {ops.index}" onpointerdown={focus} onfocusin={focus}>
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <header class="thead" onpointerdown={ops.onDrag} oncontextmenu={(event) => handle?.open(event)}>
    <TileHandle bind:this={handle} {ops} />
    {#if outputOn(schema, session.values)}
      <span class="output-mark" title="The generator output is on">output on</span>
    {/if}
    <DevicePicker {ops} address={tile.device} {session} {color} />
    {#if isVna && !plotless}
      <select aria-label="Channel" value={channel} onchange={(event) => pickChannel(event.currentTarget.value)}>
        {#each channels as id (id)}
          <option value={id}>{id.toUpperCase()}</option>
        {/each}
        {#if channels.length > 1}
          <option value={all_channels}>All</option>
        {/if}
      </select>
    {:else if both && !plotless}
      <select aria-label="Data of tile {ops.index}" value={dataOf(tile.view)} onchange={(event) => pickData(event.currentTarget.value)}>
        <option value="spectrum">Spectrum</option>
        <option value="iq">IQ</option>
      </select>
    {/if}
    {#if !plotless}
    <select
      aria-label="View of tile {ops.index}"
      value={`${listed}|${tile.view}`}
      onchange={(event) => {
        const [streamId, viewId] = event.currentTarget.value.split("|");
        pickView(streamId, viewId);
      }}
    >
      {#if !current}
        <option value={`${listed}|${tile.view}`}>{tile.view === "" ? "No view" : tile.view}</option>
      {/if}
      {#each fitting as offer (`${offer.stream}|${offer.view}`)}
        <option value={`${offer.stream}|${offer.view}`}>{offerLabel(offer)}</option>
      {/each}
    </select>
    {/if}
    {#if !plotless && result !== "" && (hasRun || onResult)}
      <span class="segmented" role="group" aria-label="Data of tile {ops.index}">
        <button aria-pressed={!onResult} onclick={() => showStream(baseStream(schema, tile.stream))}>Live</button>
        <button aria-pressed={onResult} onclick={() => showStream(result)}>Result</button>
      </span>
    {/if}
    {#if level === "calibrated"}
      <span class="uncal calibrated" title="Levels in dBm">calibrated</span>
    {:else if level === "outside"}
      <span class="uncal" title="Outside the calibrated range">dBFS: outside calibration</span>
    {/if}
    {#if uncalibrated}
      <span class="uncal" title="No error correction applied">uncalibrated</span>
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
          <!-- A narrow tile has no Export key. -->
          <span class="narrow-only">{@render exports(close)}<hr /></span>
        {/if}
        <button aria-label="Close tile {ops.index}" disabled={!ops.canClose} onclick={() => { close(); ops.onClose(); }}>Close tile</button>
      {/snippet}
    </Popup>
    </span>
  </header>
  {#if hasRun && !plotless}
    <RunStrip {session} stream={tile.stream} onResult={() => showStream(result)} />
  {/if}
  <div class="tile-body">
    {#if session.error !== null}
      <p role="alert">{session.error}</p>
    {:else if schema === null}
      <p>Loading…</p>
    {:else if plotless}
      <p class="panel-only">No plot for this device</p>
    {:else if stream === undefined}
      <p>Nothing to plot</p>
    {:else if !accepted || View === undefined}
      <p>{viewLabel(tile.view)} cannot show {stream.label || stream.id}</p>
    {:else}
      <!-- Another stream gets a fresh view, not the last stream's frame. -->
      {#each stream === undefined ? [] : [stream] as shown (`${shown.id}|${session.freshStarts}`)}
        <View {session} stream={shown} settings={tile.settings} {onSettings} {scheme} view={tile.view} />
      {/each}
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
  .segmented {
    display: inline-flex;
  }
  .segmented button {
    border-radius: 0;
  }
  .segmented button:first-child {
    border-radius: var(--radius) 0 0 var(--radius);
  }
  .segmented button:last-child {
    border-radius: 0 var(--radius) var(--radius) 0;
    margin-left: -1px;
  }
  .segmented button[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
    border-color: var(--key-active-bg);
  }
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
  .tile.focused.many {
    border-color: var(--accent);
  }
  .narrow-only,
  .view-tools.narrow-only {
    display: none;
  }
  @container (width >= 480px) {
    .tile .thead,
    .tile .right,
    .tile .view-tools {
      flex-wrap: nowrap;
    }
    .tile :global(.devlist) {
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
    background: var(--danger);
    color: var(--surface);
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
  .tile-body {
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
    padding: 4px 8px 6px;
  }
</style>
