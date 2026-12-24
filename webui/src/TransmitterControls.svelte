<script lang="ts">
  import type { Snippet } from "svelte";
  import { downloadBlob } from "./lib/download";
  import { formatSI, parseQuantity, commaNumber } from "./lib/format";
  import { maskText, parseMask, parseOffsets } from "./lib/mask";
  import type { MaskSegment, MeasurementReadout, MeasurementSetting, SpurRange } from "./lib/measure";

  // The settings of phase noise, the emission mask and the spurious search beyond the plain fields, and L(f) against
  // the offset on a log axis.
  let {
    id,
    setting,
    result,
    edgeUnit,
    levelUnit,
    onchange,
    results,
  }: {
    id: string; // the prefix of the fields' DOM ids
    setting: MeasurementSetting;
    result: MeasurementReadout | null;
    edgeUnit: string;
    levelUnit: string;
    onchange: (next: MeasurementSetting) => void;
    results: Snippet; // the result rows, under the settings
  } = $props();

  let error = $state("");
  let fileInput = $state<HTMLInputElement | undefined>(undefined);
  const segments = $derived(setting.segments ?? []);
  const ranges = $derived(setting.ranges ?? []);
  const offsets = $derived((setting.offsets ?? []).map((offset) => text(offset, edgeUnit)).join("; "));

  type Kind = "hz" | "db" | "level";

  function unitOf(kind: Kind): string {
    return kind === "hz" ? edgeUnit : kind === "db" ? "dB" : levelUnit;
  }

  function parts(value: number, unit: string): { mantissa: string; unit: string } {
    return unit === edgeUnit ? formatSI(value, unit) : { mantissa: commaNumber(value), unit };
  }

  function text(value: number, unit: string): string {
    const shown = parts(value, unit);
    return `${shown.mantissa} ${shown.unit}`;
  }

  /** A typed quantity; an empty box of an optional field is undefined, anything unreadable null. */
  function read(input: HTMLInputElement, kind: Kind, optional: boolean): number | undefined | null {
    error = "";
    if (optional && input.value.trim() === "") {
      return undefined;
    }
    const parsed = parseQuantity(input.value, unitOf(kind));
    if (!parsed.ok) {
      error = parsed.reason;
      return null;
    }
    return parsed.value;
  }

  function setSegment(index: number, patch: Partial<MaskSegment>): void {
    onchange({ ...setting, segments: segments.map((segment, at) => (at === index ? { ...segment, ...patch } : segment)) });
  }

  function setRange(index: number, patch: Partial<SpurRange>): void {
    onchange({ ...setting, ranges: ranges.map((range, at) => (at === index ? { ...range, ...patch } : range)) });
  }

  function commitOffsets(input: HTMLInputElement): void {
    const parsed = parseOffsets(input.value);
    error = parsed === null ? "offsets are frequencies above 0, separated by spaces or ;" : "";
    if (parsed !== null) {
      onchange({ ...setting, offsets: parsed });
    }
  }

  async function importMask(input: HTMLInputElement): Promise<void> {
    const file = input.files?.[0];
    input.value = "";
    if (file === undefined) {
      return;
    }
    const parsed = parseMask(await file.text());
    error = typeof parsed === "string" ? parsed : "";
    if (typeof parsed !== "string") {
      onchange({ ...setting, segments: parsed });
    }
  }

  const segment_fields = [
    { key: "start", label: "from", kind: "hz", optional: false },
    { key: "stop", label: "to", kind: "hz", optional: false },
    { key: "dbc", label: "limit dBc", kind: "db", optional: true },
    { key: "dbm", label: "limit", kind: "level", optional: true },
    { key: "ibw", label: "bandwidth", kind: "hz", optional: true },
  ] as const;
  const range_fields = [
    { key: "start", label: "from", kind: "hz" },
    { key: "stop", label: "to", kind: "hz" },
    { key: "limit", label: "limit", kind: "level" },
  ] as const;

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

