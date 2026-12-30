<script lang="ts">
  import { dataKind } from "./lib/data_kind";
  import { errorMessage, formatSI, numberText, parseQuantity } from "./lib/format";
  import { measureOfFrame, type MeasureHeader } from "./lib/measure";
  import { noiseDetector } from "./lib/markers";
  import { measureOf } from "./lib/measure.svelte";
  import { fieldShown, measurementOf, measurementsFor, newSetting, headlineLimit, rowTexts, takenParts, unitOf, valueText, verdictOf, type Field, type FieldValue, type MeasurementMethod, type TableRow } from "./lib/measurement";
  import { axisValues, frameStep } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import { traceStreams } from "./lib/rendered";
  import type { DeviceSession } from "./lib/session.svelte";
  import { customProfile, pickProfile, withProfile } from "./lib/run";
  import { baseStream } from "./lib/views";
  import MeasureTableDialog from "./MeasureTableDialog.svelte";
  import RunControls from "./RunControls.svelte";
  import NoiseCurve from "./NoiseCurve.svelte";

  let { session, group }: { session: DeviceSession; group: MeasurementMethod["group"] } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const edgeUnit = $derived((schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");

  let frame = $state.raw<DecodedFrame | null>(null);
  let header = $state<MeasureHeader | null>(null);
  $effect(() => {
    const current = stream;
    frame = null;
    header = null;
    if (current === "") {
      return;
    }
    return session.onFrame(current, (next) => {
      frame = next;
      header = measureOfFrame(next);
    });
  });
  // The edge unit until a frame arrives.
  const xUnit = $derived(frame?.header.x.unit ?? edgeUnit);
  const levelUnit = $derived(frame?.channels[0]?.unit || "dBm");
  const step = $derived(frameStep(frame));
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), frame?.header.x.unit ?? ""));
  const list = $derived(measurementsFor(measure.methods, kind).filter((method) => method.group === group));
  const chosen = $derived(list.find((method) => method.id === settings.measurement?.id) ?? null);
  const values = $derived(settings.measurement?.fields ?? {});
  const result = $derived(chosen !== null && header?.measurement?.id === chosen.id ? measurementOf(header) : null);
  const rows = $derived(rowTexts(result, xUnit, step));
  const judged = $derived(headlineLimit(result, xUnit, step));
  // A row that had a limit keeps its second line under the same settings, so nothing moves when one is gone for a frame.
  const limited = new Set<string>();
  let limitedFor = "";
  const limits = $derived.by(() => {
    const key = JSON.stringify(settings.measurement);
    if (key !== limitedFor) {
      limitedFor = key;
      limited.clear();
    }
    for (const row of rows) {
      if (row.limit !== "" || row.margin !== "" || row.verdict !== "") {
        limited.add(row.id);
      }
    }
    return new Set(limited);
  });
  // Not what the headline or a row already says.
  const warnings = $derived((result?.warnings ?? []).filter((warning) => (result?.value !== undefined || warning !== result?.reason) && !result?.rows.some((row) => row.reason === warning)));
  const detector = $derived(noiseDetector(schema, frame?.channels[0]?.id ?? "", session.values));
  let fieldError = $state("");
  let dialogs = $state<Record<string, MeasureTableDialog>>({});

  /** The schema's window, else the frame's axis. */
  function edge(side: "start" | "stop"): number {
    const parameter = (schema?.parameters ?? []).find((candidate) => candidate.tag === `spectrum.${side}`);
    const value = parameter === undefined ? undefined : session.values[parameter.id];
    if (typeof value === "number") {
      return value;
    }
    const xs = frame === null ? [] : axisValues(frame.header.x);
    return xs.at(side === "start" ? 0 : -1) ?? 0;
  }
  const span = (): { start: number; stop: number } => ({ start: edge("start"), stop: edge("stop") });

  /** A received band is known from its first frame only. */
  const windowKnown = $derived(frame !== null || (schema?.parameters ?? []).some((parameter) => parameter.tag === "spectrum.start"));

  // A stream that can run offers the profile run beside the live methods.
  const runnable = $derived(group === "standards" && session.jobs.run?.includes(baseStream(schema, stream)) === true);
  const plan = $derived(runnable ? session.runs.plan : null);
  const custom = "run"; // no method has this id
  const standard_prefix = "standard:";
  // A profile from a file may name a standard the server does not have.
  const profiles = $derived(plan === null || plan.profile.standard === "" || session.runs.profiles.some((profile) => profile.standard === plan.profile.standard) ? session.runs.profiles : [...session.runs.profiles, plan.profile]);
  const standards = $derived(runnable ? [...new Set(profiles.map((profile) => profile.standard))] : []);
  const selected = $derived(plan === null ? (chosen?.id ?? "") : plan.profile.standard === "" ? custom : `${standard_prefix}${plan.profile.standard}`);

  function pick(id: string): void {
    fieldError = "";
    if (id === custom) {
      const run = session.runs.status;
      session.runs.setPlan(run === null || run.profile.standard !== "" ? { profile: customProfile(span()), inputs: {}, off: [] } : { profile: run.profile, inputs: run.inputs, off: [] });
    } else if (id.startsWith(standard_prefix)) {
      const profile = pickProfile(profiles, id.slice(standard_prefix.length));
      session.runs.setPlan(withProfile(session.runs.plan, profile!));
    } else if (session.runs.plan !== null && group === "standards") {
      session.runs.setPlan(null);
    }
    const method = list.find((candidate) => candidate.id === id);
    const held = settings.measurement;
    const next = method === undefined ? undefined : newSetting(method, span(), held, measure.methods.find((candidate) => candidate.id === held?.id));
    void measure.update(stream, { measurement: next });
  }

  function set(id: string, value: FieldValue | undefined): void {
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    const fields = { ...held.fields };
    if (value === undefined) {
      delete fields[id];
    } else {
      fields[id] = value;
    }
    void measure.update(stream, { measurement: { ...held, fields } });
  }

  const prefixed = (field: Field): boolean => field.unit === "x" || field.unit === "hz" || field.unit === "s";
  const siUnit = (field: Field): string => (prefixed(field) ? unitOf(field, xUnit, levelUnit) : "");

  function shown(field: Field): { text: string; unit: string } {
    const value = values[field.id];
    const unit = unitOf(field, xUnit, levelUnit);
    if (typeof value !== "number") {
      return { text: "", unit: taken(field)?.unit ?? (prefixed(field) ? "" : unit) };
    }
    if (!prefixed(field)) {
      return { text: numberText(value), unit };
    }
    const parts = formatSI(value, unit);
    return { text: parts.mantissa, unit: parts.unit };
  }

  const taken = (field: Field): { text: string; unit: string } | null => takenParts(field, result?.rows ?? [], xUnit, levelUnit);
  const placeholder = (field: Field): string => taken(field)?.text ?? (field.optional === true && prefixed(field) ? "auto" : "");

  function commit(field: Field, input: HTMLInputElement): void {
    fieldError = "";
    if (input.value.trim() === "") {
      if (field.optional !== true) {
        fieldError = `${field.label} is not a number`;
        return;
      }
      set(field.id, undefined);
      return;
    }
    const unit = shown(field).unit;
    const parsed = parseQuantity(input.value, siUnit(field) || unit, unit || siUnit(field));
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    set(field.id, parsed.value);
    // An unchanged value does not redraw the box, which would keep "90M" beside its unit.
    const parts = siUnit(field) === "" ? null : formatSI(parsed.value, siUnit(field));
    input.value = parts?.mantissa ?? numberText(parsed.value);
  }

  async function setDetector(): Promise<void> {
    fieldError = "";
    try {
      await session.write(detector!.id, detector!.value);
    } catch (reason) {
      fieldError = errorMessage(reason);
    }
  }

  const value_width = 16; // ch, the value's column

  const title = $derived(group === "measure" ? "Measurement" : "Standard");
  const prefix = $derived(`${session.deviceId}-${group}`);
