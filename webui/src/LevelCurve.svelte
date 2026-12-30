<script lang="ts">
  import { formatQuantity, numberText } from "./lib/format";
  import type { LevelPoint } from "./lib/level";

  /** `from`, `to`: the range asked for, in Hz, which the axis covers before the points do. */
  let { points, from, to }: { points: LevelPoint[]; from: number | undefined; to: number | undefined } = $props();

  const chart = $derived.by(() => {
    const levels = points.flatMap((point) => (point.k_db === undefined ? [] : [point.k_db]));
    const low = Math.min(...levels, -1);
    const high = Math.max(...levels, 1);
    const first = Math.min(...points.map((point) => point.hz), from ?? Infinity);
    const last = Math.max(...points.map((point) => point.hz), to ?? 0);
    const x = (hz: number): number => (last > first ? 45 + (245 * Math.log(hz / first)) / Math.log(last / first) : 167);
    const y = (k: number): number => 100 - (90 * (k - low)) / (high - low);
    const marks = points.map((point) => ({
      x: x(point.hz),
      y: point.k_db === undefined ? 112 : y(point.k_db),
      shape: point.k_db === undefined ? "missing" : point.flags.length > 0 ? "flagged" : "good",
    }));
    const line = points.filter((point) => point.k_db !== undefined && point.flags.length === 0).sort((a, b) => a.hz - b.hz);
    return { marks, line: line.map((point) => `${x(point.hz)},${y(point.k_db!)}`).join(" "), first, last, low, high };
  });
</script>

<svg class="curve" viewBox="0 0 300 130" role="img" aria-label="Correction over frequency, {points.length} points">
  <polyline points={chart.line} />
  {#each chart.marks as mark, at (at)}
    {#if mark.shape === "good"}
      <circle cx={mark.x} cy={mark.y} r="2.5" />
    {:else if mark.shape === "flagged"}
      <path class="flagged" d="M{mark.x} {mark.y - 4} l4 7 h-8 z" />
    {:else}
      <path class="missing" d="M{mark.x - 3} {mark.y - 3} l6 6 m0 -6 l-6 6" />
    {/if}
  {/each}
  <text x="45" y="128">{formatQuantity(chart.first, "Hz", 3)}</text>
  <text x="290" y="128" class="end">{formatQuantity(chart.last, "Hz", 3)}</text>
  <text x="2" y="12">{numberText(+chart.high.toFixed(0))} dB</text>
  <text x="2" y="102">{numberText(+chart.low.toFixed(0))} dB</text>
</svg>
<p class="dim">dBm − dBFS over frequency: ● measured, ▲ flagged, ✕ not measured.</p>

<style>
  .curve {
    width: 100%;
    fill: none;
    stroke: var(--text);
    stroke-width: 1;
  }
  .dim {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .curve text {
    fill: var(--text);
    stroke: none;
    font-size: 9px;
    text-anchor: start;
  }
  .curve text.end {
    text-anchor: end;
  }
  .curve polyline {
    stroke: var(--accent);
  }
  .curve circle {
    fill: var(--accent);
    stroke: none;
  }
  .curve .flagged {
    fill: var(--warn);
    stroke: none;
  }
  .curve .missing {
    stroke: var(--danger);
    stroke-width: 1.5;
  }
</style>