<div class="pgrid">
  {#if setting.id === "phase_noise"}
    <div class="lab"><label for={`${id}-offsets`}>Offsets</label></div>
    <input
      class="box wide"
      type="text"
      id={`${id}-offsets`}
      aria-label="Offsets of the measurement"
      placeholder="1k; 10k; 100k; 1M"
      value={offsets}
      onchange={(event) => commitOffsets(event.currentTarget)}
    />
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
  {:else if setting.id === "sem"}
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
    {#each segments as segment, index (index)}
      <div class="lab ptlab">
        <label for={`${id}-s${index}-side`}>S{index + 1} side</label>
        <button
          class="trash"
          aria-label={`Remove segment ${index + 1}`}
          disabled={segments.length <= 1}
          onclick={() => onchange({ ...setting, segments: segments.filter((_segment, at) => at !== index) })}
        >
          ✕
        </button>
      </div>
      <select
        class="box wide"
        id={`${id}-s${index}-side`}
        aria-label={`Segment ${index + 1} side`}
        value={segment.side ?? "both"}
        onchange={(event) => setSegment(index, { side: event.currentTarget.value as MaskSegment["side"] })}
      >
        <option value="both">Both</option>
        <option value="lower">Lower</option>
        <option value="upper">Upper</option>
      </select>
      {#each segment_fields as field (field.key)}
        {@const value = segment[field.key]}
        <div class="lab"><label for={`${id}-s${index}-${field.key}`}>S{index + 1} {field.label}</label></div>
        <input
          class="box"
          type="text"
          inputmode="decimal"
          id={`${id}-s${index}-${field.key}`}
          aria-label={`Segment ${index + 1} ${field.label}`}
          placeholder={field.key === "ibw" ? "RBW" : ""}
          value={value === undefined ? "" : parts(value, unitOf(field.kind)).mantissa}
          onchange={(event) => {
            const input = event.currentTarget;
            // The box without a unit reads in the unit shown beside it.
            const bare = value !== undefined && field.kind === "hz" && /^[-−\d.,\s]+$/.test(input.value);
            if (bare) {
              input.value = `${input.value} ${parts(value, edgeUnit).unit}`;
            }
            const next = read(input, field.kind, field.optional);
            if (next !== null) {
              setSegment(index, { [field.key]: next });
            }
          }}
        />
        <span class="unitcol">{value === undefined ? unitOf(field.kind) : parts(value, unitOf(field.kind)).unit}</span>
      {/each}
    {/each}
  {:else}
    {#each ranges as range, index (index)}
      {#each range_fields as field (field.key)}
        <div class="lab ptlab">
          <label for={`${id}-r${index}-${field.key}`}>R{index + 1} {field.label}</label>
          {#if field.key === "start"}
            <button
              class="trash"
              aria-label={`Remove range ${index + 1}`}
              disabled={ranges.length <= 1}
              onclick={() => onchange({ ...setting, ranges: ranges.filter((_range, at) => at !== index) })}
            >
              ✕
            </button>
          {/if}
        </div>
        <input
          class="box"
          type="text"
          inputmode="decimal"
          id={`${id}-r${index}-${field.key}`}
          aria-label={`Range ${index + 1} ${field.label}`}
          value={parts(range[field.key], unitOf(field.kind)).mantissa}
          onchange={(event) => {
            const input = event.currentTarget;
            if (field.kind === "hz" && /^[-−\d.,\s]+$/.test(input.value)) {
              input.value = `${input.value} ${parts(range[field.key], edgeUnit).unit}`;
            }
            const next = read(input, field.kind, false);
            if (typeof next === "number") {
              setRange(index, { [field.key]: next });
            }
          }}
        />
        <span class="unitcol">{parts(range[field.key], unitOf(field.kind)).unit}</span>
      {/each}
    {/each}
  {/if}
</div>
{#if error !== ""}
  <p class="error">{error}</p>
{/if}
{#if setting.id === "sem"}
  <div class="bar two">
    <button
      class="full"
      disabled={segments.length >= 16}
      onclick={() => {
        const last = segments[segments.length - 1];
        const width = last === undefined ? 0 : last.stop - last.start;
        onchange({ ...setting, segments: [...segments, { ...last, start: last.stop, stop: last.stop + width }] });
      }}
    >
      + Add segment
    </button>
    <button onclick={() => downloadBlob(new Blob([maskText(segments, "json")], { type: "application/json" }), "mask.json")}>Export mask JSON</button>
    <button onclick={() => downloadBlob(new Blob([maskText(segments, "csv")], { type: "text/csv" }), "mask.csv")}>Export mask CSV</button>
    <button class="full" onclick={() => fileInput?.click()}>Import mask</button>
    <input
      bind:this={fileInput}
      type="file"
      accept=".json,.csv"
      aria-label="Mask file"
      hidden
      onchange={(event) => void importMask(event.currentTarget)}
    />
  </div>
{:else if setting.id === "spurious"}
  <div class="bar">
    <button
      disabled={ranges.length >= 16}
      onclick={() => {
        const last = ranges[ranges.length - 1];
        onchange({ ...setting, ranges: [...ranges, { ...last }] });
      }}
    >
      + Add range
    </button>
  </div>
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
  .error {
    color: var(--danger);
    font-size: 0.8em;
    margin: 0;
  }
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .bar .full {
    grid-column: 1 / 3;
  }
  .ptlab {
    flex-direction: row;
    align-items: center;
    gap: 0.3rem;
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
