<script lang="ts">
  import { getContext } from "svelte";
  import CalibrationDialog from "./CalibrationDialog.svelte";
  import MarkersControls from "./MarkersControls.svelte";
  import MeasureControls from "./MeasureControls.svelte";
  import Panel from "./Panel.svelte";
  import RecordControls from "./RecordControls.svelte";
  import TracesControls from "./TracesControls.svelte";
  import { vnaPorts } from "./lib/calibration";
  import { chip_order, chips, type Chip } from "./lib/groups";
  import type { Tile } from "./lib/layout";
  import { deviceColor } from "./lib/name";
  import { stateChips } from "./lib/rail";
  import { offersOf } from "./lib/views";
  import type { SessionPool } from "./lib/session.svelte";

  // One card of the device rail: the device's name and colour, its control, Run/Stop and Single, its state chips, and
  // the schema's chips — the groups the mapping fills plus the layer-2 Traces and Measure — as keys that open their
  // fields inside the card. It holds a share of its device's session while it lives. `timeTile` is the device's first
  // Time domain tile, whose Distance switch and channel the Traces chip's time boxes follow.
  let {
    deviceId,
    address,
    rung,
    timeTile = undefined,
    expanded = false,
    collapsed = false,
    onCollapse = undefined,
  }: {
    deviceId: string;
    address: string;
    rung: boolean;
    timeTile?: Tile;
    expanded?: boolean; // the control panel of a device with nothing to plot: every group open, in its tile
    collapsed?: boolean;
    onCollapse?: () => void; // the card has a disclosure button when set
  } = $props();

  const pool = getContext<SessionPool>("pool");
  // The device of a card does not change while the component lives: the rail keys its cards by the session id.
  // svelte-ignore state_referenced_locally
  const heldId = deviceId;
  const session = pool.acquire(heldId);

  let cardEl = $state<HTMLElement | null>(null);
  // The Traces, Markers and Measure chips of layer 2, for a schema with a trace stream.
  // A device with nothing to plot shows its fields in its tile, not a second time in the rail.
  const plotless = $derived(session.schema !== null && offersOf(session.schema).length === 0);
  const hasTrace = $derived((session.schema?.streams ?? []).some((stream) => (stream.kind ?? "trace") === "trace"));

  // The chip row: the chips the schema fills, with the layer-2 chips in their place, in the chip order.
  const chipRow = $derived.by(() => {
    const list: Chip[] = session.schema === null ? [] : chips(session.schema);
    for (const [id, label] of [["traces", "Traces"], ["markers", "Markers"], ["measure", "Measure"]] as const) {
      if (hasTrace && !list.some((chip) => chip.id === id)) {
        list.push({ id, label, parameterIds: [], actionIds: [] });
      }
    }
    const rank = (id: string): number => {
      const at = chip_order.findIndex((entry) => entry.id === id);
      return at < 0 ? chip_order.length : at;
    };
    return list.sort((a, b) => rank(a.id) - rank(b.id));
  });
  // The last frame's flag, for the calibration chip.
  let uncalibrated = $state(false);
  $effect(() => {
    const unsubscribe = (session.schema?.streams ?? [])
      .filter((stream) => (stream.kind ?? "trace") === "trace")
      .map((stream) => session.onFrame(stream.id, (frame) => (uncalibrated = frame.header.uncalibrated)));
    return () => unsubscribe.forEach((stop) => stop());
  });
  const status = $derived(stateChips(session.schema, session.values, uncalibrated));
  const calibratable = $derived(vnaPorts(session.schema) > 0);
  let calibrationDialog = $state<CalibrationDialog | null>(null);
  // The colour of the device: its edge and its ring, the same colour as its tiles' dots.
  const color = $derived(deviceColor(session.deviceId));

  // The ring ties the focused tile to its device: when the ring comes to this card, it scrolls into view.
  $effect(() => {
    if (rung) {
      cardEl?.scrollIntoView({ block: "nearest" });
    }
  });

  /**
   * Closes the open chip on Escape, as an analyzer's menu does; the rail keeps its own Escape then. The capture phase
   * runs it before the rail's window handler, so stopImmediatePropagation keeps the rail standing.
   */
  function onKeydown(event: KeyboardEvent): void {
    if (event.key === "Escape" && cardEl?.querySelector("dialog.calibration[open]")) {
      event.stopImmediatePropagation(); // the dialog closes itself; the rail stays
    } else if (event.key === "Escape" && !collapsed && session.openKeys.length > 0) {
      session.closeLastKey();
      event.stopImmediatePropagation();
    }
  }
</script>

<!-- The capture phase (the `capture` suffix, no underscore: the `_capture` form registers a "keydown_" event that
     never fires): the card takes Escape before the rail's window handler, so stopping it keeps the rail standing. -->
<svelte:window onkeydowncapture={onKeydown} />

