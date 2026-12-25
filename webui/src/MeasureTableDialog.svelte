<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { exportFileName } from "./lib/export";
  import { commaNumber, errorMessage, formatSI, parseQuantity } from "./lib/format";
  import { maskText, nextRow, parseMask, spurCsv, tableRows, verdictText, withRows, type TableRow } from "./lib/mask";
  import type { MeasurementSetting, SpurRunResult } from "./lib/measure";
  import type { DeviceSession } from "./lib/session.svelte";

  // The mask segments, spurious ranges or phase noise offsets of a measurement as a table, one row each. The spurious
  // ranges can also be run one after another on the device, each with its own settings (`spurious.run`).
  let {
    setting,
    edgeUnit,
    levelUnit,
    serverError,
    onchange,
    session,
    stream,
  }: {
    setting: MeasurementSetting;
    edgeUnit: string;
    levelUnit: string;
    serverError: string | null;
    onchange: (next: MeasurementSetting) => void;
    session: DeviceSession;
    stream: string;
  } = $props();

  type Key = "offset" | "start" | "stop" | "dbc" | "dbm" | "ibw" | "limit" | "rbw" | "attenuation" | "ref_level";
  type Column = { key: Key; label: string; name: string; kind: "hz" | "db" | "level"; optional?: boolean };

  const what = $derived(setting.id === "sem" ? { title: "Emission mask", row: "segment" } : setting.id === "spurious" ? { title: "Spurious ranges", row: "range" } : { title: "Phase noise offsets", row: "offset" });
  // What the run needs of the device, by tag: a sweep window it can set on a swept stream; the optional columns are the
  // settings it can write.
  const settable = (tag: string): boolean => (session.schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access !== "read");
  const swept = $derived(
    setting.id === "spurious" &&
      settable("spectrum.start") &&
      settable("spectrum.stop") &&
      !(session.schema?.parameters ?? []).some((parameter) => parameter.tag === "vna.parameters") &&
      (session.schema?.streams ?? []).some((candidate) => candidate.id === stream && candidate.source === undefined),
  );
  const own = $derived<Column[]>(
    !swept
      ? []
      : [
          ...(settable("spectrum.rbw") ? [{ key: "rbw", label: "RBW", name: "RBW", kind: "hz", optional: true } as Column] : []),
          ...(settable("spectrum.attenuation") ? [{ key: "attenuation", label: "Attenuation", name: "attenuation", kind: "db", optional: true } as Column] : []),
          ...(settable("spectrum.ref_level") ? [{ key: "ref_level", label: "Ref level", name: "reference level", kind: "level", optional: true } as Column] : []),
        ],
  );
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
            { key: "limit", label: `Limit ${levelUnit}`, name: "limit", kind: "level" },
            ...own,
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
    const ranges = (setting.ranges ?? []).map((range) =>
      Object.fromEntries([["start", range.start], ["stop", range.stop], ["limit", range.limit], ...own.map((column) => [column.key, range[column.key as keyof typeof range]])]),
    );
    const { margin, exclude, carrier, peaks } = setting;
    try {
      await session.startSpurious(stream, { ranges, margin, exclude, carrier, peaks });
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  function exportCsv(found: SpurRunResult, ended: string): void {
    downloadBlob(new Blob([spurCsv(found, session.deviceName, ended)], { type: "text/csv" }), exportFileName(session.deviceName, `${stream}_spurious`, ended, "csv"));
  }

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

<dialog bind:this={dialog} class="calibration table" class:narrow={setting.id !== "sem" && !swept} aria-label={what.title}>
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
                placeholder={column.key === "ibw" ? "RBW" : column.optional === true && setting.id === "spurious" ? "device" : ""}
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
  {#if own.length > 0}
    <p class="note">{own.map((column) => column.label).join(", ")}: only for the run over all ranges; empty leaves the device's. The live measurement ignores them.</p>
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
                  <td>{commaNumber(Number(spur.level.toFixed(2)))}</td>
                  <td>{commaNumber(Number(spur.margin.toFixed(2)))}</td>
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
