<script lang="ts">
  import { formatSI, numberText } from "./lib/format";

  let { curve }: { curve: { x: number; y: number }[] } = $props();

  const size = { width: 260, height: 130, left: 34, bottom: 16 };
  const plot = $derived.by(() => {
    const points = curve.filter((point) => Number.isFinite(point.y) && point.x > 0);
    if (points.length < 2) {
      return null;
    }
    const low = Math.log10(points[0].x);
    const high = Math.log10(points[points.length - 1].x);
    const bottom = Math.floor(Math.min(...points.map((point) => point.y)) / 20) * 20;
    const top = Math.max(Math.ceil(Math.max(...points.map((point) => point.y)) / 20) * 20, bottom + 20);
    const x = (offset: number): number => size.left + ((Math.log10(offset) - low) / (high - low)) * (size.width - size.left - 4);
    const y = (level: number): number => 4 + ((top - level) / (top - bottom)) * (size.height - size.bottom - 4);
    const decades = [];
    for (let decade = Math.ceil(low); decade <= Math.floor(high); decade += 1) {
      const shown = formatSI(10 ** decade, "Hz");
      decades.push({ x: x(10 ** decade), label: `${shown.mantissa} ${shown.unit}` });
    }
    const levels = [];
    for (let level = bottom; level <= top; level += 20) {
      levels.push({ y: y(level), label: numberText(level) });
    }
    return { points: points.map((point) => `${x(point.x).toFixed(1)},${y(point.y).toFixed(1)}`).join(" "), decades, levels };
  });
</script>

{#if plot !== null}
  <svg class="lf" viewBox={`0 0 ${size.width} ${size.height}`} role="img" aria-label="Phase noise against offset">
    {#each plot.levels as level (level.label)}
      <line x1={size.left} x2={size.width - 4} y1={level.y} y2={level.y} />
      <text x={size.left - 3} y={level.y + 3} text-anchor="end">{level.label}</text>
    {/each}
    {#each plot.decades as decade (decade.label)}
      <line x1={decade.x} x2={decade.x} y1="4" y2={size.height - size.bottom} />
      <text x={decade.x} y={size.height - 4} text-anchor={decade.x > size.width - 24 ? "end" : "middle"}>{decade.label}</text>
    {/each}
    <polyline points={plot.points} />
  </svg>
{/if}

<style>
  .lf {
    width: 100%;
  }
  .lf line {
    stroke: currentColor;
    stroke-opacity: 0.2;
  }
  .lf text {
    fill: currentColor;
    font-size: 8px;
  }
  .lf polyline {
    fill: none;
    stroke: var(--uplot-trace-1, #0057b8);
    stroke-width: 1.5;
  }
</style>
