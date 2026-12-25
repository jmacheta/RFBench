<script lang="ts">
  import { getContext, untrack } from "svelte";
  import CalibrationDialog from "./CalibrationDialog.svelte";
  import LevelDialog from "./LevelDialog.svelte";
  import MarkersControls from "./MarkersControls.svelte";
  import MeasureControls from "./MeasureControls.svelte";
  import Panel from "./Panel.svelte";
  import RecordControls from "./RecordControls.svelte";
  import SpectrumControls from "./SpectrumControls.svelte";
  import TracesControls from "./TracesControls.svelte";
  import { vnaPorts } from "./lib/calibration";
  import { formatQuantity } from "./lib/format";
  import { nameParts } from "./lib/name";
  import { chip_order, chips, type Chip } from "./lib/groups";
  import { levelCalibratable, levelLine } from "./lib/level";
  import { measureOf } from "./lib/measure.svelte";
  import { chipSummary, markerSummary, measureSummary, traceSummary } from "./lib/summary";
  import type { Tile } from "./lib/layout";
  import { stateChips } from "./lib/rail";
  import { computedSpectra, recordable, traceStreams } from "./lib/rendered";
  import type { SessionPool } from "./lib/session.svelte";

  // One card of the device rail: the device's name, Run/Stop and Single, its state chips, and one list of
  // sections in a fixed order — the groups the mapping fills plus the layer-2 Traces, Markers and Measure — each saying
  // its current values in its header and opening its fields under it. A folded card is one line. It holds a share of its device's session while it lives. `timeTile` is the device's first
  // Time domain tile, whose Distance switch and channel the Traces chip's time boxes follow.
  let {
    deviceId,
    address,
    rung,
    color,
    timeTile = undefined,
    focusedStream = "",
    collapsed = false,
    onCollapse = undefined,
  }: {
    deviceId: string;
    address: string;
    rung: boolean;
    color: string; // marks the device here and in its tiles
    timeTile?: Tile;
    focusedStream?: string; // what the focused tile shows of this device, "" for another's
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
  const hasTrace = $derived((session.schema?.streams ?? []).some((stream) => (stream.kind ?? "trace") === "trace"));

  // The spectra the server computes from this device's IQ: their FFT is set in Bandwidth.
  const spectra = $derived(computedSpectra(session.schema));

  const hasLevel = $derived(levelCalibratable(session.schema));
  let levelDialog = $state<LevelDialog | null>(null);
  // The chip row: the chips the schema fills, with the layer-2 chips in their place, in the chip order.
  const chipRow = $derived.by(() => {
    const list: Chip[] = session.schema === null ? [] : chips(session.schema);
    for (const [id, label] of [["traces", "Traces"], ["markers", "Markers"], ["measure", "Measure"]] as const) {
      if (hasTrace && !list.some((chip) => chip.id === id)) {
        list.push({ id, label, parameterIds: [], actionIds: [] });
      }
    }
    if (spectra.length > 0 && !list.some((chip) => chip.id === "bandwidth")) {
      list.push({ id: "bandwidth", label: "Bandwidth", parameterIds: [], actionIds: [] });
    }
    // The level's unit and calibration are said in Amplitude, whatever else the device puts there.
    if (hasLevel && !list.some((chip) => chip.id === "amplitude")) {
      list.push({ id: "amplitude", label: "Amplitude", parameterIds: [], actionIds: [] });
    }
    const rank = (id: string): number => {
      const at = chip_order.findIndex((entry) => entry.id === id);
      return at < 0 ? chip_order.length : at;
    };
    list.sort((a, b) => rank(a.id) - rank(b.id));
    // Recording is a section of its own, after the device's.
    if (session.schema !== null && recordable(session.schema, session.recording?.active === true)) {
      list.push({ id: "record", label: "Record", parameterIds: [], actionIds: [] });
    }
    return list.filter((chip) => chip.id !== "mode"); // drawn above the sections
  });
  // The stream the Traces, Markers and Measure sections work on: what the focused tile shows, until another is picked here.
  const measure = $derived(measureOf(session));
  const streams = $derived(traceStreams(session.schema));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  $effect(() => {
    if (streams.some((candidate) => candidate.id === focusedStream)) {
      untrack(() => measure.pickStream(focusedStream));
    }
  });
  const hasMode = $derived(session.schema !== null && chips(session.schema).some((chip) => chip.id === "mode"));
  function summaryOf(chip: Chip): string[] {
    const schema = session.schema;
    if (schema === null) {
      return [];
    }
    if (chip.id === "record") {
      const status = session.recording;
      return status?.active === true ? [formatQuantity(status.seconds, "s", 3), formatQuantity(status.bytes, "B", 3)] : ["off"];
    }
    if (chip.id !== "traces" && chip.id !== "markers" && chip.id !== "measure") {
      const fft = chip.id !== "bandwidth" || chip.parameterIds.length > 0 ? [] : spectra.map((entry) => measure.of(entry.id).spectrum?.rbw ?? 0).map((rbw) => (rbw === 0 ? "RBW auto" : `RBW ${formatQuantity(rbw, "Hz", 4)}`));
      return [...fft, ...chipSummary(session.shown!.schema, session.shown!.values, chip)];
    }
    const settings = measure.of(stream);
    return chip.id === "traces" ? traceSummary(settings, measure.hidden[stream] ?? [], streams.find((candidate) => candidate.id === stream)) : chip.id === "markers" ? markerSummary(settings) : measureSummary(settings);
  }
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
  // The calibration has its own row among the sections, which says its state.
  const correction = $derived(status.find((chip) => chip.id === "correction"));
  // The run state stands beside the name; the other states under the buttons.
  const runState = $derived(session.unresponsive !== null ? "not responding" : (status.find((chip) => chip.id === "state")?.label ?? ""));
  const others = $derived(status.filter((chip) => chip.id !== "state" && (chip.id !== "correction" || !calibratable) && (chip.id !== "output" || !collapsed)));
  const output = $derived(status.find((chip) => chip.id === "output"));
  let calibrationDialog = $state<CalibrationDialog | null>(null);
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

{#snippet run()}
  {#if session.runParameter !== null}
    <button class="run-stop" class:primary={session.continuous === false} title="{session.continuous === false ? "Run" : "Stop"} the sweep of {session.deviceName} (Alt+R)" disabled={session.runPending !== null} onclick={() => session.setContinuous(session.continuous !== true)}><span class="sign" aria-hidden="true">{session.continuous === false ? "▶" : "■"}</span>{session.runPending !== null ? (session.runPending ? "Starting…" : "Stopping…") : session.continuous === false ? "Run" : "Stop"}</button>
  {/if}
{/snippet}

{#snippet panel(id: string)}
  <Panel
    client={session.client}
    deviceId={session.deviceId}
    values={session.shown?.values ?? session.values}
    schema={session.shown?.schema ?? session.schema}
    levelOffset={session.levelOffset}
    openGroup={id}
    onSettingsSequence={session.noteWrite}
    onRun={(action) => session.runAction(action)}
    onWrite={session.trackWrite}
  />
{/snippet}

{#snippet section(chip: Chip, open: boolean)}
  {@const summary = summaryOf(chip)}
  <h3 class="section-head">
    <button aria-expanded={open} aria-label={chip.label} aria-describedby="{session.deviceId}-sum-{chip.id}" onclick={() => session.toggleKey(chip.id)}>
      <span class="sign" aria-hidden="true">{open ? "▾" : "▸"}</span>
      <span class="name">{chip.label}</span>
      <!-- Entries that do not fit wrap onto a line that is clipped away: none is cut in the middle. -->
      <span class="summary" id="{session.deviceId}-sum-{chip.id}" title={summary.join(", ")}>{#each summary as item, at (at)}<span>{at > 0 ? ", " : ""}{item}</span>{/each}</span>
    </button>
  </h3>
{/snippet}

<section class="card" class:rung class:folded={collapsed} style:--device={color} bind:this={cardEl} data-device={session.deviceId} data-address={address} aria-label="Device {session.deviceName}">
  <header class="cardhead">
    {#if onCollapse !== undefined}
      <button class="quiet disclose" aria-expanded={!collapsed} aria-label="{collapsed ? "Expand" : "Collapse"} {session.deviceName}" onclick={onCollapse}>{collapsed ? "▸" : "▾"}</button>
    {/if}
    {#each [nameParts(session.deviceName)] as [model, serial]}
      <h2 title="{session.deviceName} ({session.deviceId})">{model}{#if serial !== ""}{" "}<small>{serial}</small>{/if}</h2>
    {/each}
    {#if collapsed}
      {#if output !== undefined}
        <span class="chip warn" title={output.title}>{output.label}</span>
      {/if}
    {/if}
    <span class="state" class:alarm={session.unresponsive !== null} title={session.unresponsive === null ? undefined : `No answer since ${session.unresponsive}`}>{runState}</span>
    {#if collapsed}
      {@render run()}
    {:else}
      <button class="quiet refresh" aria-label="Refresh" title="Read the device's values again" onclick={() => session.refresh()} disabled={session.refreshing}>↻</button>
    {/if}
  </header>
  {#if !collapsed}
  {#if runState === "streaming" && session.runParameter === null && session.singleAction === null}
    <p class="self-run">Streams by itself: there is nothing to start.</p>
  {/if}
  {#if session.runParameter !== null || session.singleAction !== null}
    <div class="cardcontrols">
      {@render run()}
      {#if session.singleAction !== null}
        <button class="single" title="One sweep of {session.deviceName} (Alt+S)" onclick={() => session.runSingle()}>Single</button>
      {/if}
    </div>
  {/if}
  {#if hasMode}
    {@render panel("mode")}
  {/if}
  {#if others.length > 0}
    <div class="states">
      {#each others as chip (chip.id)}
        <span class="chip" class:cal={chip.cal} class:warn={chip.warn} title={chip.title}>{chip.label}</span>
      {/each}
    </div>
  {/if}
  {#if calibratable}
    <CalibrationDialog bind:this={calibrationDialog} {session} />
  {/if}
  {#if hasLevel}
    <LevelDialog bind:this={levelDialog} {session} />
  {/if}
  {#if session.error !== null}
    <p role="alert">{session.error}</p>
  {/if}
  {#if session.commandError !== null}
    <p role="alert">{session.commandError}</p>
  {/if}
  <!-- The status strip of the device: the busy countdown, the running operations with their Cancel buttons and the
       outcome of the last one, visible whichever section is open or closed. -->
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
    <div class="sections">
      {#if calibratable}
        <h3 class="section-head">
          <button aria-haspopup="dialog" aria-label="Calibration: {session.calibrating ? "in progress" : (correction?.label ?? "none")}" title={correction?.title ?? "Calibrate with a calibration module"} onclick={() => calibrationDialog?.open()}>
            <span class="sign" aria-hidden="true">▸</span>
            <span class="name">Calibration</span>
            <span class="summary" class:cal={correction?.cal}>{session.calibrating ? "calibrating…" : (correction?.label ?? "")}</span>
          </button>
        </h3>
      {/if}
      {#each chipRow as chip (chip.id)}
        {@const open = session.openKeys.includes(chip.id)}
        {#if chip.id === "traces" && streams.length > 1}
          <label class="stream">Traces of
            <select value={stream} aria-label="Stream of the traces, markers and measurements" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
              {#each streams as candidate (candidate.id)}
                <option value={candidate.id}>{candidate.label || candidate.id}</option>
              {/each}
            </select>
          </label>
        {/if}
        {@render section(chip, open)}
        {#if open}
          <div class="section-body">
            {#if chip.id === "amplitude" && hasLevel}
              <div class="level">
                <span>Level: {levelLine(session.level, session.values)}</span>
                <button onclick={() => levelDialog?.open()}>Calibrate…</button>
              </div>
            {/if}
            {#if chip.id === "record"}
              <RecordControls {session} />
            {:else if chip.id === "measure" && hasTrace}
              <MeasureControls {session} />
            {:else if chip.id === "traces" && hasTrace}
              <TracesControls {session} timeTile={timeTile} />
            {:else if chip.id === "markers" && hasTrace}
              <MarkersControls {session} />
            {:else}
              {@render panel(chip.id)}
            {/if}
            {#if chip.id === "bandwidth"}
              <!-- Beside an RBW of the device's own sweep, a heading says which stream this one is for. -->
              {#each spectra as entry (entry.id)}
                <SpectrumControls {session} stream={entry} headed={spectra.length > 1 || chip.parameterIds.length > 0} />
              {/each}
            {/if}
          </div>
        {/if}
      {/each}
    </div>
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
    display: flex;
    flex-direction: column;
    gap: var(--pad);
    flex: none;
    background: var(--surface);
    padding: var(--pad) var(--pad) var(--pad) 9px;
    border-left: 4px solid var(--device);
    border-bottom: var(--border-w) solid var(--border);
  }
  .cardhead {
    margin: calc(-1 * var(--pad)) calc(-1 * var(--pad)) 0 -9px;
    padding: 6px var(--pad) 6px 9px;
    background: color-mix(in srgb, var(--device) 6%, var(--surface));
    display: flex;
    align-items: center;
    gap: 6px;
    min-height: 26px;
  }
  .card.rung .cardhead {
    background: color-mix(in srgb, var(--device) 13%, var(--surface));
  }
  .card.folded .cardhead {
    margin-bottom: calc(-1 * var(--pad));
  }
  .cardhead h2 {
    flex: 1;
    margin: 0;
    min-width: 0;
    font-size: var(--t-m);
    overflow-wrap: break-word;
  }
  .cardhead small {
    display: inline-block;
    max-width: 100%;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    vertical-align: bottom;
    font-weight: normal;
    color: var(--text-dim);
  }
  .disclose,
  .refresh {
    flex: none;
    min-height: 0;
    padding: 0 6px;
    color: var(--text-dim);
  }
  .state {
    flex: none;
    font-size: var(--t-s);
    color: var(--text-dim);
  }
  .state.alarm {
    color: var(--danger);
  }
  .cardcontrols {
    display: flex;
    gap: var(--pad);
  }
  .cardcontrols .run-stop {
    flex: 2;
    padding-block: 6px;
  }
  .single {
    flex: 1;
  }
  .run-stop {
    font-weight: 600;
  }
  .folded .run-stop {
    flex: none;
    min-width: 4.8rem;
    padding-block: 2px;
  }
  .run-stop .sign {
    margin-right: 6px;
    font-size: 0.8em;
  }
  .states {
    display: flex;
    flex-wrap: wrap;
    gap: var(--gap);
  }
  .chip {
    font-size: var(--t-s);
    padding: 0 6px;
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    color: var(--text-dim);
    white-space: nowrap;
    max-width: 100%;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .chip.warn {
    background: #b3261e;
    border-color: #b3261e;
    color: #fff;
    font-weight: 600;
  }
  .chip.cal {
    color: var(--text);
    border-color: var(--text-dim);
  }
  /* The sections: one list, a line between them, the header as wide as the card. */
  .sections {
    margin: 0 calc(-1 * var(--pad)) 0 -9px;
  }
  .section-head {
    margin: 0;
    border-top: var(--border-w) solid var(--border);
    font-weight: normal;
  }
  .stream {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: var(--gap) var(--pad);
    border-top: var(--border-w) solid var(--border);
    color: var(--text-dim);
  }
  .stream select {
    flex: 1;
    min-width: 0;
  }
  .section-head button {
    display: grid;
    grid-template-columns: 0.8rem 6.2rem minmax(0, 1fr);
    align-items: baseline;
    gap: 6px;
    width: 100%;
    min-height: 0;
    padding: 6px var(--pad);
    line-height: 1.4;
    text-align: left;
    background: none;
    border: none;
    border-radius: 0;
  }
  .section-head button:focus-visible {
    outline-offset: -2px;
  }
  .section-head .sign {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .section-head .name {
    font-weight: 600;
  }
  .summary span {
    white-space: pre;
    max-width: 100%;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .section-head .summary {
    display: flex;
    flex-wrap: wrap;
    align-self: start;
    height: 1.4em;
    min-width: 0;
    overflow: hidden;
    color: var(--text-dim);
    font-variant-numeric: tabular-nums;
  }
  .section-head .summary.cal {
    color: var(--text);
  }
  .section-body {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    padding: 0 var(--pad) var(--pad) calc(var(--pad) + 14px);
  }
  .level {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--gap);
  }
  .device-log {
    font-size: var(--t-s);
    color: var(--text-dim);
  }
  .device-log ul {
    margin: var(--gap) 0 0;
    padding-left: 1rem;
    max-height: 10rem;
    overflow: auto;
    overflow-wrap: anywhere;
  }
  .self-run {
    margin: 0;
    font-size: var(--t-s);
    color: var(--text-dim);
  }
  p[role="alert"] {
    margin: 0;
    color: var(--danger);
  }
  .status-strip {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--gap) 12px;
    background: var(--surface-2);
    border-radius: var(--radius);
    padding: var(--gap) var(--pad);
    font-size: var(--t-s);
  }
  .operation {
    display: flex;
    gap: var(--pad);
    align-items: center;
  }
  .note,
  .operation-result,
  .busy {
    color: var(--text-dim);
  }
  .operation-error {
    color: var(--danger);
  }
</style>