</script>

{#snippet line(label: string, x: string, value: string, limit: string, margin: string, verdict: string, twoLines: boolean, id: string)}
  {@const plain = x === "" && value.length <= value_width}
  <div class="measured" class:plain data-testid={id === "" ? "measurement-headline" : "measurement-row"} data-row={id}>
    <span class="what">{label}</span>
    <span class="x" class:none={x === ""}>{x}</span>
    <span class="val" class:wide={x === ""} data-testid={id === "" ? "measurement-value" : "row-value"}>{value}</span>
    {#if twoLines}
      <span class="lim">{limit}</span>
      <span class="end"><span class="mg">{margin}</span><span class="vd" class:fail={verdict === "FAIL"}>{verdict}</span></span>
    {/if}
  </div>
{/snippet}

<div class="measurement" role={group === "standards" ? "group" : undefined} aria-label={group === "standards" ? "Standards" : undefined}>
<div class="pgrid">
  <div class="lab"><label for={`${prefix}-select`}>{title}</label></div>
  <select class="box wide" id={`${prefix}-select`} aria-label={title} value={selected} disabled={!windowKnown} onchange={(event) => pick(event.currentTarget.value)}>
    <option value="">None</option>
    {#if runnable}<option value={custom}>Custom</option>{/if}
    {#each standards as name (name)}
      <option value={`${standard_prefix}${name}`}>{name}</option>
    {/each}
    {#each list as method (method.id)}
      <option value={method.id}>{method.label}</option>
    {/each}
  </select>
  {#if chosen !== null && plan === null}
    {#each chosen.fields.filter((field) => fieldShown(chosen, field, values)) as field (field.id)}
      {#if field.kind === "table"}
        <button class="table" onclick={() => dialogs[field.id]?.open()}>Edit {field.label.toLowerCase()}…</button>
      {:else}
        <div class="lab"><label for={`${prefix}-${field.id}`}>{field.label}</label></div>
        {#if field.kind === "choice"}
          <select class="box wide" id={`${prefix}-${field.id}`} aria-label={`${field.label} of the measurement`} value={values[field.id] ?? field.default} onchange={(event) => set(field.id, event.currentTarget.value)}>
            {#each field.options ?? [] as option (option.value)}
              <option value={option.value}>{option.label}</option>
            {/each}
          </select>
        {:else if field.kind === "boolean"}
          <input type="checkbox" class="switch" id={`${prefix}-${field.id}`} aria-label={`${field.label} of the measurement`} checked={values[field.id] === true} onchange={(event) => set(field.id, event.currentTarget.checked)} />
        {:else}
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${prefix}-${field.id}`}
            aria-label={`${field.label} of the measurement`}
            value={shown(field).text}
            placeholder={placeholder(field)}
            onchange={(event) => commit(field, event.currentTarget)}
          />
          <span class="unitcol">{shown(field).unit}</span>
        {/if}
      {/if}
    {/each}
  {/if}
</div>
{#if plan !== null}
  <RunControls {session} stream={baseStream(schema, stream)} {plan} {profiles} span={span()} {levelUnit} />
{:else if chosen !== null}
  {#each chosen.fields.filter((field) => field.kind === "table") as field (field.id)}
    <MeasureTableDialog
      bind:this={dialogs[field.id]}
      table={field}
      rows={(values[field.id] ?? []) as TableRow[]}
      span={span()}
      {xUnit}
      {levelUnit}
      serverError={measure.error}
      onchange={(next: TableRow[]) => set(field.id, next)}
    />
  {/each}
  <div class="results">
    {#if result === null}
      {@render line(chosen.label, "", "waiting for a sweep", "", "", "", false, "")}
    {:else}
      {@render line(result.label, "", valueText(result, xUnit, step), judged?.limit ?? "", judged?.margin ?? "", verdictOf(result.passed), judged !== null || result.passed !== undefined, "")}
      {#each rows as row (row.id)}
        {@render line(row.label, row.x, row.value, row.limit, row.margin, row.verdict, limits.has(row.id), row.id)}
      {/each}
    {/if}
  </div>
  {#if warnings.length > 0}
    <p class="warning">{warnings.join("; ")}</p>
    {#if warnings.some((warning) => warning.includes("detector")) && detector !== null}
      <button onclick={() => void setDetector()}>Set the detector to {detector.label}</button>
    {/if}
  {/if}
  <NoiseCurve curve={result?.curve ?? []} />
{/if}
{#if fieldError !== ""}
  <p class="message">{fieldError}</p>
{/if}
</div>

<style>
  .measurement {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
  }
  .table {
    grid-column: 1 / -1;
  }
  .results {
    display: flex;
    flex-direction: column;
    gap: 0.15rem;
    font-size: var(--t-s);
    font-variant-numeric: tabular-nums;
  }
  /* Fixed tracks: digits change and nothing moves. */
  .measured {
    display: grid;
    grid-template-columns: minmax(0, 1fr) 13ch 16ch;
    column-gap: 0.4rem;
    align-items: baseline;
  }
  .what {
    grid-column: 1;
    color: var(--text-dim);
    overflow-wrap: anywhere;
  }
  .x {
    grid-column: 2;
    text-align: right;
  }
  .val {
    grid-column: 3;
    text-align: right;
    overflow-wrap: anywhere;
  }
  .x.none {
    display: none;
  }
  .val.wide {
    grid-column: 2 / 4;
  }
  /* Without an x the label has its room. */
  .plain .what {
    grid-column: 1 / 3;
  }
  .plain .val.wide {
    grid-column: 3;
  }
  .lim {
    grid-column: 1 / 3;
    text-align: right;
    color: var(--text-dim);
  }
  .end {
    grid-column: 3;
    display: flex;
    gap: 0.4rem;
  }
  .mg {
    flex: 1;
    text-align: right;
  }
  /* An empty margin would drop the verdict off the limit's baseline. */
  .mg:empty::before {
    content: "\200b";
  }
  .vd {
    width: 4ch;
    color: var(--ok);
    font-weight: 700;
  }
  .vd.fail {
    color: var(--danger);
  }
  .warning {
    margin: 0;
    color: var(--warn);
    font-size: var(--t-s);
  }
  .message {
    margin: 0;
    color: var(--danger);
    font-size: 0.8em;
  }
</style>
