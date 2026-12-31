<script lang="ts">
  import { fieldParts, numberText, parseQuantity } from "./lib/format";

  /** Box and unit column of a `.pgrid`; a reason stays until the field is focused, edited or its value changes. */
  let {
    id,
    label,
    value,
    unit,
    onSet,
    onClear,
    check,
    plain = false,
    emptyUnit = unit,
    placeholder,
    disabled = false,
    title,
    step,
  }: {
    id: string;
    label: string;
    value: number | undefined;
    unit: string;
    onSet: (value: number) => void;
    onClear?: () => void; // the field may stay empty
    check?: (value: number) => string; // why not, or ""
    plain?: boolean; // shown in `unit`, no prefix
    emptyUnit?: string; // unit column and unit of a bare number while there is no value
    placeholder?: string;
    disabled?: boolean;
    title?: string;
    step?: string;
  } = $props();

  const shown = $derived(value === undefined ? { mantissa: "", unit: emptyUnit } : plain ? { mantissa: numberText(value), unit } : fieldParts(value, unit));
  let reason = $state("");
  const held = $derived(value);
  $effect(() => {
    void held;
    reason = "";
  });

  function commit(input: HTMLInputElement): void {
    if (onClear !== undefined && input.value.trim() === "") {
      reason = "";
      onClear();
    } else {
      const parsed = parseQuantity(input.value, unit, shown.unit);
      reason = parsed.ok ? (check?.(parsed.value) ?? "") : parsed.reason;
      if (!parsed.ok || reason !== "") {
        return;
      }
      onSet(parsed.value);
    }
    input.value = shown.mantissa; // also when the value stays as it was
  }

  /** The box goes back; the reason stays, so that leaving with Tab is not silent. */
  function leave(input: HTMLInputElement): void {
    if (reason !== "") {
      input.value = shown.mantissa;
    }
  }
</script>

<input
  class="box"
  type="text"
  inputmode="decimal"
  {id}
  aria-label={label}
  aria-invalid={reason !== ""}
  aria-describedby={reason !== "" ? `${id}-reason` : undefined}
  {placeholder}
  {disabled}
  {title}
  data-step={step}
  value={shown.mantissa}
  onchange={(event) => commit(event.currentTarget)}
  onfocus={() => (reason = "")}
  oninput={() => (reason = "")}
  onfocusout={(event) => leave(event.currentTarget)}
/>
<span class="unitcol">{shown.unit}</span>
{#if reason !== ""}
  <span class="reason" id="{id}-reason" role="alert">{reason}</span>
{/if}

<style>
  .reason {
    grid-column: 1 / -1;
    flex-basis: 100%;
    font-size: 0.8em;
    color: var(--danger);
  }
</style>
