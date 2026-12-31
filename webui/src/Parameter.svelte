<script lang="ts">
  import { onDestroy, untrack } from "svelte";
  import { convertText, siUnit, sliderInput, sliderPosition, sliderValue, type JsonValue, type ParameterModel, type SchemaChoice, type TableValue } from "./lib/panel";
  import { display_digits, errorMessage, fieldParts, formatReadonly, outcomeText, parseQuantity, readAlike } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    parameter,
    value,
    autoValue,
    onSettingsSequence,
    onWrite,
    offset = 0,
    readAtOnce = false,
    frequency = 0,
  }: {
    client: ProtocolClient;
    deviceId: string;
    parameter: ParameterModel;
    value: JsonValue | undefined;
    autoValue: JsonValue | undefined;
    onSettingsSequence?: (sequence: number) => void;
    onWrite?: (label: string) => (refused?: string) => void; // the returned function ends it
    offset?: number; // for a level shown in another unit than the device holds
    readAtOnce?: boolean; // a table without a value, which only a read by id fetches
    frequency?: number; // of the first row added to an empty table
  } = $props();

  interface Outcome {
    outcome: string;
    value: JsonValue | null;
    message: string;
  }

  type WriteResult = Outcome & { id: string };

  interface WriteResponse {
    results: WriteResult[];
    settings_sequence: number;
  }

  let drafts = $state<Record<string, string>>({});
  let pending = $state<Record<string, boolean>>({});
  let outcomes = $state<Record<string, Outcome>>({});
  // Not yet answered: a write can wait out a long sweep.
  let sent = $state<Record<string, JsonValue>>({});
  let invalid = $state<Record<string, boolean>>({});
  let messages = $state<Record<string, string>>({});

  const auto = $derived(parameter.auto);
  const autoOn = $derived(autoValue === true);
  const shownValue = $derived(pending[parameter.id] === true ? sent[parameter.id] : value);
  const unknown = $derived(shownValue === undefined || shownValue === null);
  const hint = $derived([parameter.description, parameter.range === "" ? "" : `Range: ${parameter.range}`].filter((part) => part !== "").join("\n"));
  // The number box of an auto switch that is on stays copyable.
  const mainWritable = $derived(!parameter.readOnly && !(auto !== null && autoOn));
  const si = $derived(siUnit(parameter.unit));
  const digits = $derived(parameter.readOnly ? display_digits : undefined);

  const sources = $derived.by((): [string, JsonValue | null][] => {
    const entries: [string, JsonValue | null][] = [
      [parameter.id, value ?? null],
    ];
    if (auto !== null) {
      entries.push([auto.id, autoValue ?? null]);
    }
    return entries;
  });

  const alike = (a: JsonValue | null, b: JsonValue | null): boolean => a === b || (typeof a === "number" && typeof b === "number" && readAlike(a, b, parameter.unit, digits));

  // A notice about a write goes when the device moves the value on.
  const seen: Record<string, JsonValue | null> = {};
  $effect(() => {
    for (const [id, current] of sources) {
      const moved = id in seen && !alike(seen[id], current);
      seen[id] = current;
      untrack(() => {
        if (moved && outcomes[id] !== undefined && !alike(outcomes[id].value, current)) {
          delete outcomes[id];
        }
      });
    }
  });

  // What a control holds: what was sent while unanswered, else the device's; a refusal moves it back.
  function held(id: string): JsonValue | null {
    return (pending[id] ? sent[id] : id === parameter.id ? value : autoValue) ?? null;
  }

  function parts(current: JsonValue | undefined): { mantissa: string; unit: string } {
    if (typeof current !== "number") {
      return { mantissa: typeof current === "string" ? current : "", unit: parameter.unit };
    }
    return fieldParts(current, parameter.unit, digits);
  }

  function fieldText(id: string): string {
    if (drafts[id] !== undefined) {
      return drafts[id];
    }
    return parts(shownValue).mantissa;
  }

  let gone = false;
  onDestroy(() => (gone = true));

  // The number of the newest write of each id: the answers of older ones say nothing about the field.
  const latest: Record<string, number> = {};

  function sendWrite(id: string, next: JsonValue): void {
    const turn = (latest[id] = (latest[id] ?? 0) + 1);
    sent[id] = next;
    pending[id] = true;
    delete outcomes[id];
    const written = onWrite?.(id === parameter.id ? parameter.label : (auto?.label ?? parameter.label));
    // For the status strip, when the field is gone by then.
    let refused: string | undefined;
    const moved = (current: JsonValue | null, by: number): JsonValue | null => (id === parameter.id && typeof current === "number" ? current + by : current);
    client
      .request<WriteResponse>("device.write", { device: deviceId, changes: [[id, moved(next, -offset)]] })
      .then((result) => {
        // The plots grey frames older than the last write.
        onSettingsSequence?.(result.settings_sequence);
        if (latest[id] !== turn) {
          return;
        }
        pending[id] = false;
        for (const answered of result.results) {
          const entry = { ...answered, value: moved(answered.value, offset) };
          // A value coerced by less than the box can show needs no notice.
          const same = entry.outcome === "coerced" && typeof next === "number" && typeof entry.value === "number" && readAlike(next, entry.value, parameter.unit, digits);
          if (entry.id === id && !same) {
            outcomes[id] = { outcome: entry.outcome, value: entry.value, message: entry.message };
            refused = entry.outcome === "rejected" ? entry.message : undefined;
          }
        }
      })
      .catch((reason: unknown) => {
        if (latest[id] !== turn) {
          return;
        }
        pending[id] = false;
        outcomes[id] = { outcome: "rejected", value: null, message: errorMessage(reason) };
        refused = errorMessage(reason);
      })
      .finally(() => written?.(gone ? refused : undefined));
  }

  function commitText(id: string, target: ParameterModel): void {
    if (drafts[id] === undefined) {
      return;
    }
    const converted = convertText(target, drafts[id], parts(shownValue).unit);
    if (!converted.ok) {
      invalid[id] = true;
      messages[id] = converted.reason;
      return;
    }
    invalid[id] = false;
    delete messages[id];
    delete drafts[id];
    sendWrite(id, converted.value);
  }

  function onInput(id: string, text: string): void {
    drafts[id] = text;
    invalid[id] = false;
    delete messages[id];
  }

  function onControl(id: string, next: JsonValue): void {
    sendWrite(id, next);
  }

  function onLeave(id: string, target: ParameterModel): void {
    commitText(id, target);
    if (invalid[id] === true) {
      delete drafts[id];
      invalid[id] = false;
    }
  }

  function onStep(event: Event): void {
    const current = typeof shownValue === "number" ? shownValue : undefined;
    if (parameter.allowed.length < 2 || current === undefined) {
      return;
    }
    event.preventDefault();
    const up = (event as CustomEvent<number>).detail > 0;
    const beyond = parameter.allowed.filter((entry) => (up ? entry > current : entry < current));
    if (beyond.length > 0) {
      delete drafts[parameter.id];
      onControl(parameter.id, up ? Math.min(...beyond) : Math.max(...beyond));
    }
  }

  // Whole numbers and decibels by one, anything else by its second digit.
  const step = $derived(parameter.type === "integer" || parameter.unit.toLowerCase().includes("db") ? 1 : undefined);

  /** A typed text can name its own unit. */
  const besideUnit = $derived(/[a-zµμ%°]/i.test((drafts[parameter.id] ?? "").replace(/e[+-]?\d+/i, "")) ? "" : parts(shownValue).unit);

  function tableOf(current: JsonValue | undefined): TableValue | null {
    const table = current as unknown as TableValue | null | undefined;
    if (!Array.isArray(table?.columns) || !Array.isArray(table?.rows)) {
      return null;
    }
    return { columns: table.columns.length > 0 ? table.columns : parameter.columns, rows: table.rows };
  }

  /** Some tables are read by id only; the values arrive as a `device.values` event. */
  function readTable(): void {
    pending[parameter.id] = true;
    delete outcomes[parameter.id];
    client
      .request("device.read", { device: deviceId, ids: [parameter.id], refresh: true })
      .catch((reason: unknown) => (outcomes[parameter.id] = { outcome: "rejected", value: null, message: errorMessage(reason) }))
      .finally(() => (pending[parameter.id] = false));
  }

  $effect(() => {
    if (readAtOnce && parameter.kind === "table" && (value ?? null) === null) {
      untrack(readTable);
    }
  });

  const columnOf = (table: TableValue, column: number): string => parameter.columnLabels[column] ?? table.columns[column];
  const unitOf = (table: TableValue, column: number): string => parameter.columnUnits[column] ?? (table.columns[column] === "frequency" ? "Hz" : "");

  const choicesOf = (column: number): SchemaChoice[] => parameter.columnChoices[column] ?? [];

  const headOf = (table: TableValue, column: number): string =>
    `${columnOf(table, column)}${unitOf(table, column) === "" || siUnit(unitOf(table, column)) ? "" : ` (${unitOf(table, column)})`}`;
  /** Too many columns for the panel's width: they become the lines. */
  const turned = (table: TableValue): boolean => !parameter.readOnly && table.columns.length > 5;

  function cellText(table: TableValue, cell: number | string | boolean | null, column: number): string {
    if (typeof cell !== "number") {
      return choicesOf(column).find((choice) => choice.id === cell)?.label ?? String(cell ?? "");
    }
    const { mantissa, unit } = fieldParts(unitOf(table, column).startsWith("dB") ? +cell.toFixed(2) : cell, unitOf(table, column), digits);
    return siUnit(unitOf(table, column)) ? `${mantissa} ${unit}` : mantissa; // any other unit stands in the header
  }

  const writeRows = (table: TableValue, rows: TableValue["rows"]): void => sendWrite(parameter.id, { columns: table.columns, rows } as unknown as JsonValue);

  const firstRow = (table: TableValue): TableValue["rows"][number] => table.columns.map((id, column) => (id === "frequency" ? frequency : (choicesOf(column)[0]?.id ?? 0)));

  const writeAt = (table: TableValue, row: number, column: number, cell: TableValue["rows"][number][number]): void =>
    writeRows(table, table.rows.map((cells, at) => (at === row ? cells.map((held, index) => (index === column ? cell : held)) : cells)));

  // By `row.column`: why a cell's text was not taken.
  let cellErrors = $state<Record<string, string>>({});
  const tableText = $derived(JSON.stringify(shownValue));
  $effect(() => {
    void tableText;
    cellErrors = {};
  });

  function writeCell(table: TableValue, row: number, column: number, box: HTMLInputElement): void {
    const old = table.rows[row][column];
    let cell: typeof old = box.value;
    if (typeof old === "number") {
      const parsed = parseQuantity(box.value, unitOf(table, column), fieldParts(old, unitOf(table, column)).unit);
      cellErrors[`${row}.${column}`] = parsed.ok ? "" : parsed.reason;
      if (!parsed.ok) {
        return;
      }
      cell = parsed.value;
    }
    box.value = cellText(table, old, column); // until the device says what it holds
    if (cell !== old) {
      writeAt(table, row, column, cell);
    }
  }

  function leaveCell(table: TableValue, row: number, column: number, box: HTMLInputElement): void {
    if (cellErrors[`${row}.${column}`]) {
      box.value = cellText(table, table.rows[row][column], column);
    }
  }

  function sliderText(): string {
    const slider = parameter.slider;
    if (slider === null) {
      return "0";
    }
    const current = held(parameter.id);
    return String(sliderPosition(slider, typeof current === "number" ? current : slider.min));
  }

  // Two cards of two devices draw the same parameter ids.
  const fieldId = $derived(`${deviceId}-param-${parameter.id}`);

  // The select would render a value outside its choices blank.
  const choiceValue = $derived(String(held(parameter.id) ?? ""));
  const choiceKnown = $derived(parameter.options.some((option) => String(option.value) === choiceValue));
