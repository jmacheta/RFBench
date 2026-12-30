<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { formatSI, numberText, parseQuantity } from "./lib/format";
  import { columnApplies, nextRow, unitOf, type Field, type Span, type TableRow } from "./lib/measurement";
  import { parseTable, tableText } from "./lib/table";

  let {
    table,
    rows,
    span,
    xUnit,
    levelUnit,
    serverError = null,
    transposed = false,
    files = true,
    readonly = false,
    onchange,
  }: {
    table: Field;
    rows: TableRow[];
    span: Span;
    xUnit: string;
    levelUnit: string;
    serverError?: string | null;
    transposed?: boolean; // a row stands as a column: for tables with many columns
    files?: boolean; // import and export of the rows
    readonly?: boolean;
    onchange: (rows: TableRow[]) => void;
  } = $props();

  let more = $state(false);
  // A rare column shows on demand, and whenever a row says something there.
  const columns = $derived((table.columns ?? []).filter((column) => !column.more || more || rows.some((row) => row[column.id] !== undefined)));
  const one = $derived(table.label.replace(/s$/, "").toLowerCase());
  const full = $derived(rows.length >= (table.max_rows ?? Infinity));
  let dialog = $state<HTMLDialogElement | null>(null);
  let fileInput = $state<HTMLInputElement | undefined>(undefined);
  let error = $state("");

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
  const heading = (column: Field): string => `${column.label}${column.unit === "db" ? " dB" : ""}`;

  function text(row: TableRow, column: Field): string {
    const value = row[column.id];
    // Words in a number's place: a value the profile takes from the channel width or an input.
    if (typeof value === "string") {
      return value;
    }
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

  const set = (index: number, row: TableRow): void => put(rows.map((other, at) => (at === index ? row : other)));

  /** A bare number reads in the unit the cell showed. */
  function commit(index: number, column: Field, input: HTMLInputElement): void {
    error = "";
    const next: TableRow = { ...rows[index] };
    const held = next[column.id];
    if (column.optional === true && input.value.trim() === "") {
      delete next[column.id];
    } else if (column.kind === "text") {
      next[column.id] = input.value.trim();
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
    set(index, next);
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

{#snippet input(row: TableRow, index: number, column: Field)}
  {@const off = !columnApplies(table, row, column)}
  {#if column.kind === "choice"}
    <select aria-label={label(index, column)} disabled={readonly || off} value={row[column.id] ?? column.default ?? ""} onchange={(event) => set(index, { ...row, [column.id]: event.currentTarget.value })}>
      {#each column.options ?? [] as option (option.value)}
        <option value={option.value}>{option.label}</option>
      {/each}
      {#if row[column.id] !== undefined && !column.options?.some((option) => option.value === row[column.id])}
        <option value={row[column.id]}>{row[column.id]}</option>
      {/if}
    </select>
  {:else}
    <input type="text" {readonly} disabled={off} inputmode={column.kind === "text" ? "text" : "decimal"} aria-label={label(index, column)} value={text(row, column)} onchange={(event) => commit(index, column, event.currentTarget)} />
  {/if}
{/snippet}

{#snippet actions(row: TableRow, index: number)}
  {#if !readonly}
  <button aria-label={`Duplicate ${one} ${index + 1}`} title="Duplicate" disabled={full} onclick={() => put([...rows.slice(0, index + 1), { ...row }, ...rows.slice(index + 1)])}>⧉</button>
  <button aria-label={`Remove ${one} ${index + 1}`} title="Delete" disabled={rows.length <= (table.min_rows ?? 0)} onclick={() => put(rows.filter((_row, at) => at !== index))}>✕</button>
  {/if}
{/snippet}

<dialog bind:this={dialog} class="calibration table" class:narrow={transposed ? rows.length <= 2 : columns.length <= 3} aria-label={table.label}>
  <h3>{table.label}</h3>
  <div class="scroll">
    <table class:transposed>
      {#if transposed}
        <thead>
          <tr>
            <th scope="col"><span class="sr-only">Setting</span></th>
            {#each rows as _row, index (index)}<th scope="col">{index + 1}</th>{/each}
          </tr>
        </thead>
        <tbody>
          {#each columns as column (column.id)}
            <tr>
              <th scope="row">{heading(column)}</th>
              {#each rows as row, index (index)}<td>{@render input(row, index, column)}</td>{/each}
            </tr>
          {/each}
          <tr>
            <th scope="row"><span class="sr-only">Row</span></th>
            {#each rows as row, index (index)}<td class="actions">{@render actions(row, index)}</td>{/each}
          </tr>
        </tbody>
      {:else}
        <thead>
          <tr>
            <th scope="col">#</th>
            {#each columns as column (column.id)}<th scope="col">{heading(column)}</th>{/each}
            <th scope="col"><span class="sr-only">Row</span></th>
          </tr>
        </thead>
        <tbody>
          {#each rows as row, index (index)}
            <tr>
              <th scope="row">{index + 1}</th>
              {#each columns as column (column.id)}<td>{@render input(row, index, column)}</td>{/each}
              <td class="actions">{@render actions(row, index)}</td>
            </tr>
          {/each}
        </tbody>
      {/if}
    </table>
  </div>
  {#if error !== "" || serverError !== null}
    <p role="alert">{error !== "" ? error : serverError}</p>
  {/if}
  <div class="bar">
    {#if !readonly}
      <button disabled={full} onclick={() => put([...rows, nextRow(table, rows, span)])}>+ Add {one}</button>
    {/if}
    {#if table.columns?.some((column) => column.more)}
      <label class="more"><input type="checkbox" bind:checked={more} /> More columns</label>
    {/if}
    {#if files}
      <button onclick={() => fileInput?.click()}>Import</button>
      <button onclick={() => download("json")}>Export JSON</button>
      <button onclick={() => download("csv")}>Export CSV</button>
      <input bind:this={fileInput} type="file" accept=".json,.csv" aria-label="Table file" hidden onchange={(event) => void importRows(event.currentTarget)} />
    {/if}
    <span class="spacer"></span>
    <button onclick={() => dialog?.close()}>Close</button>
  </div>
</dialog>

<style>
  dialog.calibration.table {
    width: min(960px, calc(100vw - 1rem));
  }
  dialog.calibration.table.narrow {
    width: min(32rem, calc(100vw - 1rem));
  }
  .scroll {
    overflow-x: auto;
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
  .transposed td {
    min-width: 8.5rem;
  }
  .more {
    display: inline-flex;
    align-items: center;
    gap: 4px;
  }
  p[role="alert"] {
    color: var(--danger);
  }
</style>
