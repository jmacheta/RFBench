<script lang="ts">
  import { cornerNumber } from "./lib/measure";
  import type { CornerRow, LimitCorner, MeasurementHeadline } from "./lib/measure";

  // The plot's top-right corner: every marker of the stream, one line each — name, x, y, the Δ of a delta marker — in
  // aligned columns; the active marker's line stands out. The measurement's headline and the limit lines' smallest
  // worst margin sit under them, in red while any line fails, and the time domain's warnings under all of it.
  let { rows, limits = null, measurement = null, warnings = [], results = [] }: {
    rows: CornerRow[];
    limits?: LimitCorner | null;
    measurement?: MeasurementHeadline | null;
    warnings?: string[];
    results?: { label: string; value: string }[]; // named numbers of the view itself
  } = $props();

  // A warning every found marker carries shows once under the lines; otherwise each line keeps its own.
  const found = $derived(rows.filter((row) => row.found));
  const common = $derived(found.length > 0 && found[0].warn !== "" && found.every((row) => row.warn === found[0].warn) ? found[0].warn : "");
</script>

<!-- A group, not a live region: it updates with every frame and a live region would announce each one. The corner
     shows nothing while no marker, limit line or measurement is on. -->
{#if rows.length > 0 || limits !== null || measurement !== null || warnings.length > 0 || results.length > 0}
  <div class="frame">
  <div class="rocorner" role="group" data-testid="readout-corner" aria-label="Marker readouts">
    {#each rows as row (row.id)}
      <div class="r" class:act={row.active} data-marker={row.id}>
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
          <span class="nf">{measurement.warnings === "" ? "no result" : measurement.warnings}</span>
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
    {#if limits !== null}
      <div class="r" data-testid="limits-corner">
        <span class="nm">Limits</span>
        <span class="num" class:fail={!limits.passed}>{cornerNumber(limits.worst, 1)}</span>
        <span class="u">{limits.unit}</span>
      </div>
    {/if}
    {#each warnings as warning, at (at)}
      <span class="warn all" data-time-warning>⚠ {warning}</span>
    {/each}
  </div>
  </div>
{/if}

<style>
  /* The plot's width, which the corner measures itself against. */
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
    row-gap: 0.1rem;
    background: color-mix(in srgb, var(--surface) 88%, transparent);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.2rem 0.5rem;
    font-family: var(--font-readout);
    font-size: 0.78em;
    pointer-events: none;
  }
  /* One line per marker: the cells of every line share the container's columns, so name, x and y align. */
  .r {
    display: contents;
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
    color: #b28600;
    white-space: nowrap;
  }
  .num.fail {
    color: #e03131;
    font-weight: 700;
  }
  .nf.verdict {
    color: inherit;
    font-weight: 700;
  }
  .nf.verdict.fail {
    color: #e03131;
  }
  .r.act .nm,
  .r.act .num {
    font-weight: 700;
  }
  .warn.all {
    grid-column: 1 / -1;
  }
  /* A view's named number takes a line of its own: the name, then the value over the other columns. */
  .r[data-result] .nm {
    grid-column: 1;
  }
  .r[data-result] .num {
    grid-column: 2 / -1;
  }
  .nf {
    grid-column: 2 / -1;
    color: #b28600;
    white-space: nowrap;
  }
  /* A narrow tile: the columns give way and every line wraps between its values.
     ponytail: one width for every content, measure the content if a longer line ever overflows a wider plot. */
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