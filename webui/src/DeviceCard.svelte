<script lang="ts">
  import { getContext, untrack } from "svelte";
  import CalibrationDialog from "./CalibrationDialog.svelte";
  import LevelDialog from "./LevelDialog.svelte";
  import MarkersControls from "./MarkersControls.svelte";
  import MeasureControls from "./MeasureControls.svelte";
  import Measurement from "./Measurement.svelte";
  import { plannedRun } from "./lib/run";
  import { isRunStream } from "./lib/views";
  import Panel from "./Panel.svelte";
  import ResponseDialog from "./ResponseDialog.svelte";
  import RecordControls from "./RecordControls.svelte";
  import SpectrumControls from "./SpectrumControls.svelte";
  import TracesControls from "./TracesControls.svelte";
  import { numberText, parseQuantity } from "./lib/format";
  import { nameParts } from "./lib/name";
  import { chipRow, chips, device_level_offset, type Chip } from "./lib/groups";
  import { applies, dataKind } from "./lib/data_kind";
  import { levelLine } from "./lib/level";
  import { measureOf } from "./lib/measure.svelte";
  import { measurementsFor } from "./lib/measurement";
  import { chipText } from "./lib/summary";
  import type { Tile } from "./lib/layout";
  import { outputOn, stateChips } from "./lib/rail";
  import { computedSpectra, streamsWithData } from "./lib/rendered";
  import type { SessionPool } from "./lib/session.svelte";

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
    color: string;
    timeTile?: Tile;
    focusedStream?: string; // "" when it shows another device
    collapsed?: boolean;
    onCollapse?: () => void; // the card folds when set
  } = $props();

  const pool = getContext<SessionPool>("pool");
  // The device of a card does not change while the component lives: the rail keys its cards by the session id.
  // svelte-ignore state_referenced_locally
  const heldId = deviceId;
  const session = pool.acquire(heldId);

  let cardEl = $state<HTMLElement | null>(null);
  const [model, serial] = $derived(nameParts(session.deviceName));
  const busy = $derived(Object.keys(session.running).length > 0);
  const hasTrace = $derived((session.schema?.streams ?? []).some((stream) => (stream.kind ?? "trace") === "trace"));

  const canAutoset = $derived(hasTrace && (session.measuresNetwork || session.jobs.autoset === true));
  const spectra = $derived(computedSpectra(session.schema));

  const hasLevel = $derived(session.jobs.level !== undefined);
  let levelDialog = $state<LevelDialog | null>(null);
  const hasResponse = $derived(session.jobs.response === true);
  let responseDialog = $state<ResponseDialog | null>(null);
  // What the focused tile shows, until another is picked here.
  const measure = $derived(measureOf(session));
  // A result stream holds nothing before a run is chosen.
  const streams = $derived(
    streamsWithData(session.schema, (source) => (measure.of(`${source}.time`).iq_view?.demod ?? "off") !== "off").filter(
      (candidate) => session.runs.status !== null || !isRunStream(session.schema, candidate.id),
    ),
  );
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const hasStandards = $derived(measurementsFor(measure.methods, dataKind(session.schema, streams.find((candidate) => candidate.id === stream), "")).some((method) => method.group === "standards"));
  const focusedListed = $derived(streams.some((candidate) => candidate.id === focusedStream)); // a settings change must not pick again
  $effect(() => {
    if (focusedListed) {
      const id = focusedStream;
      untrack(() => measure.pickStream(id));
    }
  });
  // Layer 2's level offset: a power level on screen, and no offset of the device's own.
  const takesOffset = $derived(
    applies.transducers.includes(dataKind(session.schema, streams.find((candidate) => candidate.id === stream), "")) &&
      !(session.schema?.parameters ?? []).some((parameter) => parameter.id === device_level_offset),
  );
  const row = $derived(
    chipRow(session.schema, session.values, {
      trace: hasTrace,
      standards: hasStandards,
      bandwidth: spectra.length > 0,
      amplitude: hasLevel || takesOffset, // the level's unit and calibration are said there
      record: session.jobs.record === true || session.recording?.active === true,
    }),
  );
  let offsetError = $state("");
  async function commitOffset(input: HTMLInputElement): Promise<void> {
    const text = input.value.trim();
    const parsed = text === "" ? { ok: true as const, value: 0 } : parseQuantity(text, "dB");
    const taken = parsed.ok && (await measure.update(stream, { level_offset: parsed.value }));
    offsetError = !parsed.ok ? parsed.reason : taken ? "" : (measure.error ?? "");
    input.value = numberText(measure.of(stream).level_offset ?? 0);
  }
  const hasMode = $derived(session.schema !== null && chips(session.schema).some((chip) => chip.id === "mode"));
  function summaryOf(chip: Chip): string[] {
    const shown = session.shown;
    if (shown === null) {
      return [];
    }
    return chipText(chip, {
      schema: shown.schema,
      values: shown.values,
      recording: session.recording,
      rbws: spectra.map((entry) => measure.of(entry.id).spectrum?.rbw ?? 0),
      offset: takesOffset ? (measure.of(stream).level_offset ?? 0) : 0,
      planTitle: session.runs.plan === null ? null : plannedRun(session.runs.plan, session.runs.fields?.steps).title,
      settings: measure.of(stream),
      hidden: measure.hidden[stream] ?? [],
      channels: measure.channels(stream),
      stream: shown.schema.streams?.find((entry) => entry.id === stream),
      methods: measure.methods,
    });
  }
  let uncalibrated = $state(false);
  const described = $derived(session.schema !== null); // a new schema must not reset the chip
  $effect(() => {
    uncalibrated = false;
    return !described ? undefined : session.onFrame(stream, (frame) => (uncalibrated = frame.header.uncalibrated));
  });
  const status = $derived(stateChips(session.schema, session.values, uncalibrated));
  const calibratable = $derived(session.jobs.vna !== undefined);
  const correction = $derived(status.find((chip) => chip.id === "correction"));
  const runState = $derived(session.unresponsive !== null ? "not responding" : (status.find((chip) => chip.id === "state")?.label ?? ""));
  const others = $derived(status.filter((chip) => chip.id !== "state" && (chip.id !== "correction" || !calibratable) && (chip.id !== "output" || !collapsed)));
  const output = $derived(status.find((chip) => chip.id === "output"));
  let calibrationDialog = $state<CalibrationDialog | null>(null);
  $effect(() => {
    if (rung) {
      cardEl?.scrollIntoView({ block: "nearest" });
    }
  });

  function askPreset(): void {
    if (!outputOn(session.schema, session.values) || window.confirm(`Preset ${session.deviceName}? Its output is on and goes off.`)) {
      void session.preset();
    }
  }

  // Bubble phase: whatever is in front has had the key.
  function onKeydown(event: KeyboardEvent): void {
    if (event.key !== "Escape" || event.defaultPrevented || document.querySelector("dialog[open], :popover-open") !== null) {
      return;
    }
    if (!collapsed && session.openKeys.length > 0) {
      session.closeLastKey();
      event.preventDefault();
    }
  }
