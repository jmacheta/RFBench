<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { errorMessage, formatSI, parseQuantity } from "./lib/format";
  import type { Span, TableRow } from "./lib/measurement";
  import { continueSteps, customCopy, durationText, hzText, limitRows, parseProfile, pickProfile, profileText, rbwOf, rowLimits, rowSteps, startParams, stepRows, underWay, withProfile, type Profile, type Rbw, type RunPlan } from "./lib/run";
  import type { DeviceSession } from "./lib/session.svelte";
  import MeasureTableDialog from "./MeasureTableDialog.svelte";
  import RunResult from "./RunResult.svelte";

  let { session, stream, plan, profiles, span, levelUnit }: { session: DeviceSession; stream: string; plan: RunPlan; profiles: Profile[]; span: Span; levelUnit: string } = $props();

  // A standard's steps and limits are read; a copy is edited.
  const standard = $derived(plan.profile.standard);
  const versions = $derived([...new Set(profiles.filter((profile) => profile.standard === standard).map((profile) => profile.version))]);
  const tests = $derived(profiles.filter((profile) => profile.standard === standard && profile.version === plan.profile.version).map((profile) => profile.test));
  const select = (version: string, test: string): void => session.runs.setPlan(withProfile(plan, pickProfile(profiles, standard, version, test)!));

  const tables = $derived(session.runs.fields);
  const run = $derived(session.runs.status);
  const busy = $derived(run !== null && underWay(run));
  const canContinue = $derived(run !== null && !busy && (continueSteps(run, plan.off) ?? run.steps.filter((step) => step.state !== "measured" && step.state !== "off")).length > 0);

  const estimate = $derived(session.runs.estimate);
  const rbw = $derived(rbwOf(plan, estimate));
  $effect(() => {
    void [plan, busy];
    session.runs.askEstimate(stream);
  });

  let message = $state("");
  let steps = $state<MeasureTableDialog>();
  let limits = $state<MeasureTableDialog>();
  let fileInput = $state<HTMLInputElement>();

  async function send(method: "start" | "continue" | "stop" | "clear", params: Record<string, unknown> = {}): Promise<void> {
    message = "";
    try {
      await session.run(method, params);
    } catch (reason) {
      message = errorMessage(reason);
    }
  }

  const set = (patch: Partial<RunPlan>): void => session.runs.setPlan({ ...plan, ...patch });

  function shown(value: number | undefined): { text: string; unit: string } {
    if (value === undefined) {
      return { text: "", unit: "Hz" };
    }
    const parts = formatSI(value, "Hz");
    return { text: parts.mantissa, unit: parts.unit };
  }

  /** An empty box is no value; anything else has to read as a frequency. */
  function commit(input: HTMLInputElement, label: string, held: number | undefined, store: (value: number | undefined) => void): void {
    message = "";
    if (input.value.trim() === "") {
      store(undefined);
      return;
    }
    const parsed = parseQuantity(input.value, "Hz", shown(held).unit);
    if (!parsed.ok) {
      message = `${label}: ${parsed.reason}`;
      return;
    }
    store(parsed.value);
    const parts = formatSI(parsed.value, "Hz");
    input.value = parts.mantissa;
  }

  function setInput(id: string, value: number | string | undefined): void {
    const inputs = { ...plan.inputs };
    if (value === undefined) {
      delete inputs[id];
    } else {
      inputs[id] = value;
    }
    set({ inputs });
  }

  const numberOf = (value: number | string | undefined): number | undefined => (typeof value === "number" ? value : undefined);
  const hint = (value: unknown): string => (typeof value === "number" ? hzText(value) : "");

  async function load(input: HTMLInputElement): Promise<void> {
    const file = input.files?.[0];
    input.value = "";
    if (file === undefined) {
      return;
    }
    const profile = parseProfile(await file.text());
    message = typeof profile === "string" ? profile : "";
    if (typeof profile !== "string") {
      set({ profile, off: [] });
    }
  }
</script>

