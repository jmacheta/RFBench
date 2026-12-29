<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { exportFileName } from "./lib/export";
  import { errorMessage, formatSI, levelNumber, numberText, parseQuantity } from "./lib/format";
  import { nextRow, unitOf, type Field, type Fields, type Span, type TableRow } from "./lib/measurement";
  import type { DeviceSession } from "./lib/session.svelte";
  import { parseTable, spurCsv, tableText, verdictText, type SpurRunResult } from "./lib/table";

  let {
    table,
    fields,
    span,
    xUnit,
    levelUnit,
    serverError,
    onchange,
    session,
    stream,
  }: {
    table: Field;
    fields: Fields; // all of the measurement's: a run sends them
    span: Span;
    xUnit: string;
    levelUnit: string;
    serverError: string | null;
    onchange: (rows: TableRow[]) => void;
    session: DeviceSession;
    stream: string;
  } = $props();

  // Columns a run alone reads: shown where the device can be swept and has the setting.
  const run_columns = ["rbw", "attenuation", "ref_level"];
  const settable = (tag: string): boolean => (session.schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access !== "read");
  const swept = $derived(
    (table.columns ?? []).some((column) => run_columns.includes(column.id)) &&
      settable("spectrum.start") &&
      settable("spectrum.stop") &&
      !(session.schema?.parameters ?? []).some((parameter) => parameter.tag === "vna.parameters") &&
      (session.schema?.streams ?? []).some((candidate) => candidate.id === stream && candidate.source === undefined),
  );
  const columns = $derived((table.columns ?? []).filter((column) => !run_columns.includes(column.id) || (swept && settable(`spectrum.${column.id}`))));
  const own = $derived(columns.filter((column) => run_columns.includes(column.id)));
  const rows = $derived((fields[table.id] ?? []) as TableRow[]);
  const one = $derived(table.label.replace(/s$/, "").toLowerCase());
  const full = $derived(rows.length >= (table.max_rows ?? Infinity));
  let dialog = $state<HTMLDialogElement | null>(null);
  let fileInput = $state<HTMLInputElement | undefined>(undefined);
  let error = $state("");

  const run = $derived(session.spurRun !== null && session.spurRun.stream === stream ? session.spurRun : null);
  const running = $derived(run !== null && run.done === null);
  const progress = $derived(run?.operation == null ? null : (session.running[run.operation] ?? null));
  const result = $derived(run?.done?.result as unknown as SpurRunResult | undefined);

  const hz = (value: number): string => {
    const shown = formatSI(value, "Hz");
    return `${shown.mantissa} ${shown.unit}`;
  };

  async function start(): Promise<void> {
    error = "";
    try {
      await session.startSpurious(stream, fields);
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  function exportCsv(found: SpurRunResult, ended: string): void {
    downloadBlob(new Blob([spurCsv(found, session.deviceName, ended)], { type: "text/csv" }), exportFileName(session.deviceName, `${stream}_spurious`, ended, "csv"));
  }

  const download = (format: "json" | "csv"): void =>
    downloadBlob(new Blob([tableText(table, rows, format)], { type: format === "json" ? "application/json" : "text/csv" }), `${table.id}.${format}`);

  export function open(): void {
    error = "";
    dialog?.showModal();
  }

  const baseUnit = (column: Field): string => unitOf(column, xUnit, levelUnit);
  const prefixed = (column: Field): boolean => column.unit === "x" || column.unit === "hz" || column.unit === "s";
  const rowName = (index: number): string => `${one[0].toUpperCase()}${one.slice(1)} ${index + 1}`;
  const label = (index: number, column: Field): string => `${rowName(index)} ${column.label.toLowerCase()}`;

  function text(row: TableRow, column: Field): string {
    const value = row[column.id];
    if (typeof value !== "number") {
      return "";
    }
    if (!prefixed(column)) {
      return numberText(value);
    }
    const shown = formatSI(value, baseUnit(column));
    return `${shown.mantissa} ${shown.unit}`;
  }

  function put(next: TableRow[]): void {
    error = "";
    onchange(next);
  }

  /** A bare number reads in the unit the cell showed. */
  function commit(index: number, column: Field, input: HTMLInputElement): void {
    error = "";
    const next: TableRow = { ...rows[index] };
    const held = next[column.id];
    if (column.optional === true && input.value.trim() === "") {
      delete next[column.id];
    } else {
      const shown = prefixed(column) && typeof held === "number" ? formatSI(held, baseUnit(column)).unit : baseUnit(column);
      const parsed = parseQuantity(input.value, baseUnit(column), shown);
      if (!parsed.ok) {
        error = `${label(index, column)}: ${parsed.reason}`;
        return;
      }
      next[column.id] = parsed.value;
      input.value = text(next, column);
    }
    put(rows.map((row, at) => (at === index ? next : row)));
  }

  async function importRows(input: HTMLInputElement): Promise<void> {
    const file = input.files?.[0];
    input.value = "";
    if (file === undefined) {
      return;
    }
    const parsed = parseTable(table, await file.text());
    if (typeof parsed === "string") {
      error = parsed;
    } else {
      put(parsed);
    }
  }
</script>

<dialog bind:this={dialog} class="calibration table" class:narrow={columns.length <= 3} aria-label={table.label}>
  <h3>{table.label}</h3>
  <table>
    <thead>
      <tr>
        <th scope="col">#</th>
        {#each columns as column (column.id)}<th scope="col">{column.label}{column.unit === "db" ? " dB" : ""}</th>{/each}
        <th scope="col"><span class="sr-only">Row</span></th>
      </tr>
    </thead>
    <tbody>
      {#each rows as row, index (index)}
        <tr>
          <th scope="row">{index + 1}</th>
          {#each columns as column (column.id)}
            <td>
              {#if column.kind === "choice"}
                <select
                  aria-label={label(index, column)}
                  value={row[column.id] ?? column.default}
                  onchange={(event) => put(rows.map((other, at) => (at === index ? { ...other, [column.id]: event.currentTarget.value } : other)))}
                >
                  {#each column.options ?? [] as option (option.value)}
                    <option value={option.value}>{option.label}</option>
                  {/each}
                </select>
              {:else}
                <input
                  type="text"
                  inputmode="decimal"
                  aria-label={label(index, column)}
                  placeholder={run_columns.includes(column.id) ? "device" : ""}
                  value={text(row, column)}
                  onchange={(event) => commit(index, column, event.currentTarget)}
                />
              {/if}
            </td>
          {/each}
          <td class="actions">
            <button aria-label={`Duplicate ${one} ${index + 1}`} title="Duplicate the row" disabled={full} onclick={() => put([...rows.slice(0, index + 1), { ...row }, ...rows.slice(index + 1)])}>⧉</button>
            <button aria-label={`Remove ${one} ${index + 1}`} title="Delete the row" disabled={rows.length <= (table.min_rows ?? 0)} onclick={() => put(rows.filter((_row, at) => at !== index))}>✕</button>
          </td>
        </tr>
      {/each}
    </tbody>
  </table>
  {#if error !== "" || serverError !== null}
    <p role="alert">{error !== "" ? error : serverError}</p>
  {/if}
  {#if own.length > 0}
    <p class="note">{own.map((column) => column.label).join(", ")}: used by Run only. Empty = device setting.</p>
  {/if}
  <div class="bar">
    <button disabled={full} onclick={() => put([...rows, nextRow(table, rows, span)])}>+ Add {one}</button>
    <button onclick={() => fileInput?.click()}>Import</button>
    <button onclick={() => download("json")}>Export JSON</button>
    <button onclick={() => download("csv")}>Export CSV</button>
    <input bind:this={fileInput} type="file" accept=".json,.csv" aria-label="Table file" hidden onchange={(event) => void importRows(event.currentTarget)} />
    <span class="spacer"></span>
    {#if swept}
      <button class="primary" disabled={running} onclick={() => void start()}>Run over all ranges</button>
    {/if}
    <button onclick={() => dialog?.close()}>Close</button>
  </div>
  {#if swept && run !== null}
    {#if running}
      <div class="progress">
        <progress value={progress?.fraction ?? undefined} max={1} aria-label="Spurious search progress"></progress>
        <span>{progress?.note || "starting"}</span>
        <button disabled={run.operation === null} onclick={() => session.cancelOperation(run.operation!)}>Cancel</button>
      </div>
    {:else if run.done?.error !== undefined}
      <p role="alert">{run.done.error.message}</p>
    {:else if result !== undefined}
      <section aria-label="Spurious search result">
        <h4>
          Result: <span class="verdict" class:pass={result.passed === true} class:fail={result.passed === false} data-testid="spurious-verdict">{verdictText(result.passed)}</span>
        </h4>
        <table>
          <thead>
            <tr><th scope="col">#</th><th scope="col">Range</th><th scope="col">RBW</th><th scope="col">Sweeps</th><th scope="col">Spurs</th><th scope="col">Verdict</th></tr>
          </thead>
          <tbody>
            {#each result.ranges as range, index (index)}
              <tr data-testid="spurious-range">
                <th scope="row">{index + 1}</th>
                <td>{hz(range.start)} – {hz(range.stop)}</td>
                <td>{range.rbw === undefined ? "–" : hz(range.rbw)}</td>
                <td>{range.sweeps}</td>
                <td>{range.found}</td>
                <td class="verdict" class:pass={range.passed === true} class:fail={range.passed === false}>{verdictText(range.passed)}</td>
              </tr>
            {/each}
          </tbody>
        </table>
        {#if result.spurs.length > 0}
          <table aria-label="Spurs">
            <thead>
              <tr><th scope="col">Range</th><th scope="col">Frequency</th><th scope="col">Level {result.unit}</th><th scope="col">Margin dB</th><th scope="col">Harmonic</th></tr>
            </thead>
            <tbody>
              {#each result.spurs as spur, index (index)}
                <tr data-testid="spur" class:fail={spur.margin < 0}>
                  <td>{spur.range}</td>
                  <td>{hz(spur.x)}</td>
                  <td>{levelNumber(spur.level, levelUnit)}</td>
                  <td>{levelNumber(spur.margin, "dB")}</td>
                  <td>{spur.harmonic === 0 ? "" : `${spur.harmonic}×`}</td>
                </tr>
              {/each}
            </tbody>
          </table>
          {#if result.found > result.spurs.length}<p class="note">{result.spurs.length} of {result.found} spurs listed, the worst first.</p>{/if}
        {/if}
        {#each result.warnings as warning (warning)}<p class="warning">{warning}</p>{/each}
        <div class="bar"><button onclick={() => exportCsv(result, run.ended)}>Export result CSV</button></div>
      </section>
    {/if}
    {#if run.done?.restore_problem !== undefined}
      <p role="alert">The device's settings were not fully restored: {run.done.restore_problem}</p>
    {/if}
  {/if}
</dialog>

<style>
  dialog.calibration.table {
    width: min(960px, calc(100vw - 1rem));
  }
  dialog.calibration.table.narrow {
    width: min(32rem, calc(100vw - 1rem));
  }
  table {
    width: 100%;
    border-collapse: collapse;
  }
  th,
  td {
    padding: 2px 4px;
    text-align: left;
    white-space: nowrap;
  }
  th {
    color: var(--text-dim);
    font-size: var(--t-s);
    font-weight: 600;
  }
  td input,
  td select {
    box-sizing: border-box;
    width: 100%;
    min-width: 0;
  }
  td select {
    min-width: 6rem;
  }
  .actions {
    width: 1%;
  }
  p[role="alert"],
  .fail {
    color: var(--danger);
  }
  .pass {
    color: var(--ok);
  }
  .verdict {
    font-weight: 600;
  }
  .note {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .warning {
    color: var(--warn);
    font-size: var(--t-s);
  }
</style>
