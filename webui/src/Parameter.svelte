<script lang="ts">
  import { convertText, type JsonValue, type ParameterModel } from "./lib/panel";
  import { errorMessage, formatQuantity, formatReadonly, field_digits, outcomeText } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    parameter,
    value,
    autoValue,
    writable,
    onSettingsSequence,
  }: {
    client: ProtocolClient;
    deviceId: string;
    parameter: ParameterModel;
    value: JsonValue | undefined;
    autoValue: JsonValue | undefined;
    writable: boolean;
    onSettingsSequence?: (sequence: number) => void;
  } = $props();

  /** The outcome of the last write to one id; only coerced and rejected are shown (doc/webui.md#screens). */
  interface Outcome {
    outcome: string;
    value: JsonValue | null;
    message: string;
  }

  /** The result entries of one `device.write` response (doc/protocol.md). */
  interface WriteResult {
    id: string;
    outcome: string;
    value: JsonValue | null;
    message: string;
  }

  /** The whole `device.write` response (doc/protocol.md). */
  interface WriteResponse {
    results: WriteResult[];
    settings_sequence: number;
  }

  let drafts = $state<Record<string, string>>({});
  let pending = $state<Record<string, boolean>>({});
  let outcomes = $state<Record<string, Outcome>>({});
  let invalid = $state<Record<string, boolean>>({});
  // The reason a field's text is no value of the parameter, shown beside the field (doc/webui.md#screens).
  let messages = $state<Record<string, string>>({});
  // The DOM controls (switch, select, slider) keep a local value: after a rejected write the prop does not change,
  // so the binding alone would not move the control back.
  let mirrors = $state<Record<string, JsonValue | null>>({});

  const auto = $derived(parameter.auto);
  const autoOn = $derived(autoValue === true);
  // The main control is read-only without control, for `read` access, and while its auto switch is on.
  const mainWritable = $derived(writable && !parameter.readOnly && !(auto !== null && autoOn));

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

  /** The text of one id's field: what is typed, else the value with its SI prefix at most {@link field_digits} digits (doc/webui.md#screens). */
  function fieldText(id: string): string {
    if (drafts[id] !== undefined) {
      return drafts[id];
    }
    const current = value;
    if (typeof current === "number") {
      return formatQuantity(current, parameter.unit, field_digits);
    }
    return typeof current === "string" ? current : "";
  }

  /**
   * Sends one change as a single-entry write and shows the response's outcome beside the field.
   *
   * @param id the parameter id
   * @param next the value to send
   */
  function sendWrite(id: string, next: JsonValue): void {
    pending[id] = true;
    delete outcomes[id];
    client
      .request<WriteResponse>("device.write", { device: deviceId, changes: [[id, next]] })
      .then((result) => {
        pending[id] = false;
        for (const entry of result.results) {
          if (entry.id === id) {
            outcomes[id] = { outcome: entry.outcome, value: entry.value, message: entry.message };
          }
        }
        // The plots grey frames older than the last write, so the response's sequence goes up (doc/webui.md#screens).
        onSettingsSequence?.(result.settings_sequence);
      })
      .catch((reason: unknown) => {
        // An error means the write was not carried out; it reads like a rejection beside the field.
        pending[id] = false;
        outcomes[id] = { outcome: "rejected", value: null, message: errorMessage(reason) };
      });
  }

  /**
   * Commits the typed text of a field: converts it for the parameter's type, or shows the reason beside the field and
   * sends nothing when the text is no value of the type.
   *
   * @param id the parameter id
   * @param target the parameter whose type converts the text
   */
  function commitText(id: string, target: ParameterModel): void {
    if (drafts[id] === undefined) {
      return; // nothing typed since the last commit
    }
    const converted = convertText(target, drafts[id]);
    if (!converted.ok) {
      invalid[id] = true; // no write; the field keeps the text and shows the reason (doc/webui.md#screens)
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

  // The slider of a log_scale parameter spans min..max on a log scale: its input holds the position 0..1.
  const logSlider = $derived(parameter.slider !== null && parameter.slider.log && parameter.slider.min > 0);

  /**
   * Maps a log slider position to the value it stands for.
   *
   * @param pos the position 0..1
   *
   * @return the value, min * (max / min) ^ pos
   */
  function fromPos(pos: number): number {
    const slider = parameter.slider;
    if (slider === null || !logSlider) {
      return pos;
    }
    return slider.min * Math.pow(slider.max / slider.min, pos);
  }

  /**
   * Maps a value to its log slider position, clamped into 0..1.
   *
   * @param value the parameter value
   *
   * @return the position the slider shows
   */
  function toPos(value: number): number {
    const slider = parameter.slider;
    if (slider === null || !logSlider) {
      return value;
    }
    const pos = Math.log(value / slider.min) / Math.log(slider.max / slider.min);
    return Math.min(1, Math.max(0, pos));
  }

  /** The number the slider input holds: the value's position, or the value itself on a linear slider. */
  function sliderText(): string {
    const slider = parameter.slider;
    const current = mirror(parameter.id);
    const number = typeof current === "number" ? current : slider === null ? 0 : slider.min;
    return String(toPos(number));
  }

  // The id names the field of one device's card: two cards of two devices draw the same parameter ids, and a label
  // associates with the first element of its id in the document.
  const fieldId = $derived(`${deviceId}-param-${parameter.id}`);
</script>

<div class="parameter">
  <label for={fieldId} title={parameter.description}>{parameter.label}</label>
  {#if parameter.kind === "readonly"}
    <span class="readonly-value">{formatReadonly(value, parameter.unit)}</span>
  {:else if parameter.kind === "switch"}
    <input
      type="checkbox"
      id={fieldId}
      checked={mirror(parameter.id) === true}
      disabled={!mainWritable}
      onchange={(event) => onControl(parameter.id, event.currentTarget.checked)}
    />
  {:else if parameter.kind === "select"}
    <select
      id={fieldId}
      value={String(mirror(parameter.id) ?? "")}
      disabled={!mainWritable}
      onchange={(event) => onControl(parameter.id, event.currentTarget.value)}
    >
      {#each parameter.options as option (String(option.value))}
        <option value={String(option.value)}>{option.label}</option>
      {/each}
    </select>
  {:else if parameter.kind === "text"}
    <input
      type="text"
      id={fieldId}
      value={fieldText(parameter.id)}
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
    <!-- The field takes SI-prefixed text (`100 MHz`), which a number input would not accept. -->
    <input
      type="text"
      inputmode="decimal"
      id={fieldId}
      value={fieldText(parameter.id)}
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
    {#if parameter.slider !== null}
      <input
        type="range"
        aria-label={`${parameter.label} slider`}
        min={logSlider ? 0 : parameter.slider.min}
        max={logSlider ? 1 : parameter.slider.max}
        step={logSlider ? 0.001 : parameter.slider.step ?? "any"}
        value={sliderText()}
        disabled={!mainWritable}
        onchange={(event) => onControl(parameter.id, fromPos(Number(event.currentTarget.value)))}
      />
    {/if}
    {#if parameter.options.length > 0}
      <!-- The allowed values as a select beside the field; the field stays typeable so the device can coerce. -->
      <select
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
  <!-- The number field carries its unit in its text (`100 MHz`), so only the other controls get the unit beside them. -->
  {#if parameter.unit !== "" && parameter.kind !== "number"}
    <span class="unit">{parameter.unit}</span>
  {/if}
  {#if auto !== null}
    <label class="auto-switch">
      <input
        type="checkbox"
        checked={mirror(auto.id) === true}
        disabled={!writable || pending[auto.id] === true}
        onchange={(event) => onControl(auto.id, event.currentTarget.checked)}
      />
      {auto.label}
    </label>
    {#if pending[auto.id] === true}
      <span class="pending">pending</span>
    {/if}
    {#if outcomes[auto.id] !== undefined && (outcomes[auto.id].outcome === "coerced" || outcomes[auto.id].outcome === "rejected")}
      <span class="outcome-{outcomes[auto.id].outcome}">
        {outcomeText(outcomes[auto.id].outcome, outcomes[auto.id].value, outcomes[auto.id].message, auto.unit)}
      </span>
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
      {outcomeText(outcomes[parameter.id].outcome, outcomes[parameter.id].value, outcomes[parameter.id].message, parameter.unit)}
    </span>
  {/if}
</div>

<style>
  .parameter {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    flex-wrap: wrap;
    padding: 0.2rem 0;
  }
  .parameter label {
    /* The rail's card is narrow: wide field labels would push the controls out of it. */
    min-width: 5.5rem;
    font-size: 0.9em;
  }
  /* The card's field column is narrow: each field control takes a line of its own; min-width: 0 lets it shrink below
     its intrinsic one, which flex alone does not do. A switch keeps its own size. */
  .parameter input[type="text"],
  .parameter input[type="range"],
  .parameter select {
    min-width: 0;
    width: 100%;
  }
  .readonly-value,
  .unit,
  .pending {
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .outcome-coerced {
    color: #9a6700;
    font-size: 0.8em;
  }
  .outcome-rejected {
    color: #d13c1e;
    font-size: 0.8em;
  }
  .field-message {
    color: #d13c1e;
    font-size: 0.8em;
  }
  input[aria-invalid="true"] {
    border-color: #d13c1e;
  }
</style>