<script lang="ts">
  import { fieldParts, parseQuantity } from "./lib/format";

  /** Box and unit column of a `.pgrid`; a text that does not read stays, with the reason under it. */
  let { id, label, value, unit, onSet }: { id: string; label: string; value: number; unit: string; onSet: (value: number) => void } = $props();

  const shown = $derived(fieldParts(value, unit));
  let reason = $state("");

  function commit(input: HTMLInputElement): void {
    const parsed = parseQuantity(input.value, unit, shown.unit);
    reason = parsed.ok ? "" : parsed.reason;
    if (parsed.ok) {
      input.value = fieldParts(parsed.value, unit).mantissa;
      onSet(parsed.value);
    }
  }
</script>

<input class="box" type="text" inputmode="decimal" {id} aria-label={label} value={shown.mantissa} onchange={(event) => commit(event.currentTarget)} />
<span class="unitcol">{shown.unit}</span>
{#if reason !== ""}
  <p class="message">{reason}</p>
{/if}

<style>
  .message {
    grid-column: 1 / -1;
    margin: 0;
    font-size: 0.8em;
    color: var(--danger);
  }
</style>
