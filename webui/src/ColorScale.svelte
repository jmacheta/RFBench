<script lang="ts">
  import { tick } from "svelte";
  import type { Range } from "./lib/axis";
  import { numberText, parseQuantity } from "./lib/format";
  import { palette_labels, paletteCss, palettes } from "./lib/waterfall";

  let {
    range,
    unit,
    manual,
    palette,
    onRange,
    onPalette,
  }: {
    range: Range | null; // null before the first frame
    unit: string;
    manual: boolean;
    palette: string;
    onRange: (range: Range | null) => void; // null returns to the held scale
    onPalette: (palette: string) => void;
  } = $props();

  const shown = (value: number | undefined): string => (value === undefined ? "" : numberText(+value.toPrecision(6)));

  function type(end: "min" | "max", input: HTMLInputElement): void {
    const typed = parseQuantity(input.value, unit);
    const next = range === null ? null : { ...range, [end]: typed.ok ? typed.value : NaN };
    if (next !== null && next.min < next.max) {
      onRange(next);
    }
    // Also when the value did not change, or what was typed stays.
    void tick().then(() => (input.value = shown(range?.[end])));
  }
</script>

<div class="bar" role="group" aria-label="Colour scale">
  <input type="text" inputmode="decimal" data-step="1" aria-label="Colour scale minimum" value={shown(range?.min)} onchange={(event) => type("min", event.currentTarget)} />
  <span class="ramp" style:background={paletteCss(palette)}></span>
  <input type="text" inputmode="decimal" data-step="1" aria-label="Colour scale maximum" value={shown(range?.max)} onchange={(event) => type("max", event.currentTarget)} />
  <span class="ends">{unit}</span>
  <button disabled={!manual} title="Back to the scale the data gives" onclick={() => onRange(null)}>Auto</button>
  <select aria-label="Palette" value={palette} onchange={(event) => onPalette(event.currentTarget.value)}>
    {#each Object.keys(palettes) as id (id)}
      <option value={id}>{palette_labels[id]}</option>
    {/each}
  </select>
</div>

<style>
  .bar {
    display: flex;
    align-items: center;
    gap: 0.4rem;
    flex: none;
    padding: 0.15rem 0;
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .ramp {
    flex: 1;
    height: 0.6rem;
  }
  input {
    width: 5.5rem;
  }
</style>
