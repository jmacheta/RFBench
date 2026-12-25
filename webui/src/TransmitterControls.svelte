<script lang="ts">
  import type { Snippet } from "svelte";
  import { formatSI, commaNumber } from "./lib/format";
  import { limitLines, type MeasurementReadout, type MeasurementSetting } from "./lib/measure";
  import MeasureTableDialog from "./MeasureTableDialog.svelte";
  import type { DeviceSession } from "./lib/session.svelte";

  // What phase noise, the emission mask and the spurious search add to the plain fields: their table's button, one line
  // per segment, range or offset, and L(f) against the offset on a log axis.
  let {
    id,
    setting,
    result,
    xUnit,
    edgeUnit,
    levelUnit,
    serverError,
    onchange,
    results,
    session,
    stream,
  }: {
    id: string; // the prefix of the fields' DOM ids
    setting: MeasurementSetting;
    result: MeasurementReadout | null;
    xUnit: string;
    edgeUnit: string;
    levelUnit: string;
    serverError: string | null;
    onchange: (next: MeasurementSetting) => void;
    results: Snippet; // the result rows, under the lines
    session: DeviceSession;
    stream: string;
  } = $props();

  let dialog = $state<MeasureTableDialog | null>(null);
  const lines = $derived(limitLines(result, setting, xUnit, levelUnit));
  const edit = $derived(setting.id === "sem" ? "Edit mask…" : setting.id === "spurious" ? "Edit ranges…" : "Edit offsets…");

  // L(f): log offset across, dB down.
  const size = { width: 260, height: 130, left: 34, bottom: 16 };
  const plot = $derived.by(() => {
    const curve = setting.id === "phase_noise" ? (result?.curve ?? []).filter((point) => Number.isFinite(point.y) && point.x > 0) : [];
    if (curve.length < 2) {
      return null;
    }
    const low = Math.log10(curve[0].x);
    const high = Math.log10(curve[curve.length - 1].x);
    const bottom = Math.floor(Math.min(...curve.map((point) => point.y)) / 20) * 20;
    const top = Math.max(Math.ceil(Math.max(...curve.map((point) => point.y)) / 20) * 20, bottom + 20);
    const x = (offset: number): number => size.left + ((Math.log10(offset) - low) / (high - low)) * (size.width - size.left - 4);
    const y = (level: number): number => 4 + ((top - level) / (top - bottom)) * (size.height - size.bottom - 4);
    const decades = [];
    for (let decade = Math.ceil(low); decade <= Math.floor(high); decade += 1) {
      const shown = formatSI(10 ** decade, "Hz");
      decades.push({ x: x(10 ** decade), label: `${shown.mantissa} ${shown.unit}` });
    }
    const levels = [];
    for (let level = bottom; level <= top; level += 20) {
      levels.push({ y: y(level), label: commaNumber(level) });
    }
    return { points: curve.map((point) => `${x(point.x).toFixed(1)},${y(point.y).toFixed(1)}`).join(" "), decades, levels };
  });
</script>

{#if setting.id !== "spurious"}
  <div class="pgrid">
    {#if setting.id === "phase_noise"}
      <div class="lab"><label for={`${id}-sides`}>Sidebands</label></div>
      <select
        class="box wide"
        id={`${id}-sides`}
        aria-label="Sidebands of the measurement"
        value={setting.sides ?? "both"}
        onchange={(event) => onchange({ ...setting, sides: event.currentTarget.value === "better" ? "better" : "both" })}
      >
        <option value="both">Mean of both</option>
        <option value="better">The better one</option>
      </select>
    {:else}
      <div class="lab"><label for={`${id}-reference`}>dBc against</label></div>
      <select
        class="box wide"
        id={`${id}-reference`}
        aria-label="Reference of the mask"
        value={setting.reference ?? "channel_power"}
        onchange={(event) => onchange({ ...setting, reference: event.currentTarget.value === "peak" ? "peak" : "channel_power" })}
      >
        <option value="channel_power">Channel power</option>
        <option value="peak">Peak density</option>
      </select>
    {/if}
  </div>
{/if}
<div class="bar"><button onclick={() => dialog?.open()}>{edit}</button></div>
<MeasureTableDialog bind:this={dialog} {setting} {edgeUnit} {levelUnit} {serverError} {onchange} {session} {stream} />
{#if lines.length > 0}
  <ul class="lines">
    {#each lines as line, index (index)}
      <li data-testid="measurement-line">
        <span>{line.name}</span>
        <span>{line.value}</span>
        {#if line.margin !== ""}
          <span class="margin" class:short={setting.id === "phase_noise"}>{line.margin}</span>
          <span class="verdict" class:fail={line.verdict === "FAIL"}>{line.verdict}</span>
        {/if}
      </li>
    {/each}
  </ul>
{/if}
<div class="pgrid results">{@render results()}</div>
{#if plot !== null}
  <svg class="lf" viewBox={`0 0 ${size.width} ${size.height}`} role="img" aria-label="Phase noise against offset">
    {#each plot.levels as level (level.label)}
      <line x1={size.left} x2={size.width - 4} y1={level.y} y2={level.y} />
      <text x={size.left - 3} y={level.y + 3} text-anchor="end">{level.label}</text>
    {/each}
    {#each plot.decades as decade (decade.label)}
      <line x1={decade.x} x2={decade.x} y1="4" y2={size.height - size.bottom} />
      <text x={decade.x} y={size.height - 4} text-anchor="middle">{decade.label}</text>
    {/each}
    <polyline points={plot.points} />
  </svg>
{/if}

<style>
  /* One line each, in columns; a narrow panel breaks between the items, never inside a value. */
  .lines {
    list-style: none;
    margin: 0;
    padding: 0;
    font-size: var(--t-s);
    font-variant-numeric: tabular-nums;
  }
  .lines li {
    display: flex;
    flex-wrap: wrap;
    column-gap: var(--pad);
    white-space: nowrap;
  }
  .lines li > :nth-child(2) {
    margin-left: auto;
  }
  .lines .margin {
    min-width: 8.5em;
    text-align: right;
  }
  /* L(f) is long: its margin takes no more than it needs, so the verdict stays on the line. */
  .lines .margin.short {
    min-width: 0;
  }
  .verdict {
    min-width: 2.6em;
    color: var(--ok);
    font-weight: 700;
  }
  .verdict.fail {
    color: var(--danger);
  }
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
