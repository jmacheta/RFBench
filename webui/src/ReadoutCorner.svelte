<script lang="ts">
  import { cornerNumber } from "./lib/readout";
  import type { CornerRow, LimitCorner } from "./lib/measure";
  import type { MeasurementHeadline } from "./lib/measurement";

  let { rows, limits = [], measurement = null, warnings = [], results = [], onMenu }: {
    rows: CornerRow[];
    limits?: LimitCorner[];
    measurement?: MeasurementHeadline | null;
    warnings?: string[];
    results?: { label: string; value: string }[];
    onMenu?: (event: MouseEvent, id: string) => void;
  } = $props();

  const found = $derived(rows.filter((row) => row.found));
  const common = $derived(found.length > 0 && found[0].warn !== "" && found.every((row) => row.warn === found[0].warn) ? found[0].warn : "");
</script>

<!-- No live region: it would announce every frame. -->
{#if rows.length > 0 || limits.length > 0 || measurement !== null || warnings.length > 0 || results.length > 0}
  <div class="frame">
  <div class="rocorner" role="list" data-testid="readout-corner" aria-label="Marker readouts">
    {#each rows as row (row.id)}
      <div class="r" class:act={row.active} data-marker={row.id} role="listitem" oncontextmenu={(event) => onMenu?.(event, row.id)}>
        <span class="nm">{row.id}</span>
        {#if row.found}
          <span class="num x">{row.x}</span>
          <span class="u">{row.xu}</span>
          <span class="num y">{row.y}</span>
          <span class="u">{row.yu}</span>
          <span class="num d">{row.delta}</span>
          <span class="extra">{row.extra}</span>
          <span class="warn">{row.warn !== "" && common === "" ? `⚠ ${row.warn}` : ""}</span>
        {:else}
          <span class="nf">{row.note}</span>
        {/if}
      </div>
    {/each}
    {#if common !== ""}
      <span class="warn all">⚠ {common}</span>
    {/if}
    {#if measurement !== null}
      <div class="r" data-testid="measurement-corner">
        <span class="nm">{measurement.label}</span>
        {#if measurement.value !== ""}
          <span class="num">{measurement.value}</span>
          <span class="u">{measurement.unit}</span>
        {:else}
          <span class="nf">{measurement.note === "" ? "no result" : measurement.note}</span>
        {/if}
      </div>
      {#if measurement.verdict !== undefined}
        <div class="r" data-result="Limit" data-testid="verdict-corner">
          <span class="nm">Limit</span>
          <span class="nf verdict" class:fail={measurement.verdict.fail}>{measurement.verdict.text}</span>
        </div>
      {/if}
    {/if}
    {#each results as result (result.label)}
      <div class="r" data-result={result.label}>
        <span class="nm">{result.label}</span>
        <span class="num">{result.value}</span>
      </div>
    {/each}
    {#each limits as limit (limit.unit)}
      <div class="r" data-testid="limits-corner">
        <span class="nm">Limits</span>
        <span class="num" class:fail={!limit.passed}>{cornerNumber(limit.worst)}</span>
        <span class="u">{limit.unit}</span>
      </div>
    {/each}
    {#each warnings as warning, at (at)}
      <span class="warn all" data-time-warning>⚠ {warning}</span>
    {/each}
  </div>
  </div>
{/if}

<style>
  .frame {
    position: absolute;
    top: 0.4rem;
    left: 0.5rem;
    right: 0.5rem;
    z-index: 3;
    display: flex;
    justify-content: flex-end;
    container-type: inline-size;
    pointer-events: none;
  }
  .rocorner {
    max-width: 100%;
    display: grid;
    grid-template-columns: auto auto auto auto auto auto auto auto;
    column-gap: 0.5rem;
    row-gap: 2px;
    background: color-mix(in srgb, var(--surface) 88%, transparent);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 4px 8px;
    font-size: 11.5px;
    pointer-events: none;
  }
  .r {
    display: contents;
  }
  .r[data-marker] {
    pointer-events: auto;
  }
  .nm {
    font-weight: 600;
    white-space: nowrap;
  }
  .num {
    text-align: right;
    white-space: nowrap;
  }
  .u,
  .extra {
    color: var(--text-dim);
    white-space: nowrap;
  }
  .warn {
    color: var(--warn);
    white-space: nowrap;
  }
  /* reserved, so digits that come and go move nothing */
  [data-testid="measurement-corner"] .num {
    min-width: 7ch;
  }
  .num.fail {
    color: var(--danger);
    font-weight: 700;
  }
  .nf.verdict {
    color: inherit;
    font-weight: 700;
  }
  .nf.verdict.fail {
    color: var(--danger);
  }
  .r.act .nm,
  .r.act .num {
    font-weight: 700;
  }
  .warn.all {
    grid-column: 1 / -1;
  }
  .r[data-result] .nm {
    grid-column: 1;
  }
  .r[data-result] .num {
    grid-column: 2 / -1;
    min-width: 9ch;
    font-variant-numeric: tabular-nums;
  }
  .nf {
    grid-column: 2 / -1;
    color: var(--warn);
    white-space: nowrap;
  }
  /* ponytail: one width for every content, measure the content if a longer line ever overflows a wider plot. */
  @container (max-width: 28rem) {
    .rocorner {
      display: flex;
      flex-direction: column;
    }
    .r {
      display: flex;
      flex-wrap: wrap;
      column-gap: 0.4rem;
    }
    .nf,
    .warn {
      white-space: normal;
    }
  }
</style>