<!-- With more than one chip open each block says whose it is. -->
{#snippet heading(id: string)}
  {#if session.openKeys.length > 1}
    <h3 class="group">{chipRow.find((chip) => chip.id === id)?.label}</h3>
  {/if}
{/snippet}

<section class="card" class:rung bind:this={cardEl} style="--card-color: {color}" data-device={session.deviceId} data-address={address} aria-label="Device {session.deviceName}">
  <header class="cardhead">
    {#if onCollapse !== undefined}
      <button class="disclose" aria-expanded={!collapsed} aria-label="{collapsed ? "Expand" : "Collapse"} {session.deviceName}" onclick={onCollapse}>{collapsed ? "▸" : "▾"}</button>
    {/if}
    <span class="dot" style:background={color}></span>
    <h2 title={session.deviceId}>{session.deviceName}</h2>
    <span class="spacer"></span>
    <button class="refresh" onclick={() => session.refresh()} disabled={session.refreshing}>Refresh</button>
    {#if session.hasControl}
      <span class="in-control" title="You control {session.deviceName}">In control</span>
      <button onclick={() => session.releaseControl()}>Release control</button>
    {:else}
      <button onclick={() => session.takeControl()}>Take control</button>
    {/if}
  </header>
  {#if !collapsed}
  <div class="cardcontrols">
    {#each status as chip (chip.id)}
      {#if chip.id === "correction" && calibratable}
        <button class="chip" class:cal={chip.cal} aria-haspopup="dialog" aria-label="Calibration: {session.calibrating ? 'in progress' : chip.label}" title={chip.title} onclick={() => calibrationDialog?.open()}>
          {session.calibrating ? "calibrating…" : chip.label}
        </button>
      {:else}
        <span class="chip" class:cal={chip.cal} class:warn={chip.warn} title={chip.title}>{chip.label}</span>
      {/if}
    {/each}
    {#if session.unresponsive !== null}
      <span class="chip warn" title="No answer since {session.unresponsive}">not responding</span>
    {/if}
    <span class="spacer"></span>
    {#if session.runParameter !== null}
      <!-- The title sits on a span: a disabled button shows none in every browser. -->
      <span title={session.hasControl ? `${session.continuous === false ? "Run" : "Stop"} the sweep of ${session.deviceName} (Alt+R)` : `Take control of ${session.deviceName} to run or stop it`}>
        <button class="run-stop" disabled={!session.hasControl || session.runPending !== null} onclick={() => session.setContinuous(session.continuous !== true)}>{session.runPending !== null ? (session.runPending ? "Starting…" : "Stopping…") : session.continuous === false ? "Run" : "Stop"}</button>
      </span>
    {/if}
    {#if session.singleAction !== null}
      <span title={session.hasControl ? `One sweep of ${session.deviceName} (Alt+S)` : `Take control of ${session.deviceName} to start a single sweep`}>
        <button class="single" disabled={!session.hasControl} onclick={() => session.runSingle()}>Single</button>
      </span>
    {/if}
  </div>
  <RecordControls {session} />
  {#if calibratable}
    <CalibrationDialog bind:this={calibrationDialog} {session} />
  {/if}
  {#if session.error !== null}
    <p role="alert">{session.error}</p>
  {/if}
  {#if session.takeError !== null}
    <p role="alert">{session.takeError}</p>
  {/if}
  <!-- The status strip of the device: the busy countdown, the running operations with their Cancel buttons and the
       outcome of the last one, visible whichever chip is open or closed. -->
  {#if session.stripVisible}
    <div class="status-strip" role="status" aria-label="Operation status">
      {#if session.busy !== null}
        <span class="busy">{session.busyText}</span>
      {/if}
      {#each Object.entries(session.running) as [operationId, op] (operationId)}
        <span class="operation">
          <span>{op.label}</span>
          {#if op.fraction !== null}
            <progress value={op.fraction} max={1}></progress>
          {:else}
            <progress></progress>
          {/if}
          {#if op.note !== ""}
            <span class="note">{op.note}</span>
          {/if}
          {#if op.cancellable}
            <button onclick={() => session.cancelOperation(operationId)}>Cancel</button>
          {/if}
        </span>
      {/each}
      {#each session.writing as label, at (at)}
        <span class="note">{label} pending</span>
      {/each}
      {#if session.operationStatus !== null}
        <span class={session.operationStatus.error ? "operation-error" : "operation-result"}>
          {session.operationStatus.label}: {session.operationStatus.text}
        </span>
      {/if}
    </div>
  {/if}
  {#if expanded}
    {#if (session.schema?.streams ?? []).length === 0}
      <p class="nodata">No data to plot: these are the controls of {session.deviceName}.</p>
    {/if}
    {#each chipRow as chip (chip.id)}
      <h3 class="group">{chip.label}</h3>
      <div class="fields">
        <Panel
          client={session.client}
          deviceId={session.deviceId}
          values={session.values}
          schema={session.schema}
          hasControl={session.hasControl}
          openGroup={chip.id}
          onSettingsSequence={session.noteWrite}
          onRun={(action) => session.runAction(action)}
          onWrite={session.trackWrite}
        />
      </div>
    {/each}
  {:else if !plotless}
  <div class="keys" role="toolbar" aria-label="Chips">
    {#if calibratable}
      <button class="chipbtn" aria-haspopup="dialog" title="Calibrate {session.deviceName} with a calibration module" onclick={() => calibrationDialog?.open()}>Calibration</button>
    {/if}
    {#each chipRow as chip (chip.id)}
      <button class="chipbtn" aria-expanded={session.openKeys.includes(chip.id)} onclick={() => session.toggleKey(chip.id)}>
        {chip.label}
      </button>
    {/each}
  </div>
  {#if session.schema !== null}
    <div class="fields">
      {#each session.openGroups as groupId (groupId)}
        {@render heading(groupId)}
        <Panel
          client={session.client}
          deviceId={session.deviceId}
          values={session.values}
          schema={session.schema}
          hasControl={session.hasControl}
          openGroup={groupId}
          onSettingsSequence={session.noteWrite}
          onRun={(action) => session.runAction(action)}
          onWrite={session.trackWrite}
        />
      {/each}
    </div>
  {/if}
  {#if session.measureOpen && hasTrace}
    {@render heading("measure")}
    <MeasureControls {session} />
  {/if}
  {#if session.tracesOpen && hasTrace}
    {@render heading("traces")}
    <TracesControls {session} timeTile={timeTile} />
  {/if}
  {#if session.markersOpen && hasTrace}
    {@render heading("markers")}
    <MarkersControls {session} />
  {/if}
  {/if}
  {#if session.log.length > 0}
    <details class="device-log">
      <summary>Device log ({session.log.length})</summary>
      <ul>
        {#each session.log as line, index (index)}
          <li>{line.level}: {line.message}</li>
        {/each}
      </ul>
    </details>
  {/if}
  {/if}
</section>

<style>
  .card {
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-left: 4px solid var(--card-color);
    border-radius: var(--radius);
    padding: var(--pad);
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    flex: none;
  }
  .device-log {
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .device-log ul {
    margin: 0.2rem 0 0;
    padding-left: 1rem;
    max-height: 10rem;
    overflow: auto;
    overflow-wrap: anywhere;
  }
  .group {
    margin: 0.4rem 0 0;
    font-size: 0.85em;
    color: var(--text-dim);
  }
  .nodata {
    margin: 0.3rem 0;
    color: var(--text-dim);
  }
  .card.rung {
    box-shadow: 0 0 0 2px var(--card-color);
  }
  .cardhead {
    display: flex;
    align-items: center;
    gap: 0.35rem;
    flex-wrap: wrap;
  }
  .cardhead h2 {
    margin: 0;
    font-size: 0.95em;
    min-width: 0;
    overflow-wrap: anywhere;
  }
  .disclose {
    flex: none;
    padding: 0 0.25rem;
    border: none;
    background: none;
    box-shadow: none;
  }
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
  }
  .cardcontrols {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    flex-wrap: wrap;
  }
  .chip {
    font-size: 0.75em;
    padding: 0 0.4em;
    border-radius: var(--radius);
    background: var(--surface-2);
    color: var(--text-dim);
    white-space: nowrap;
  }
  button.chip {
    border: var(--border-w) solid var(--border);
    box-shadow: none;
    overflow: hidden;
    text-overflow: ellipsis;
    max-width: 100%;
  }
  .chip.warn {
    background: #b3261e;
    color: #fff;
  }
  .chip.cal {
    background: var(--accent);
    color: var(--surface);
  }
  .in-control {
    font-size: 0.75em;
    padding: 0 0.4em;
    border-radius: var(--radius);
    background: var(--accent);
    color: var(--surface);
    white-space: nowrap;
  }
  .spacer {
    margin-left: auto;
  }
  .keys {
    display: flex;
    flex-wrap: wrap;
    gap: 0.25rem;
  }
  .chipbtn {
    display: inline-flex;
    align-items: center;
    gap: 0.3rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.12rem 0.5rem;
    font-size: 0.82em;
    white-space: nowrap;
  }
  .chipbtn[aria-expanded="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
    border-color: var(--key-active-bg);
  }
  .fields {
    display: flex;
    flex-direction: column;
    gap: 0.4rem;
  }
  .status-strip {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.25rem 0.75rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.25rem 0.5rem;
    font-size: 0.85em;
  }
  .operation {
    display: flex;
    gap: 0.5rem;
    align-items: center;
  }
  .note {
    color: var(--text-dim);
  }
  .operation-error {
    color: #d13c1e;
  }
  .operation-result {
    color: var(--text-dim);
  }
  .busy {
    color: var(--text-dim);
  }
</style>