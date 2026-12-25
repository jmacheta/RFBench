<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { commaNumber, formatSI, parseQuantity } from "./lib/format";
  import { maskText, nextRow, parseMask, tableRows, withRows, type TableRow } from "./lib/mask";
  import type { MeasurementSetting } from "./lib/measure";

  // The mask segments, spurious ranges or phase noise offsets of a measurement as a table, one row each.
  let {
    setting,
    edgeUnit,
    levelUnit,
    serverError,
    onchange,
  }: {
    setting: MeasurementSetting;
    edgeUnit: string;
    levelUnit: string;
    serverError: string | null;
    onchange: (next: MeasurementSetting) => void;
  } = $props();

  type Key = "offset" | "start" | "stop" | "dbc" | "dbm" | "ibw" | "limit";
  type Column = { key: Key; label: string; name: string; kind: "hz" | "db" | "level"; optional?: boolean };

  const what = $derived(setting.id === "sem" ? { title: "Emission mask", row: "segment" } : setting.id === "spurious" ? { title: "Spurious ranges", row: "range" } : { title: "Phase noise offsets", row: "offset" });
  const columns = $derived<Column[]>(
    setting.id === "sem"
      ? [
          { key: "start", label: "From", name: "from", kind: "hz" },
          { key: "stop", label: "To", name: "to", kind: "hz" },
          { key: "dbc", label: "Limit dBc", name: "limit dBc", kind: "db", optional: true },
          { key: "dbm", label: `Limit ${levelUnit}`, name: "limit", kind: "level", optional: true },
          { key: "ibw", label: "Bandwidth", name: "bandwidth", kind: "hz", optional: true },
        ]
      : setting.id === "spurious"
        ? [
            { key: "start", label: "From", name: "from", kind: "hz" },
            { key: "stop", label: "To", name: "to", kind: "hz" },
            { key: "limit", label: "Limit", name: "limit", kind: "level" },
          ]
        : [
            { key: "offset", label: "Offset from the carrier", name: "", kind: "hz" },
            { key: "limit", label: "Limit dBc/Hz", name: "limit", kind: "db", optional: true },
          ],
  );
  const rows = $derived(tableRows(setting));
  const full = $derived(rows.length >= 16);
  let dialog = $state<HTMLDialogElement | null>(null);
  let fileInput = $state<HTMLInputElement | undefined>(undefined);
  let error = $state("");

  export function open(): void {
    error = "";
    dialog?.showModal();
  }

  const unitOf = (column: Column): string => (column.kind === "hz" ? edgeUnit : column.kind === "db" ? "dB" : levelUnit);
  const rowName = (index: number): string => `${what.row[0].toUpperCase()}${what.row.slice(1)} ${index + 1}`;
  const label = (index: number, column: Column): string => `${rowName(index)}${column.name === "" ? "" : ` ${column.name}`}`;

  function text(row: TableRow, column: Column): string {
    const value = row[column.key];
    if (value === undefined) {
      return "";
    }
    if (column.kind !== "hz") {
      return commaNumber(value);
    }
    const shown = formatSI(value, edgeUnit);
    return `${shown.mantissa} ${shown.unit}`;
  }

  function put(next: TableRow[]): void {
    error = "";
    onchange(withRows(setting, next));
  }

  /** A typed cell: a bare number reads in the unit the cell showed; an empty optional cell is unset. */
  function commit(index: number, column: Column, input: HTMLInputElement): void {
    error = "";
    const next: TableRow = { ...rows[index] };
    const held = next[column.key];
    if (column.optional === true && input.value.trim() === "") {
      delete next[column.key];
    } else {
      const shown = column.kind === "hz" && held !== undefined ? formatSI(held, edgeUnit).unit : unitOf(column);
      const parsed = parseQuantity(input.value, unitOf(column), shown);
      if (!parsed.ok || (column.key === "offset" && !(parsed.value > 0))) {
        error = `${label(index, column)}: ${parsed.ok ? "an offset is above 0" : parsed.reason}`;
        return;
      }
      next[column.key] = parsed.value;
      input.value = text(next, column);
    }
    put(rows.map((row, at) => (at === index ? next : row)));
  }

  async function importMask(input: HTMLInputElement): Promise<void> {
    const file = input.files?.[0];
    input.value = "";
    if (file === undefined) {
      return;
    }
    const parsed = parseMask(await file.text());
    if (typeof parsed === "string") {
      error = parsed;
    } else {
      put(parsed);
    }
  }
</script>

<dialog bind:this={dialog} class="calibration table" class:narrow={setting.id !== "sem"} aria-label={what.title}>
  <h3>{what.title}</h3>
  <table>
    <thead>
      <tr>
        <th scope="col">#</th>
        {#if setting.id === "sem"}<th scope="col">Side</th>{/if}
        {#each columns as column (column.key)}<th scope="col">{column.label}</th>{/each}
        <th scope="col"><span class="sr-only">Row</span></th>
      </tr>
    </thead>
    <tbody>
      {#each rows as row, index (index)}
        <tr>
          <th scope="row">{index + 1}</th>
          {#if setting.id === "sem"}
            <td>
              <select
                aria-label={`${rowName(index)} side`}
                value={row.side ?? "both"}
                onchange={(event) => put(rows.map((other, at) => (at === index ? { ...other, side: event.currentTarget.value as TableRow["side"] } : other)))}
              >
                <option value="both">Both</option>
                <option value="lower">Lower</option>
                <option value="upper">Upper</option>
              </select>
            </td>
          {/if}
          {#each columns as column (column.key)}
            <td>
              <input
                type="text"
                inputmode="decimal"
                aria-label={label(index, column)}
                placeholder={column.key === "ibw" ? "RBW" : ""}
                value={text(row, column)}
                onchange={(event) => commit(index, column, event.currentTarget)}
              />
            </td>
          {/each}
          <td class="actions">
            <button aria-label={`Duplicate ${what.row} ${index + 1}`} title="Duplicate the row" disabled={full} onclick={() => put([...rows.slice(0, index + 1), { ...row }, ...rows.slice(index + 1)])}>⧉</button>
            <button aria-label={`Remove ${what.row} ${index + 1}`} title="Delete the row" disabled={rows.length <= 1} onclick={() => put(rows.filter((_row, at) => at !== index))}>✕</button>
          </td>
        </tr>
      {/each}
    </tbody>
  </table>
  {#if error !== "" || serverError !== null}
    <p role="alert">{error !== "" ? error : serverError}</p>
  {/if}
  <div class="bar">
    <button disabled={full} onclick={() => put([...rows, nextRow(setting)])}>+ Add {what.row}</button>
    {#if setting.id === "sem"}
      <button onclick={() => fileInput?.click()}>Import mask</button>
      <button onclick={() => downloadBlob(new Blob([maskText(setting.segments ?? [], "json")], { type: "application/json" }), "mask.json")}>Export mask JSON</button>
      <button onclick={() => downloadBlob(new Blob([maskText(setting.segments ?? [], "csv")], { type: "text/csv" }), "mask.csv")}>Export mask CSV</button>
      <input bind:this={fileInput} type="file" accept=".json,.csv" aria-label="Mask file" hidden onchange={(event) => void importMask(event.currentTarget)} />
    {/if}
    <span class="spacer"></span>
    <button onclick={() => dialog?.close()}>Close</button>
  </div>
</dialog>

<style>
  dialog.calibration.table {
    width: min(800px, calc(100vw - 1rem));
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
  /* the side's words are never cut */
  td select {
    min-width: 6rem;
  }
  .actions {
    width: 1%;
  }
  p[role="alert"] {
    color: var(--danger);
  }
</style>
