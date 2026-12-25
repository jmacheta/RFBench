<script lang="ts">
  import { onDestroy } from "svelte";
  import { convertText, siUnit, sliderInput, sliderPosition, sliderValue, type JsonValue, type ParameterModel, type TableValue } from "./lib/panel";
  import { display_digits, errorMessage, fieldParts, formatQuantity, formatReadonly, isQuantityText, numberText, outcomeText, readAlike } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  // One parameter row of a chip: the grid `label | value box | unit column`, the auto switch under its label, and the
  // message under the box.
  let {
    client,
    deviceId,
    parameter,
    value,
    autoValue,
    onSettingsSequence,
    onWrite,
    offset = 0,
  }: {
    client: ProtocolClient;
    deviceId: string;
    parameter: ParameterModel;
    value: JsonValue | undefined;
    autoValue: JsonValue | undefined;
    onSettingsSequence?: (sequence: number) => void;
    onWrite?: (label: string) => (refused?: string) => void; // told of each write; the returned function ends it
    offset?: number; // shown value − the device's, for a level shown in another unit than the device holds
  } = $props();

  /** The outcome of the last write to one id; only coerced and rejected are shown. */
  interface Outcome {
    outcome: string;
    value: JsonValue | null;
    message: string;
  }

  /** The result entries of one `device.write` response. */
  interface WriteResult {
    id: string;
    outcome: string;
    value: JsonValue | null;
    message: string;
  }

  /** The whole `device.write` response. */
  interface WriteResponse {
    results: WriteResult[];
    settings_sequence: number;
  }

  let drafts = $state<Record<string, string>>({});
  let pending = $state<Record<string, boolean>>({});
  let outcomes = $state<Record<string, Outcome>>({});
  // What was sent and not yet answered: a write can wait out a long sweep, and the box shows it meanwhile.
  let sent = $state<Record<string, JsonValue>>({});
  let invalid = $state<Record<string, boolean>>({});
  // The reason a field's text is no value of the parameter, shown beside the field.
  let messages = $state<Record<string, string>>({});
  // The DOM controls (switch, select, slider) keep a local value: after a rejected write the prop does not change,
  // so the binding alone would not move the control back.
  let mirrors = $state<Record<string, JsonValue | null>>({});

  const auto = $derived(parameter.auto);
  const autoOn = $derived(autoValue === true);
  const shownValue = $derived(pending[parameter.id] === true ? sent[parameter.id] : value);
  // A device that cannot tell a value: no invented slider position and no empty box that reads as a fault.
  const unknown = $derived(shownValue === undefined || shownValue === null);
  const hint = $derived([parameter.description, parameter.range === "" ? "" : `Range: ${parameter.range}`].filter((part) => part !== "").join("\n"));
  // The main control is disabled for `read` access; the number box of an auto switch that is on
  // stays focusable and copyable, read-only instead.
  const mainWritable = $derived(!parameter.readOnly && !(auto !== null && autoOn));
  // An SI field (Hz, s) shows its value in the unit with the shortest exact representation; the others keep the display
  // prefix rule. Either way the mantissa sits in the box and the unit in its column.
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

  $effect(() => {
    for (const [id, current] of sources) {
      if (!pending[id]) {
        mirrors[id] = current;
      }
    }
  });

  /** The mirrored value of one id, for the DOM controls. */
  function mirror(id: string): JsonValue | null {
    return mirrors[id] ?? null;
  }

  /** The parts of a number value: the mantissa of the box and the unit of the unit column. */
  function parts(current: JsonValue | undefined): { mantissa: string; unit: string } {
    if (typeof current !== "number") {
      return { mantissa: typeof current === "string" ? current : "", unit: parameter.unit };
    }
    return fieldParts(current, parameter.unit, digits);
  }

  /** The text of one id's field: what is typed, else the value's mantissa. */
  function fieldText(id: string): string {
    if (drafts[id] !== undefined) {
      return drafts[id];
    }
    return parts(shownValue).mantissa;
  }

  let gone = false;
  onDestroy(() => (gone = true));

  /**
   * Sends one change as a single-entry write and shows the response's outcome beside the field.
   *
   * @param id the parameter id
   * @param next the value to send
   */
  function sendWrite(id: string, next: JsonValue): void {
    sent[id] = next;
    pending[id] = true;
    delete outcomes[id];
    const written = onWrite?.(id === parameter.id ? parameter.label : (auto?.label ?? parameter.label));
    // Why the device refused it, told in the card's status strip when the field is gone by then.
    let refused: string | undefined;
    const moved = (current: JsonValue | null, by: number): JsonValue | null => (id === parameter.id && typeof current === "number" ? current + by : current);
    client
      .request<WriteResponse>("device.write", { device: deviceId, changes: [[id, moved(next, -offset)]] })
      .then((result) => {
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
        // The plots grey frames older than the last write, so the response's sequence goes up.
        onSettingsSequence?.(result.settings_sequence);
      })
      .catch((reason: unknown) => {
        // An error means the write was not carried out; it reads like a rejection beside the field.
        pending[id] = false;
        outcomes[id] = { outcome: "rejected", value: null, message: errorMessage(reason) };
        refused = errorMessage(reason);
      })
      .finally(() => written?.(gone ? refused : undefined));
  }

  /**
   * Commits the typed text of a field: converts it for the parameter's type — snapping it to the nearest allowed
   * value — or shows the reason beside the field and sends nothing when the text is no value of the type.
   *
   * @param id the parameter id
   * @param target the parameter whose type converts the text
   */
  function commitText(id: string, target: ParameterModel): void {
    if (drafts[id] === undefined) {
      return; // nothing typed since the last commit
    }
    const converted = convertText(target, drafts[id], parts(shownValue).unit);
    if (!converted.ok) {
      invalid[id] = true; // no write; the field shows the reason, and the value again once it is left
      messages[id] = converted.reason;
      return;
    }
    invalid[id] = false;
    delete messages[id];
    delete drafts[id];
    sendWrite(id, converted.value);
  }

  /**
   * Stores what the user typed into a field and clears its mark and message.
   *
   * @param id the parameter id
   * @param text the field text
   */
  function onInput(id: string, text: string): void {
    drafts[id] = text;
    invalid[id] = false;
    delete messages[id];
  }

  /**
   * Sends the value of a DOM control (switch, select, slider) right away.
   *
   * @param id the parameter id
   * @param next the new value
   */
  function onControl(id: string, next: JsonValue): void {
    mirrors[id] = next;
    sendWrite(id, next);
  }

  /** Leaving a field commits its text; one that is no value gives way to the value, and the reason stays beside it. */
  function onLeave(id: string, target: ParameterModel): void {
    commitText(id, target);
    if (invalid[id] === true) {
      delete drafts[id];
      invalid[id] = false;
    }
  }

  /** One step of the arrows or the wheel on a parameter with a list of values: the next one of them. */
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

  // What the arrows step in: whole numbers and decibels by one, anything else by its second digit.
  const step = $derived(parameter.type === "integer" || parameter.unit.toLowerCase().includes("db") ? 1 : undefined);

  /** The unit beside the field: a typed text that names its own unit needs none. */
  const besideUnit = $derived(/[a-zµμ%°]/i.test((drafts[parameter.id] ?? "").replace(/e[+-]?\d+/i, "")) ? "" : parts(shownValue).unit);

  /** The value as a table, or null before one was read. */
  function tableOf(current: JsonValue | undefined): TableValue | null {
    const table = current as unknown as TableValue | null | undefined;
    if (!Array.isArray(table?.columns) || !Array.isArray(table?.rows)) {
      return null;
    }
    // A value that names no columns takes the schema's.
    return { columns: table.columns.length > 0 ? table.columns : parameter.columns, rows: table.rows };
  }

  /** Reads a table from the device: some are read by id only. The values arrive as a `device.values` event. */
  function readTable(): void {
    client.request("device.read", { device: deviceId, ids: [parameter.id], refresh: true }).catch((reason: unknown) => {
      outcomes[parameter.id] = { outcome: "rejected", value: null, message: errorMessage(reason) };
    });
  }

  /** Writes the whole table with one cell changed; a number cell takes a decimal comma too. */
  function writeCell(table: TableValue, row: number, column: number, text: string): void {
    const old = table.rows[row][column];
    const number = Number(text.trim().replace(",", "."));
    const cell = typeof old === "number" && text.trim() !== "" && Number.isFinite(number) ? number : text;
    const rows = table.rows.map((cells, at) => (at === row ? cells.map((held, index) => (index === column ? cell : held)) : cells));
    sendWrite(parameter.id, { columns: table.columns, rows });
  }

  /** The number the slider input holds: the position of the current value (sliderPosition). */
  function sliderText(): string {
    const slider = parameter.slider;
    if (slider === null) {
      return "0";
    }
    const current = mirror(parameter.id);
    return String(sliderPosition(slider, typeof current === "number" ? current : slider.min));
  }

  // The id names the field of one device's card: two cards of two devices draw the same parameter ids, and a label
  // associates with the first element of its id in the document.
  const fieldId = $derived(`${deviceId}-param-${parameter.id}`);

  // The select's value and whether the catalog names it: a device value outside its choices gets an extra option, for
  // the select would otherwise render blank.
  const choiceValue = $derived(String(mirror(parameter.id) ?? ""));
  const choiceKnown = $derived(parameter.options.some((option) => String(option.value) === choiceValue));