</script>

<svelte:window onkeydown={onKeydown} />

{#snippet run()}
  {#if session.runParameter !== null}
    <button class="run-stop" class:primary={session.continuous === false} title="{session.continuous === false ? "Run" : "Stop"} the sweep of {session.deviceName} (Alt+R)" disabled={session.runPending !== null} onclick={() => session.setContinuous(session.continuous !== true)}><span class="sign" aria-hidden="true">{session.continuous === false ? "▶" : "■"}</span>{session.runPending !== null ? (session.runPending ? "Starting…" : "Stopping…") : session.continuous === false ? "Run" : "Stop"}</button>
  {/if}
{/snippet}

{#snippet levelOffsetRow()}
  <div class="pgrid prow">
    <div class="lab"><label for="{session.deviceId}-level-offset">Level offset</label></div>
    <input class="box" type="text" inputmode="decimal" id="{session.deviceId}-level-offset" value={numberText(measure.of(stream).level_offset ?? 0)} onchange={(event) => commitOffset(event.currentTarget)} />
    <span class="unitcol">dB</span>
    {#if offsetError !== ""}<span class="offset-error">{offsetError}</span>{/if}
  </div>
{/snippet}

{#snippet panel(id: string)}
  <Panel
    footer={id === "amplitude" && takesOffset ? levelOffsetRow : undefined}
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
      <!-- An entry that does not fit is clipped whole. -->
      <span class="summary" id="{session.deviceId}-sum-{chip.id}" title={summary.join(", ")}>{#each summary as item, at (at)}<span>{at > 0 ? ", " : ""}{item}</span>{/each}</span>
    </button>
  </h3>
{/snippet}

<section class="card" class:rung class:folded={collapsed} style:--device={color} bind:this={cardEl} data-device={session.deviceId} data-address={address} aria-label="Device {session.deviceName}">
  <header class="cardhead">
    {#if onCollapse !== undefined}
      <button class="quiet disclose" aria-expanded={!collapsed} aria-label="{collapsed ? "Expand" : "Collapse"} {session.deviceName}" onclick={onCollapse}>{collapsed ? "▸" : "▾"}</button>
    {/if}
    <h2 title="{session.deviceName} ({session.deviceId})">{model}{#if serial !== ""}{" "}<small>{serial}</small>{/if}</h2>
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
  <!-- A folded card keeps what its dialogs hold. -->
  {#if calibratable}
    <CalibrationDialog bind:this={calibrationDialog} {session} />
  {/if}
  {#if hasLevel}
    <LevelDialog bind:this={levelDialog} {session} />
  {/if}
  {#if hasResponse}
    <ResponseDialog bind:this={responseDialog} {session} />
  {/if}
  {#if !collapsed}
  {#if session.runParameter !== null || session.singleAction !== null || session.jobs.preset || canAutoset}
    <div class="cardcontrols">
      {@render run()}
      {#if session.singleAction !== null}
        <button class="single" title="One sweep of {session.deviceName} (Alt+S)" onclick={() => session.runSingle()}>Single</button>
      {/if}
      {#if session.jobs.preset}
        <button class="single" title="Start settings of {session.deviceName}" disabled={busy} onclick={askPreset}>Preset</button>
      {/if}
      {#if canAutoset}
        <button class="single" title={session.measuresNetwork ? "Fit the scales, remove the markers" : "Find the strongest signal and set up for it"} disabled={busy} onclick={() => session.autoset()}>Auto set</button>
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
  {#if session.error !== null}
    <p role="alert">{session.error}</p>
  {/if}
  {#if session.commandError !== null}
    <p role="alert">{session.commandError}</p>
  {/if}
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
      {#each row as chip (chip.id)}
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
                <span>Level: {levelLine(session.level, session.schema, session.values)}</span>
                <button onclick={() => levelDialog?.open()}>Calibrate…</button>
              </div>
            {/if}
            {#if chip.id === "record"}
              <RecordControls {session} />
            {:else if chip.id === "measure" && hasTrace}
              <MeasureControls {session} />
            {:else if chip.id === "standards" && hasTrace}
              <Measurement {session} group="standards" />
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
      {#if hasResponse}
        <h3 class="section-head">
          <button aria-haspopup="dialog" aria-label="Response" title="Step a generator and read this receiver" onclick={() => responseDialog?.open()}>
            <span class="sign" aria-hidden="true">▸</span>
            <span class="name">Response</span>
            <span class="summary">{session.responseRun !== null && session.responseRun.done === null ? "running…" : ""}</span>
          </button>
        </h3>
      {/if}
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
  .offset-error {
    grid-column: 2 / 4;
    color: var(--danger);
    font-size: var(--t-s);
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
