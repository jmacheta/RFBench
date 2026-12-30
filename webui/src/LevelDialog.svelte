<script lang="ts">
  import { getContext, tick } from "svelte";
  import { encodeFile } from "./lib/download";
  import LevelCurve from "./LevelCurve.svelte";
  import StoredLevels from "./StoredLevels.svelte";
  import { numberText, formatQuantity, errorMessage, optionalQuantity, parseQuantity } from "./lib/format";
  import {
    flaggedLines,
    inputLimit,
    maxInputLevel,
    levelInput,
    rangeText,
    sharedRange,
    timeLeft,
    tuneParameter,
    type LevelSummary,
  } from "./lib/level";
  import { Generators } from "./lib/generators.svelte";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";

  let { session }: { session: DeviceSession } = $props();

  const pool = getContext<SessionPool>("pool");
  const steps = ["Source", "Connection", "Progress", "Result"];

  let dialog = $state<HTMLDialogElement | null>(null);
  let shown = $state(false);
  const found = new Generators();
  let list = $state<LevelSummary[]>([]);
  let active = $state<string | null>(null);
  let error = $state<string | null>(null);
  let chosen = $state<1 | 2>(1);
  // "manual", "file" or a generator's device id
  let source = $state("");
  let loss = $state("");
  let lossFile = $state<{ name: string; base64: string } | null>(null);
  let start = $state("");
  let stop = $state("");
  let level = $state("");
  let name = $state("bench");
  let renamed = $state<string | null>(null); // null until edited
  let setLevel = $state("");
  let now = $state(Date.now());

  const run = $derived(session.levelRun);
  const step = $derived(run === null || run.check ? chosen : run.done === null ? 3 : 4);
  const generators = $derived(found.list);
  const generator = $derived(generators.find((other) => other.deviceId === source) ?? null);
  const sourceName = $derived(source === "manual" ? "Generator set by hand" : generator === null ? "Generator" : generator.deviceName);
  const antenna = $derived(textOf("iq.antenna"));
  const receiver = $derived(textOf("iq.receiver"));
  const input = $derived(levelInput(session.schema, session.values));
  const tag = (entry: DeviceSession | null, wanted: string) => entry?.schema?.parameters?.find((parameter) => parameter.tag === wanted);
  const shared = $derived(sharedRange(tuneParameter(session.schema), tag(generator, "generator.frequency")));
  const limit = $derived(inputLimit(session.jobs.level, maxInputLevel(session.schema, session.values)));

  const lossDb = $derived(optionalQuantity(loss, "dB"));
  const levelDbm = $derived(level.trim() === "" ? null : optionalQuantity(level, "dBm"));
  const startHz = $derived(start.trim() === "" ? null : optionalQuantity(start, "Hz"));
  const stopHz = $derived(stop.trim() === "" ? null : optionalQuantity(stop, "Hz"));
  const atInput = $derived(levelDbm !== null && lossFile === null && lossDb !== null ? levelDbm - lossDb : null);
  const problem = $derived.by(() => {
    if (input.both) {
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

  function textOf(wanted: string): string {
    const parameter = tag(session, wanted);
    const value = parameter === undefined ? undefined : session.values[parameter.id];
    const choice = parameter?.choices?.find((entry) => entry.id === value);
    return choice?.label || (typeof value === "string" ? value : "");
  }

  function dbm(value: number): string {
    return formatQuantity(value, "dBm", 3);
  }

  export async function open(): Promise<void> {
    shown = true;
    error = null;
    chosen = 1;
    if (session.levelRun?.done != null) {
      session.levelRun = null;
    }
    dialog?.showModal();
    await attempt(async () => {
      await refresh();
      await found.open(session, pool);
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

  function importFile(file: File): void {
    void attempt(async () => {
      const wanted = file.name.replace(/\.[^.]*$/, "").replace(/[^A-Za-z0-9 _.-]/g, "_").replace(/^\./, "_").slice(0, 64) || "imported";
      await session.client.request("calibration.level.import", { device: session.deviceId, name: wanted, file: { base64: await encodeFile(file) } });
      await session.client.request("calibration.level.load", { device: session.deviceId, name: wanted });
      await refresh();
    });
  }

  function begin(check: boolean): void {
    renamed = null;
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
    const set = setLevel.trim() === "" ? null : parseQuantity(setLevel, "dBm");
    if (set !== null && !set.ok) {
      error = `Level: ${set.reason}`;
      return;
    }
    void attempt(async () => {
      await session.client.request("calibration.level.continue", {
        device: session.deviceId,
        operation: prompt.operation,
        ...(set === null || set.value === prompt.level_dbm ? {} : { level_dbm: set.value }),
      });
      // Only now: a refusal leaves the prompt to answer again.
      if (run.prompt === prompt) {
        run.prompt = null;
      }
      setLevel = "";
    });
  }

  function save(): void {
    void attempt(async () => {
      if (summary !== undefined && renamed !== null && renamed !== summary.name) {
        await session.client.request("calibration.level.rename", { device: session.deviceId, name: summary.name, to: renamed });
      }
      session.levelRun = null;
      dialog?.close();
    });
  }

  $effect(() => {
    if (!shown || run === null || run.done !== null) {
      return;
    }
    const ticker = setInterval(() => (now = Date.now()), 1000);
    return () => clearInterval(ticker);
  });

  // The keyboard goes on from the top of the new step.
  let heading = $state<HTMLHeadingElement | null>(null);
  let focused = 1;
  $effect(() => {
    if (step !== focused) {
      focused = step;
      void tick().then(() => heading?.focus());
    }
  });
</script>

<dialog bind:this={dialog} class="calibration level" aria-labelledby="level-title-{session.deviceId}" onclose={() => { shown = false; found.close(); }}>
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
          <label><input type="radio" name="level-source" checked={source === entry.deviceId} onchange={() => (source = entry.deviceId)} /> {entry.deviceName}</label>
        {/each}
        {#if generators.length === 0}
          <p class="dim">No open device has a generator. <a href="#/">Devices</a></p>
        {/if}
        <label><input type="radio" name="level-source" checked={source === "manual"} onchange={() => (source = "manual")} /> A generator set by hand</label>
        <label><input type="radio" name="level-source" checked={source === "file"} onchange={() => (source = "file")} /> A file: CSV of Hz,dB or an exported calibration</label>
      </fieldset>
      {#if source === "file"}
        <label class="file">Calibration file
          <input type="file" accept=".json,.csv,text/csv,application/json" onchange={(event) => { const file = event.currentTarget.files?.[0]; event.currentTarget.value = ""; if (file !== undefined) { importFile(file); } }} />
        </label>
        <p class="dim">CSV: Hz,dB. Applies to the current receiver, antenna and gains.</p>
      {/if}
      <div class="bar">
        <button class="primary" disabled={source === "" || source === "file"} onclick={() => (chosen = 2)}>Next</button>
      </div>

      <StoredLevels {session} {list} {active} {input} {attempt} {refresh} />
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
          <input id="level-s2p" type="file" accept=".s2p" onchange={(event) => { const file = event.currentTarget.files?.[0]; event.currentTarget.value = ""; if (file !== undefined) { void attempt(async () => (lossFile = { name: file.name, base64: await encodeFile(file) })); } }} />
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
          <p role="status">✓ Tone detected</p>
        {:else}
          <p role="alert">✗ {checked.error.message || checked.error.code} Check the cable, the generator output and the loss.</p>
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
        <p role="alert">{failure.code === "cancelled" ? "Cancelled, nothing saved." : `${failure.message || failure.code}. Nothing saved.`}</p>
      {:else if summary !== undefined}
        <p role="status">Calibrated {rangeText(summary, input)}. Saved and in use.</p>
        {#each flaggedLines(run!.points, summary.skipped) as line (line)}
          <p class="dim">{line}</p>
        {/each}
      {/if}
      {#if run!.done !== null && run!.manual}
        <p role="status">Switch the output of your generator off.</p>
      {/if}
      {#if run!.done?.restore_problem !== undefined}
        <p role="alert">Device settings not restored: {run!.done.restore_problem}</p>
      {/if}
      {#if run!.points.length > 0}
        <LevelCurve points={run!.points} from={startHz ?? shared?.start} to={stopHz ?? shared?.stop} />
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
          <input id="level-saved" type="text" value={renamed ?? run!.name} oninput={(event) => (renamed = event.currentTarget.value)} />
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
  .grid input {
    min-width: 0;
    max-width: 100%;
  }
  .wiring {
    width: 100%;
    fill: none;
    stroke: var(--text);
    stroke-width: 1;
  }
  .wiring text {
    fill: var(--text);
    stroke: none;
    font-size: 9px;
    text-anchor: middle;
  }
</style>