</script>

{#snippet cellBox(table: TableValue, cell: TableValue["rows"][number][number], row: number, column: number)}
  {@const name = `${parameter.label} row ${row + 1} ${columnOf(table, column)}`}
  {#if parameter.readOnly}
    {cellText(table, cell, column)}
  {:else if choicesOf(column).length > 0}
    <select aria-label={name} value={cell} onchange={(event) => writeAt(table, row, column, event.currentTarget.value)}>
      {#each choicesOf(column) as choice (choice.id)}<option value={choice.id}>{choice.label}</option>{/each}
    </select>
  {:else}
    {@const reason = cellErrors[`${row}.${column}`]}
    <input type="text" inputmode={typeof cell === "number" ? "decimal" : undefined} aria-label={name} aria-invalid={!!reason} title={cellText(table, cell, column)} value={cellText(table, cell, column)} onchange={(event) => writeCell(table, row, column, event.currentTarget)} onfocusout={(event) => leaveCell(table, row, column, event.currentTarget)} onfocus={() => (cellErrors[`${row}.${column}`] = "")} oninput={() => (cellErrors[`${row}.${column}`] = "")} />
    {#if reason}<span class="cell-reason" role="alert">{reason}</span>{/if}
  {/if}
{/snippet}

{#snippet trash(table: TableValue, row: number)}
  <button class="trash" aria-label={`Delete ${parameter.label} row ${row + 1}`} title="Delete" disabled={table.rows.length < (parameter.mayBeEmpty ? 1 : 2)} onclick={() => writeRows(table, table.rows.filter((_cells, at) => at !== row))}></button>
{/snippet}

<div class="pgrid prow">
  <div class="lab">
    <label for={parameter.kind === "switch" ? undefined : fieldId} title={hint}>{parameter.label}</label>
    {#if auto !== null}
      <span class="autocap">
        <span class="caption">auto</span>
        <input
          type="checkbox"
          class="switch"
          aria-label={auto.label}
          checked={held(auto.id) === true}
          disabled={pending[auto.id] === true}
          onchange={(event) => onControl(auto.id, event.currentTarget.checked)}
        />
        {#if pending[auto.id] === true}
          <span class="pending">pending</span>
        {/if}
        {#if outcomes[auto.id] !== undefined && (outcomes[auto.id].outcome === "coerced" || outcomes[auto.id].outcome === "rejected")}
          <span class="outcome-{outcomes[auto.id].outcome}">
            {outcomeText(outcomes[auto.id].outcome, outcomes[auto.id].value, outcomes[auto.id].message, auto.unit, auto.ranges)}
          </span>
        {/if}
      </span>
    {/if}
  </div>
  {#if parameter.kind === "table"}
    {@const table = tableOf(parameter.readOnly ? value : shownValue)}
    <div class="tablebox">
      {#if table === null}
        {#if pending[parameter.id] !== true}
          <span class="roval">no values</span>
          <button onclick={() => readTable()}>Read from the device</button>
        {/if}
      {:else}
        {#if turned(table)}
          <table class="turned" aria-label={parameter.label}>
            <tbody>
              {#each table.columns as id, column (id)}
                <tr>
                  <th>{headOf(table, column)}</th>
                  {#each table.rows as cells, row (row)}
                    <td>{@render cellBox(table, cells[column], row, column)}</td>
                  {/each}
                </tr>
              {/each}
              <tr>
                <th aria-label="Delete"></th>
                {#each table.rows as _cells, row (row)}
                  <td>{@render trash(table, row)}</td>
                {/each}
              </tr>
            </tbody>
          </table>
        {:else}
          <table aria-label={parameter.label}>
            <thead>
              <tr>
                {#each table.columns as id, column (id)}
                  <th>{headOf(table, column)}</th>
                {/each}
                {#if !parameter.readOnly}
                  <th aria-label="Delete"></th>
                {/if}
              </tr>
            </thead>
            <tbody>
              {#each table.rows as cells, row (row)}
                <tr>
                  {#each cells as cell, column (column)}
                    <td>{@render cellBox(table, cell, row, column)}</td>
                  {/each}
                  {#if !parameter.readOnly}
                    <td>{@render trash(table, row)}</td>
                  {/if}
                </tr>
              {/each}
            </tbody>
          </table>
        {/if}
        {#if !parameter.readOnly}
          <button aria-label={`Add ${parameter.label} row`} onclick={() => writeRows(table, [...table.rows, table.rows.at(-1) ?? firstRow(table)])}>+ Add</button>
        {/if}
      {/if}
    </div>
  {:else if parameter.kind === "readonly"}
    <span class="box roval">{typeof value === "boolean" ? (value ? "yes" : "no") : typeof value === "number" ? parts(value).mantissa : value === "" ? "none" : formatReadonly(value, parameter.unit)}</span>
    {#if typeof value === "number"}
      <span class="unitcol">{parts(value).unit}</span>
    {/if}
  {:else if parameter.kind === "switch"}
    <input
      type="checkbox"
      class="switch"
      id={fieldId}
      aria-label={parameter.label}
      checked={held(parameter.id) === true}
      indeterminate={held(parameter.id) === null}
      title={hint}
      disabled={!mainWritable}
      onchange={(event) => onControl(parameter.id, event.currentTarget.checked)}
    />
  {:else if parameter.kind === "select"}
    <select
      class="box wide"
      id={fieldId}
      aria-label={parameter.label}
      value={choiceValue}
      disabled={!mainWritable}
      onchange={(event) => onControl(parameter.id, event.currentTarget.value)}
    >
      {#if !choiceKnown && choiceValue !== ""}
        <option value={choiceValue}>{choiceValue}</option>
      {/if}
      {#if choiceValue === ""}
        <option value="">—</option>
      {/if}
      {#each parameter.options as option (String(option.value))}
        <option value={String(option.value)}>{option.label}</option>
      {/each}
    </select>
  {:else if parameter.kind === "text"}
    <input
      class="box wide"
      type="text"
      id={fieldId}
      value={fieldText(parameter.id)}
      aria-label={parameter.label}
      aria-invalid={invalid[parameter.id] === true ? "true" : undefined}
      class:invalid={invalid[parameter.id] === true}
      disabled={!mainWritable}
      oninput={(event) => onInput(parameter.id, event.currentTarget.value)}
      onkeydown={(event) => {
        if (event.key === "Enter") {
          commitText(parameter.id, parameter);
        }
      }}
      onblur={() => commitText(parameter.id, parameter)}
    />
  {:else}
    <!-- A number input would not accept `100 MHz`. -->
    <input
      class="box"
      type="text"
      inputmode="decimal"
      id={fieldId}
      aria-label={parameter.label}
      value={fieldText(parameter.id)}
      placeholder={unknown ? "—" : ""}
      title={hint}
      readonly={auto !== null && autoOn}
      aria-invalid={invalid[parameter.id] === true ? "true" : undefined}
      class:invalid={invalid[parameter.id] === true}
      disabled={parameter.readOnly}
      oninput={(event) => onInput(parameter.id, event.currentTarget.value)}
      onkeydown={(event) => {
        if (event.key === "Enter") {
          commitText(parameter.id, parameter);
        }
      }}
      onchange={() => commitText(parameter.id, parameter)}
      onblur={() => onLeave(parameter.id, parameter)}
      data-revert="own"
      data-step={step}
      {...{ onstep: onStep }}
    />
  <span class="unitcol">{parameter.kind === "number" || parameter.kind === "readonly" ? besideUnit : parameter.unit}</span>
  {#if parameter.slider !== null && !si && !unknown}
    <!-- Auto-placement would put the unit column under the label without this order. -->
    {@const slider = parameter.slider}
      {@const domain = sliderInput(slider)}
      <input
        class="slider"
        type="range"
        aria-label={`${parameter.label} slider`}
        min={domain.min}
        max={domain.max}
        step={domain.step}
        value={sliderText()}
        disabled={!mainWritable}
        onchange={(event) => onControl(parameter.id, sliderValue(slider, Number(event.currentTarget.value)))}
      />
    {/if}
    {#if parameter.options.length > 0 && !si}
      <select
        class="slider"
        aria-label={`${parameter.label} allowed values`}
        value={String(held(parameter.id) ?? "")}
        disabled={!mainWritable}
        onchange={(event) => onControl(parameter.id, Number(event.currentTarget.value))}
      >
        {#each parameter.options as option (String(option.value))}
          <option value={String(option.value)}>{option.label}</option>
        {/each}
      </select>
    {/if}
  {/if}
  {#if messages[parameter.id] !== undefined}
    <span class="field-message">{messages[parameter.id]}</span>
  {/if}
  {#if pending[parameter.id] === true}
    <span class="pending">{parameter.kind === "table" && parameter.readOnly ? "reading…" : "pending"}</span>
  {/if}
  {#if outcomes[parameter.id] !== undefined && (outcomes[parameter.id].outcome === "coerced" || outcomes[parameter.id].outcome === "rejected")}
    <span class="outcome-{outcomes[parameter.id].outcome}">
      {outcomeText(outcomes[parameter.id].outcome, outcomes[parameter.id].value, outcomes[parameter.id].message, parameter.unit, parameter.ranges)}
    </span>
  {/if}
</div>

<style>
  .cell-reason {
    display: block;
    font-size: 0.8em;
    color: var(--danger);
  }
  .prow {
    padding: 0.15rem 0;
  }
  .autocap {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    margin-left: 0.6rem;
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .roval {
    font-size: 0.85em;
    text-align: right;
    color: var(--text-dim);
  }
  input[readonly].box {
    color: var(--text-dim);
    background: var(--surface-2);
  }
  .tablebox {
    grid-column: 1 / -1;
    max-height: 12rem;
    overflow: auto;
    font-size: 0.8em;
  }
  .tablebox table {
    width: 100%;
    border-collapse: collapse;
  }
  .tablebox th,
  .tablebox td {
    border: var(--border-w) solid var(--border);
    padding: 0 0.25rem;
    text-align: right;
  }
  .tablebox th {
    position: sticky;
    top: 0;
    background: var(--surface-2);
  }
  .tablebox:has(.turned) {
    max-height: none;
  }
  .tablebox .turned {
    width: auto;
  }
  .tablebox .turned th {
    position: sticky;
    left: 0;
    text-align: left;
  }
  .tablebox .turned td {
    min-width: 5rem;
    text-align: center;
  }
  .tablebox td:has(input, select) {
    padding: 0;
  }
  .tablebox select {
    width: 100%;
    padding: 0;
    font: inherit;
  }
  .tablebox input {
    width: 100%;
    min-width: 2.2rem;
    padding: 0 0.15rem;
    text-align: right;
    font: inherit;
  }
  .slider {
    grid-column: 2 / 4;
    width: 100%;
    min-width: 0;
  }
  .field-message,
  .outcome-rejected {
    grid-column: 2 / 4;
    color: var(--danger);
    font-size: 0.8em;
  }
  .outcome-coerced {
    grid-column: 2 / 4;
    color: var(--warn);
    font-size: 0.8em;
  }
  .pending {
    grid-column: 2 / 4;
    color: var(--text-dim);
    font-size: 0.8em;
  }
</style>