{#snippet box(id: string, label: string, value: number | undefined, hint: string, store: (value: number | undefined) => void)}
  <div class="lab"><label for={`run-${session.deviceId}-${id}`}>{label}</label></div>
  <input class="box" type="text" inputmode="decimal" id={`run-${session.deviceId}-${id}`} aria-label={`${label} of the run`} disabled={busy} value={shown(value).text} placeholder={hint} onchange={(event) => commit(event.currentTarget, label, value, store)} />
  <span class="unitcol">{shown(value).unit}</span>
{/snippet}

<div class="pgrid">
  {#if standard !== ""}
    <div class="lab"><label for={`run-${session.deviceId}-version`}>Version</label></div>
    <select class="box wide" id={`run-${session.deviceId}-version`} aria-label="Version" disabled={busy} value={plan.profile.version} onchange={(event) => select(event.currentTarget.value, plan.profile.test)}>
      {#each versions as version (version)}
        <option value={version}>{version}</option>
      {/each}
    </select>
    <div class="lab"><label for={`run-${session.deviceId}-test`}>Test</label></div>
    <select class="box test" id={`run-${session.deviceId}-test`} aria-label="Test" title={plan.profile.test} disabled={busy} value={plan.profile.test} onchange={(event) => select(plan.profile.version, event.currentTarget.value)}>
      {#each tests as test (test)}
        <option value={test}>{test}</option>
      {/each}
    </select>
  {/if}
  {#each plan.profile.inputs as field (field.id)}
    {#if field.kind === "choice"}
      <div class="lab"><label for={`run-${session.deviceId}-${field.id}`}>{field.label}</label></div>
      <select class="box wide" id={`run-${session.deviceId}-${field.id}`} aria-label={`${field.label} of the run`} disabled={busy} value={plan.inputs[field.id] ?? field.default} onchange={(event) => setInput(field.id, event.currentTarget.value)}>
        {#each field.options ?? [] as option (option.value)}
          <option value={option.value}>{option.label}</option>
        {/each}
      </select>
    {:else}
      {@render box(field.id, field.label, numberOf(plan.inputs[field.id]), hint(field.default), (value) => setInput(field.id, value))}
    {/if}
  {/each}
  {@render box("from", "From", plan.start, "all", (value) => set({ start: value }))}
  {@render box("to", "To", plan.stop, "all", (value) => set({ stop: value }))}
  <div class="lab">Time</div>
  <span class="time" data-testid="run-time">{busy ? "" : durationText(rbw === "single" ? estimate?.single?.seconds : estimate?.seconds)}</span>
  {#if estimate !== null && estimate.single !== null}
    <div class="lab"><label for={`run-${session.deviceId}-rbw`}>RBW</label></div>
    <select class="box wide" id={`run-${session.deviceId}-rbw`} aria-label="RBW of the run" disabled={busy} value={rbw} onchange={(event) => set({ rbw: event.currentTarget.value as Rbw })}>
      <option value="profile">Per standard</option>
      <option value="single">10 kHz throughout</option>
    </select>
  {/if}
</div>
<div class="buttons">
  <button disabled={busy || tables === null} onclick={() => steps?.open()}>Steps…</button>
  <button disabled={busy || tables === null} onclick={() => limits?.open()}>Limits…</button>
  {#if standard !== ""}
    <button class="copy" disabled={busy} onclick={() => set({ profile: customCopy(plan.profile) })}>Copy to Custom</button>
  {/if}
  <button disabled={busy} onclick={() => fileInput?.click()}>Import</button>
  <button onclick={() => downloadBlob(new Blob([profileText(plan.profile)], { type: "application/json" }), "profile.json")}>Export</button>
  <input bind:this={fileInput} type="file" accept=".json" aria-label="Profile file" hidden onchange={(event) => void load(event.currentTarget)} />
</div>
<div class="buttons">
  {#if busy}
    <button disabled={run?.state === "stopping"} onclick={() => void send("stop")}>Stop</button>
  {:else}
    <button class="primary" onclick={() => void send("start", startParams(stream, { ...plan, rbw }))}>Start</button>
    <button disabled={!canContinue} onclick={() => void send("continue", { steps: continueSteps(run!, plan.off), rbw: plan.rbw })}>Continue</button>
    <button disabled={run === null} onclick={() => void send("clear")}>Clear</button>
  {/if}
</div>
{#if message !== ""}
  <p class="message" role="alert">{message}</p>
{/if}
{#if run !== null}
  <RunResult {run} device={session.deviceName} />
{/if}
{#if tables !== null}
  <MeasureTableDialog bind:this={steps} table={tables.steps} rows={stepRows(plan.profile.steps, tables.steps)} {span} xUnit="Hz" {levelUnit} transposed files={false} readonly={standard !== ""} onchange={(rows: TableRow[]) => set({ profile: { ...plan.profile, steps: rowSteps(rows, tables.steps) } })} />
  <MeasureTableDialog bind:this={limits} table={tables.limits} rows={limitRows(plan.profile.limits, tables.limits)} {span} xUnit="Hz" {levelUnit} transposed files={false} readonly={standard !== ""} onchange={(rows: TableRow[]) => set({ profile: { ...plan.profile, limits: rowLimits(rows, tables.limits) } })} />
{/if}

<style>
  /* a test's name takes the panel's width */
  select.box.test {
    grid-column: 1 / -1;
    text-align: left;
  }
  .time {
    grid-column: span 2;
    min-height: 1lh;
    text-align: right;
    font-variant-numeric: tabular-nums;
  }
  .buttons {
    display: flex;
    flex-wrap: wrap;
    gap: var(--gap);
  }
  .buttons button {
    flex: 1;
  }
  .buttons .copy {
    flex-basis: 100%;
  }
  .message {
    margin: 0;
    color: var(--danger);
    font-size: var(--t-s);
  }
</style>
