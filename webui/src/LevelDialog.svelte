<script lang="ts">
  import { getContext, tick } from "svelte";
  import { downloadBlob } from "./lib/download";
  import { numberText, formatQuantity, errorMessage, parseQuantity } from "./lib/format";
  import {
    flaggedLines,
    generates,
    inputLimit,
    rangeText,
    sharedRange,
    timeLeft,
    tuneParameter,
    type LevelSummary,
  } from "./lib/level";
  import { decodeBytes, encodeFile } from "./lib/measure";
  import { displayName } from "./lib/name";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";

  // The level calibration of one receiver in four steps: the source of known levels, the connection, the run and its
  // result, with the stored calibrations beside the first. The server does the work; a run lives in the receiver's
  // session, so closing the dialog leaves it running.
  let { session }: { session: DeviceSession } = $props();

  const pool = getContext<SessionPool>("pool");
  const steps = ["Source", "Connection", "Progress", "Result"];

  let dialog = $state<HTMLDialogElement | null>(null);
  let shown = $state(false);
  let others = $state<DeviceSession[]>([]);
  let list = $state<LevelSummary[]>([]);
  let active = $state<string | null>(null);
  let error = $state<string | null>(null);
  let chosen = $state<1 | 2>(1);
  // "manual", "file" or a generator's device id; "" until one is picked
  let source = $state("");
  let loss = $state("");
  let lossFile = $state<{ name: string; base64: string } | null>(null);
  let start = $state("");
  let stop = $state("");
  let level = $state("");
  let name = $state("bench");
  let renamed = $state("");
  let setLevel = $state("");
  let editing = $state<{ name: string; to: string } | null>(null);
  let deleting = $state<string | null>(null);
  let now = $state(Date.now());

  const run = $derived(session.levelRun);
  const step = $derived(run === null || run.check ? chosen : run.done === null ? 3 : 4);
  const generators = $derived(others.filter((other) => generates(other.schema)));
  const generator = $derived(generators.find((other) => other.deviceId === source) ?? null);
  const nameOf = (entry: DeviceSession): string => (entry.listed === null ? entry.deviceName : displayName(entry.listed.label, entry.listed.serial, entry.listed.address));
  const sourceName = $derived(source === "manual" ? "Generator set by hand" : generator === null ? "Generator" : nameOf(generator));
  const antenna = $derived(textOf("antenna"));
  const receiver = $derived(textOf("receiver"));
  const tag = (entry: DeviceSession | null, wanted: string) => entry?.schema?.parameters?.find((parameter) => parameter.tag === wanted);
  const shared = $derived(sharedRange(tuneParameter(session.schema), tag(generator, "generator.frequency")));
  const limit = $derived(inputLimit(maxInput()));

  const number = (text: string, unit: string): number | null => {
    const parsed = parseQuantity(text, unit);
    return parsed.ok ? parsed.value : null;
  };
  const lossDb = $derived(number(loss, "dB"));
  const levelDbm = $derived(level.trim() === "" ? null : number(level, "dBm"));
  const startHz = $derived(start.trim() === "" ? null : number(start, "Hz"));
  const stopHz = $derived(stop.trim() === "" ? null : number(stop, "Hz"));
  const atInput = $derived(levelDbm !== null && lossFile === null && lossDb !== null ? levelDbm - lossDb : null);
  const problem = $derived.by(() => {
    if (session.values.receiver === "both") {
      return "Set the receiver to one channel first (Input section).";
    }
    if (lossFile === null && (lossDb === null || lossDb < 0)) {
      return "Enter the loss between the generator and the receiver in dB (0 for none), or choose an S2P file.";
    }
    if ((level.trim() !== "" && levelDbm === null) || (start.trim() !== "" && startHz === null) || (stop.trim() !== "" && stopHz === null)) {
      return "A field does not hold a number.";
    }
    if (source === "manual" && (startHz === null || stopHz === null)) {
      return "A generator set by hand needs a start and a stop frequency.";
    }
    if (atInput !== null && atInput > limit) {
      return `${dbm(atInput)} at the receiver input is above the ${dbm(limit)} limit: lower the level or add attenuation.`;
    }
    if (!/^[A-Za-z0-9 _-][A-Za-z0-9 _.-]{0,63}$/.test(name)) {
      return "The name is 1 to 64 letters, digits, spaces, _ . or -.";
    }
    return null;
  });
  const fraction = $derived(run?.operation == null ? null : (session.running[run.operation]?.fraction ?? null));
  const note = $derived(run?.operation == null ? "starting" : (session.running[run.operation]?.note ?? ""));
  const checked = $derived(run?.check === true ? run.done : null);
  const summary = $derived(run?.done?.result as unknown as (LevelSummary & { skipped?: { hz: number; why: string; element?: string }[] }) | undefined);
  const failure = $derived(run?.check === false ? run.done?.error : undefined);

  // The measured points as the curve of K over log f: a circle for a good point, a triangle for a flagged one, a cross
  // at the foot for one without a level.
  const chart = $derived.by(() => {
    const points = run?.points ?? [];
    const levels = points.flatMap((point) => (point.k_db === undefined ? [] : [point.k_db]));
    const low = Math.min(...levels, -1);
    const high = Math.max(...levels, 1);
    const first = Math.min(...points.map((point) => point.hz), startHz ?? shared?.start ?? Infinity);
    const last = Math.max(...points.map((point) => point.hz), stopHz ?? shared?.stop ?? 0);
    const x = (hz: number): number => (last > first ? 45 + (245 * Math.log(hz / first)) / Math.log(last / first) : 167);
    const y = (k: number): number => 100 - (90 * (k - low)) / (high - low);
    const marks = points.map((point) => ({
      x: x(point.hz),
      y: point.k_db === undefined ? 112 : y(point.k_db),
      shape: point.k_db === undefined ? "missing" : point.flags.length > 0 ? "flagged" : "good",
    }));
    const line = points.filter((point) => point.k_db !== undefined && point.flags.length === 0).sort((a, b) => a.hz - b.hz);
    return { marks, line: line.map((point) => `${x(point.hz)},${y(point.k_db!)}`).join(" "), first, last, low, high };
  });

  function textOf(id: string): string {
    const value = session.values[id];
    const choice = session.schema?.parameters?.find((entry) => entry.id === id)?.choices?.find((entry) => entry.id === value);
    return choice?.label || (typeof value === "string" ? value : "");
  }

  function maxInput() {
    const parameter = session.schema?.parameters?.find((entry) => entry.tag === "device.max_input_level");
    return parameter === undefined ? undefined : session.values[parameter.id];
  }

  function dbm(value: number): string {
    return formatQuantity(value, "dBm", 3);
  }

  export async function open(): Promise<void> {
    shown = true;
    error = null;
    editing = null;
    deleting = null;
    chosen = 1;
    if (session.levelRun?.done != null) {
      session.levelRun = null;
    }
    dialog?.showModal();
    await attempt(async () => {
      await refresh();
      const { devices } = await session.client.request<{ devices: { device: string }[] }>("devices.list");
      if (shown) {
        others = devices.filter((entry) => entry.device !== session.deviceId).map((entry) => pool.acquire(entry.device));
      }
    });
  }

  async function refresh(): Promise<void> {
    const answer = await session.client.request<{ calibrations: LevelSummary[]; active: string | null }>("calibration.level.list", { device: session.deviceId });
    list = answer.calibrations;
    active = answer.active;
  }

  async function attempt(work: () => Promise<unknown>): Promise<void> {
    error = null;
    try {
      await work();
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  /** One request about the stored calibrations; the list is read again after it. */
  function manage(method: "calibration.level.load" | "calibration.level.clear" | "calibration.level.rename" | "calibration.level.delete", params: Record<string, unknown> = {}): void {
    editing = null;
    deleting = null;
    void attempt(async () => {
      await session.client.request(method, { device: session.deviceId, ...params });
      await refresh();
    });
  }

  function exportFile(wanted: string): void {
    void attempt(async () => {
      const { file } = await session.client.request<{ file: { base64: string } }>("calibration.level.export", { device: session.deviceId, name: wanted });
      downloadBlob(new Blob([decodeBytes(file.base64).buffer as ArrayBuffer], { type: "application/json" }), `level-${wanted}.json`);
    });
  }

  /** Stores a chosen file under its own name and uses it. */
  function importFile(file: File): void {
    void attempt(async () => {
      const wanted = file.name.replace(/\.[^.]*$/, "").replace(/[^A-Za-z0-9 _.-]/g, "_").replace(/^\./, "_").slice(0, 64) || "imported";
      await session.client.request("calibration.level.import", { device: session.deviceId, name: wanted, file: { base64: await encodeFile(file) } });
      await session.client.request("calibration.level.load", { device: session.deviceId, name: wanted });
      await refresh();
    });
  }

  function begin(check: boolean): void {
    renamed = name;
    void attempt(() =>
      session.startLevel({
        name,
        generator: source,
        ...(lossFile === null ? { loss_db: lossDb } : { loss_s2p: { base64: lossFile.base64 } }),
        ...(startHz === null ? {} : { start_hz: startHz }),
        ...(stopHz === null ? {} : { stop_hz: stopHz }),
        ...(levelDbm === null ? {} : { level_dbm: levelDbm }),
        ...(check ? { check: true } : {}),
      }),
    );
  }

  function carryOn(): void {
    const prompt = run?.prompt;
    if (run == null || prompt == null) {
      return;
    }
    const set = number(setLevel, "dBm");
    run.prompt = null;
    void attempt(async () => {
      await session.client.request("calibration.level.continue", {
        device: session.deviceId,
        operation: prompt.operation,
        ...(set === null || set === prompt.level_dbm ? {} : { level_dbm: set }),
      });
      setLevel = "";
    });
  }

  function save(): void {
    void attempt(async () => {
      if (summary !== undefined && renamed !== summary.name) {
        await session.client.request("calibration.level.rename", { device: session.deviceId, name: summary.name, to: renamed });
      }
      session.levelRun = null;
      dialog?.close();
    });
  }

  // The clock of the time left, while a run is shown.
  $effect(() => {
    if (!shown || run === null || run.done !== null) {
      return;
    }
    const ticker = setInterval(() => (now = Date.now()), 1000);
    return () => clearInterval(ticker);
  });

  // A new step is announced and takes the focus, so the keyboard goes on from its top.
  let heading = $state<HTMLHeadingElement | null>(null);
  let focused = 1;
  $effect(() => {
    if (step !== focused) {
      focused = step;
      void tick().then(() => heading?.focus());
    }
  });
</script>

<dialog bind:this={dialog} class="calibration level" aria-labelledby="level-title-{session.deviceId}" onclose={() => { shown = false; others = []; }}>
  {#if shown}
    <h3 id="level-title-{session.deviceId}">Level calibration of {session.deviceName}</h3>
    <ol class="steps" aria-label="Steps">
      {#each steps as title, at (title)}
        <li aria-current={step === at + 1 ? "step" : undefined}>{at + 1} {title}</li>
      {/each}
    </ol>
    <h4 bind:this={heading} tabindex="-1">Step {step} of 4: {steps[step - 1]}</h4>

    {#if step === 1}
      <fieldset>
        <legend>Where the known levels come from</legend>
        {#each generators as entry (entry.deviceId)}
          <label><input type="radio" name="level-source" checked={source === entry.deviceId} onchange={() => (source = entry.deviceId)} /> {nameOf(entry)}</label>
        {/each}
        {#if generators.length === 0}
          <p class="dim">No open device has a generator. Open one on the <a href="#/">All devices</a> screen.</p>
        {/if}
        <label><input type="radio" name="level-source" checked={source === "manual"} onchange={() => (source = "manual")} /> A generator set by hand</label>
        <label><input type="radio" name="level-source" checked={source === "file"} onchange={() => (source = "file")} /> A file: CSV of Hz,dB or an exported calibration</label>
      </fieldset>
      {#if source === "file"}
        <label class="file">Calibration file
          <input type="file" accept=".json,.csv,text/csv,application/json" onchange={(event) => { const file = event.currentTarget.files?.[0]; event.currentTarget.value = ""; if (file !== undefined) { importFile(file); } }} />
        </label>
        <p class="dim">A table of Hz,dB holds for the receiver, antenna and gains as they are now.</p>
      {/if}
      <div class="bar">
        <button class="primary" disabled={source === "" || source === "file"} onclick={() => (chosen = 2)}>Next</button>
      </div>

      <h4>Stored calibrations</h4>
      {#if list.length === 0}
        <p class="dim">None yet.</p>
      {:else}
        <ul class="stored" aria-label="Stored calibrations">
          {#each list as entry (entry.name)}
            <li>
              <div>
                <strong>{entry.name}</strong>{entry.name === active ? " (in use)" : ""}
                <span class="dim">{entry.problem ?? [entry.time?.slice(0, 10), entry.source, rangeText(entry, session.values.receiver, session.values.antenna)].filter((part) => part).join(", ")}</span>
              </div>
              <div class="bar">
                {#if editing?.name === entry.name}
                  <input aria-label="New name of {entry.name}" bind:value={editing.to} onkeydown={(event) => { if (event.key === "Enter") { manage("calibration.level.rename", { name: entry.name, to: editing!.to }); } }} />
                  <button onclick={() => manage("calibration.level.rename", { name: entry.name, to: editing!.to })}>Apply</button>
                  <button onclick={() => (editing = null)}>Keep</button>
                {:else if deleting === entry.name}
                  <span>Delete {entry.name}?</span>
                  <button onclick={() => manage("calibration.level.delete", { name: entry.name })}>Delete</button>
                  <button onclick={() => (deleting = null)}>Keep</button>
                {:else}
                  <button aria-label="Use {entry.name}" disabled={entry.name === active || entry.problem !== undefined} onclick={() => manage("calibration.level.load", { name: entry.name })}>Use</button>
                  <button aria-label="Rename {entry.name}" disabled={entry.problem !== undefined} onclick={() => (editing = { name: entry.name, to: entry.name })}>Rename</button>
                  <button aria-label="Delete {entry.name}" onclick={() => (deleting = entry.name)}>Delete…</button>
                  <button aria-label="Export {entry.name}" disabled={entry.problem !== undefined} onclick={() => exportFile(entry.name)}>Export</button>
                {/if}
              </div>
            </li>
          {/each}
        </ul>
        <div class="bar">
          <button disabled={active === null} onclick={() => manage("calibration.level.clear")}>Do not use any</button>
        </div>
      {/if}
    {:else if step === 2}
      <svg class="wiring" viewBox="0 0 300 56" role="img" aria-label="{sourceName}, then {lossFile === null ? `${numberText(lossDb ?? 0)} dB attenuator` : lossFile.name}, then antenna {antenna} of {session.deviceName}">
        <rect x="1" y="8" width="88" height="40" />
        <rect x="120" y="14" width="60" height="28" />
        <rect x="211" y="8" width="88" height="40" />
        <path d="M89 28 H120 M180 28 H211 M205 24 L211 28 L205 32" />
        <text x="45" y="31">Generator</text>
        <text x="150" y="31">{lossFile !== null ? "S2P" : lossDb === null ? "loss" : `−${numberText(lossDb)} dB`}</text>
        <text x="255" y="24">Receiver</text>
        <text x="255" y="39">{[receiver, antenna].filter((part) => part).join(" ")}</text>
      </svg>
      <p>Connect the output of {source === "manual" ? "your generator" : sourceName} through {lossFile !== null ? "the measured cable or attenuator" : "the attenuator"} to {antenna === "" ? "the input" : `antenna ${antenna}`} of {[session.deviceName, receiver].filter((part) => part).join(" ")}.</p>
      <div class="grid">
        <label for="level-loss">Loss (dB)</label>
        <input id="level-loss" type="text" inputmode="decimal" bind:value={loss} disabled={lossFile !== null} />
        <label for="level-s2p">or S2P file</label>
        <span>
          <input id="level-s2p" type="file" accept=".s2p" onchange={(event) => { const file = event.currentTarget.files?.[0]; if (file !== undefined) { void encodeFile(file).then((base64) => (lossFile = { name: file.name, base64 })); } }} />
          {#if lossFile !== null}
            {lossFile.name} <button onclick={() => (lossFile = null)}>Remove</button>
          {/if}
        </span>
        <label for="level-start">Start</label>
        <input id="level-start" type="text" inputmode="decimal" placeholder={shared === null ? "what both can do" : formatQuantity(shared.start, "Hz", 4)} bind:value={start} />
        <label for="level-stop">Stop</label>
        <input id="level-stop" type="text" inputmode="decimal" placeholder={shared === null ? "what both can do" : formatQuantity(shared.stop, "Hz", 4)} bind:value={stop} />
        <label for="level-dbm">Generator level (dBm)</label>
        <input id="level-dbm" type="text" inputmode="decimal" placeholder="automatic" bind:value={level} />
        <span>At the input</span>
        <output data-testid="level-input">
          {atInput !== null ? dbm(atInput) : lossFile !== null ? "from the file" : "automatic, from −50 dBm"}; limit {dbm(limit)}
        </output>
        <label for="level-name">Name</label>
        <input id="level-name" type="text" bind:value={name} />
      </div>
      {#if problem !== null}
        <p role="alert">{problem}</p>
      {/if}
      {#if run !== null && run.check}
        {#if checked === null}
          <p role="status">Checking the connection…</p>
        {:else if checked.error === undefined}
          <p role="status">✓ Tone seen: the connection works.</p>
        {:else}
          <p role="alert">✗ {checked.error.message || checked.error.code} Check that the cable is on the right input, the generator's output is the one connected and the loss is right.</p>
        {/if}
        {#if run.prompt !== null}
          {@render asked()}
        {/if}
      {/if}
      <div class="bar">
        <button onclick={() => { session.levelRun = null; chosen = 1; }} disabled={run !== null && run.done === null}>Back</button>
        <button disabled={problem !== null || (run !== null && run.done === null)} onclick={() => begin(true)}>Check the connection</button>
        <button class="primary" disabled={problem !== null || (run !== null && run.done === null)} onclick={() => begin(false)}>Start</button>
        {#if run !== null && run.done === null && run.operation !== null}
          <button onclick={() => session.cancelOperation(run.operation!)}>Cancel</button>
        {/if}
      </div>
    {:else}
      {#if step === 3}
        <div class="progress" role="status">
          <progress value={fraction ?? undefined} max={1} aria-label="Calibration progress"></progress>
          <span>{note === "" ? "starting" : note}</span>
        </div>
        <p class="dim">{timeLeft(fraction, (now - run!.started) / 1000)}</p>
      {:else if failure !== undefined}
        <p role="alert">{failure.code === "cancelled" ? "Cancelled: nothing was saved, the previous calibration stays." : `${failure.message || failure.code}. Nothing was saved; check the connection and start again.`}</p>
      {:else if summary !== undefined}
        <p role="status">Calibrated {rangeText(summary, session.values.receiver, session.values.antenna)}. Saved and in use.</p>
        {#each flaggedLines(run!.points, summary.skipped) as line (line)}
          <p class="dim">{line}</p>
        {/each}
      {/if}
      {#if run!.done !== null && source === "manual"}
        <p role="status">Switch the output of your generator off.</p>
      {/if}
      {#if run!.done?.restore_problem !== undefined}
        <p role="alert">The devices were not put back: {run!.done.restore_problem}</p>
      {/if}
      {#if run!.points.length > 0}
        <svg class="curve" viewBox="0 0 300 130" role="img" aria-label="Correction over frequency, {run!.points.length} points">
          <polyline points={chart.line} />
          {#each chart.marks as mark, at (at)}
            {#if mark.shape === "good"}
              <circle cx={mark.x} cy={mark.y} r="2.5" />
            {:else if mark.shape === "flagged"}
              <path class="flagged" d="M{mark.x} {mark.y - 4} l4 7 h-8 z" />
            {:else}
              <path class="missing" d="M{mark.x - 3} {mark.y - 3} l6 6 m0 -6 l-6 6" />
            {/if}
          {/each}
          <text x="45" y="128">{formatQuantity(chart.first, "Hz", 3)}</text>
          <text x="290" y="128" class="end">{formatQuantity(chart.last, "Hz", 3)}</text>
          <text x="2" y="12">{numberText(+chart.high.toFixed(0))} dB</text>
          <text x="2" y="102">{numberText(+chart.low.toFixed(0))} dB</text>
        </svg>
        <p class="dim">dBm − dBFS over frequency: ● measured, ▲ flagged, ✕ not measured.</p>
      {/if}
      {#if step === 3}
        {#if run!.prompt !== null}
          {@render asked()}
        {/if}
        <div class="bar">
          <button disabled={run!.operation === null} onclick={() => session.cancelOperation(run!.operation!)}>Cancel</button>
        </div>
      {:else if summary !== undefined}
        <div class="grid">
          <label for="level-saved">Name</label>
          <input id="level-saved" type="text" bind:value={renamed} />
        </div>
        <div class="bar"><button class="primary" onclick={save}>Save</button></div>
      {:else}
        <div class="bar"><button class="primary" onclick={() => { session.levelRun = null; chosen = 2; }}>Back to the connection</button></div>
      {/if}
    {/if}

    {#if error !== null}
      <p role="alert">{error}</p>
    {/if}
    <div class="bar"><span class="spacer"></span><button onclick={() => dialog?.close()}>Close</button></div>
  {/if}
</dialog>

{#snippet asked()}
  <div class="prompt" role="alert">
    <p>Set the generator to <strong>{formatQuantity(run!.prompt!.frequency_hz, "Hz", 6)}, {dbm(run!.prompt!.level_dbm)}, output {run!.prompt!.output ? "on" : "off"}</strong>.</p>
    <label>Level set, if different (dBm) <input type="text" inputmode="decimal" bind:value={setLevel} placeholder={numberText(run!.prompt!.level_dbm)} /></label>
    <button class="primary" onclick={carryOn}>Continue</button>
  </div>
{/snippet}

<style>
  .steps {
    display: flex;
    flex-wrap: wrap;
    gap: 0.8rem;
    list-style: none;
    margin: 0.4rem 0;
    padding: 0;
    color: var(--text-dim);
  }
  .steps [aria-current] {
    color: var(--text);
    font-weight: 600;
    text-decoration: underline;
  }
  fieldset {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    border: none;
    margin: 0;
    padding: 0;
  }
  .dim {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  p[role="alert"] {
    color: var(--danger);
  }
  .stored {
    list-style: none;
    padding: 0;
  }
  .stored li {
    border-top: var(--border-w) solid var(--border);
    padding: var(--gap) 0;
  }
  .grid input {
    min-width: 0;
    max-width: 100%;
  }
  .wiring,
  .curve {
    width: 100%;
    fill: none;
    stroke: var(--text);
    stroke-width: 1;
  }
  .wiring text,
  .curve text {
    fill: var(--text);
    stroke: none;
    font-size: 9px;
    text-anchor: middle;
  }
  .curve text {
    text-anchor: start;
  }
  .curve text.end {
    text-anchor: end;
  }
  .curve polyline {
    stroke: var(--accent);
  }
  .curve circle {
    fill: var(--accent);
    stroke: none;
  }
  .curve .flagged {
    fill: var(--warn);
    stroke: none;
  }
  .curve .missing {
    stroke: var(--danger);
    stroke-width: 1.5;
  }
</style>