</script>

<div class="pgrid prow">
  <div class="lab">
    <label for={parameter.kind === "switch" ? undefined : fieldId} title={hint}>{parameter.label}</label>
    {#if auto !== null}
      <!-- The auto caption sits under its label, indented, above the switch. -->
      <span class="autocap">
        <span class="caption">auto</span>
        <input
          type="checkbox"
          class="switch"
          aria-label={auto.label}
          checked={mirror(auto.id) === true}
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
    {@const table = tableOf(value)}
    <div class="tablebox">
      {#if table === null}
        <span class="roval">no value yet</span>
        <button onclick={() => readTable()}>Read</button>
      {:else}
        <table aria-label={parameter.label}>
          <thead>
            <tr>
              {#each table.columns as column (column)}
                <th>{column}</th>
              {/each}
            </tr>
          </thead>
          <tbody>
            {#each table.rows as cells, row (row)}
              <tr>
                {#each cells as cell, column (column)}
                  <td>
                    {#if parameter.readOnly}
                      {typeof cell !== "number" ? String(cell ?? "") : table.columns[column] === "frequency" ? formatQuantity(cell, "Hz") : numberText(cell)}
                    {:else}
                      <input
                        type="text"
                        aria-label={`${parameter.label} row ${row + 1} ${table.columns[column]}`}
                        value={typeof cell === "number" ? numberText(cell) : String(cell ?? "")}
                        onchange={(event) => writeCell(table, row, column, event.currentTarget.value)}
                      />
                    {/if}
                  </td>
                {/each}
              </tr>
            {/each}
          </tbody>
        </table>
      {/if}
    </div>
  {:else if parameter.kind === "readonly"}
    <!-- The read-only number keeps the box/unit split; a text or null shows its whole value. -->
    <span class="box roval">{typeof value === "boolean" ? (value ? "yes" : "no") : typeof value === "number" ? parts(value).mantissa : formatReadonly(value, parameter.unit)}</span>
    {#if typeof value === "number"}
      <span class="unitcol">{parts(value).unit}</span>
    {/if}
  {:else if parameter.kind === "switch"}
    <input
      type="checkbox"
      class="switch"
      id={fieldId}
      aria-label={parameter.label}
      checked={mirror(parameter.id) === true}
      indeterminate={mirror(parameter.id) === null}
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
        <!-- The device's value is not in the catalog: an extra option carries it. -->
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
    <!-- The field takes SI-prefixed text (`100 MHz`, `450M`), which a number input would not accept. -->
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
    <!-- The unit column sits before the slider in the DOM: a slider spans the box and unit columns of its own row, and
         auto-placement would put the unit column under the label without this order. -->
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
      <!-- The allowed values as a select beside the field; the field stays typeable so the device can coerce. -->
      <select
        class="slider"
        aria-label={`${parameter.label} allowed values`}
        value={String(mirror(parameter.id) ?? "")}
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
    <span class="pending">pending</span>
  {/if}
  {#if outcomes[parameter.id] !== undefined && (outcomes[parameter.id].outcome === "coerced" || outcomes[parameter.id].outcome === "rejected")}
    <span class="outcome-{outcomes[parameter.id].outcome}">
      {outcomeText(outcomes[parameter.id].outcome, outcomes[parameter.id].value, outcomes[parameter.id].message, parameter.unit, parameter.ranges)}
    </span>
  {/if}
</div>

<style>
  .prow {
    padding: 0.15rem 0;
  }
  .autocap {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    margin-left: 0.6rem; /* indented so it visibly belongs to the label above it */
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .roval {
    font-family: var(--font-readout);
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
    font-family: var(--font-readout);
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
  .tablebox input {
    width: 100%;
    min-width: 4rem;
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