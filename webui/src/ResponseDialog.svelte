<script lang="ts">
  import { getContext } from "svelte";
  import TracePlot from "./TracePlot.svelte";
  import type { Range } from "./lib/axis";
  import { downloadBlob } from "./lib/download";
  import { exportFileName } from "./lib/export";
  import { errorMessage, formatQuantity, levelText, optionalQuantity, parseQuantity } from "./lib/format";
  import { sharedRange, tuneParameter } from "./lib/level";
  import { displayName } from "./lib/name";
  import { scaleFrequency, type PlotUnit } from "./lib/plot";
  import { responseCsv, responseData, type ResponseResult } from "./lib/response";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";

  let { session }: { session: DeviceSession } = $props();

  const pool = getContext<SessionPool>("pool");
  let dialog = $state<HTMLDialogElement | null>(null);
  let shown = $state(false);
  let others = $state<DeviceSession[]>([]);
  let error = $state<string | null>(null);
  let source = $state("");
  let sweep = $state<"frequency" | "level">("frequency");
  let logarithmic = $state(false);
  let ends = $state({ frequency: { start: "", stop: "" }, level: { start: "−50 dBm", stop: "−20 dBm" } });
  let points = $state("51");
  let level = $state("−30 dBm");
  let frequency = $state("");
  let settle = $state("100 ms");
  let axis = $state<Range | null>(null);
  let scheme = $state<"light" | "dark">("light");

  const tag = (entry: DeviceSession | null, wanted: string) => entry?.schema?.parameters?.find((parameter) => parameter.tag === wanted);
  const generators = $derived(others.filter((other) => other.jobs.generator === true));
  const generator = $derived(generators.find((other) => other.deviceId === source) ?? generators[0] ?? null);
  // Unknown while the generator is in another mode.
  const shared = $derived(tag(generator, "generator.frequency") === undefined ? null : sharedRange(tuneParameter(session.schema), tag(generator, "generator.frequency")));
  const nameOf = (entry: DeviceSession): string => (entry.listed === null ? entry.deviceName : displayName(entry.listed.label, entry.listed.serial, entry.listed.address));
  const number = (text: string, unit: string): number | null => {
    const parsed = parseQuantity(text, unit);
    return parsed.ok ? parsed.value : null;
  };

  const stepUnit = $derived(sweep === "frequency" ? "Hz" : "dBm");
  const request = $derived({
    start: optionalQuantity(ends[sweep].start, stepUnit, sweep === "frequency" ? shared?.start : null),
    stop: optionalQuantity(ends[sweep].stop, stepUnit, sweep === "frequency" ? shared?.stop : null),
    points: number(points, ""),
    settle: number(settle, "s"),
    fixed: sweep === "frequency" ? number(level, "dBm") : number(frequency, "Hz"),
  });
  const problem = $derived.by(() => {
    const missing = (end: "start" | "stop"): boolean => request[end] === null && ends[sweep][end].trim() === "";
    if (sweep === "frequency" && (missing("start") || missing("stop"))) {
      return "Enter Start and Stop.";
    }
    if (request.start === null || request.stop === null || request.points === null || request.settle === null || request.fixed === null) {
      return "A field does not hold a number.";
    }
    return request.start < request.stop ? null : "Start is not below Stop.";
  });
  const highest = $derived(sweep === "frequency" ? request.fixed : request.stop);
  const maxInput = $derived.by(() => {
    const parameter = tag(session, "device.max_input_level");
    const value = parameter === undefined ? undefined : session.values[parameter.id];
    return typeof value === "number" ? value : null;
  });

  const run = $derived(session.responseRun);
  const running = $derived(run !== null && run.done === null);
  const progress = $derived(run?.operation == null ? null : (session.running[run.operation] ?? null));
  const result = $derived(run?.done?.result as unknown as ResponseResult | undefined);
  const measured = $derived(run?.points ?? []);
  const reference = $derived(session.responseReference?.sweep === run?.sweep ? session.responseReference : null);
  // Until the end the run does not say its unit.
  const unitName = $derived(result?.unit ?? (tag(session, "spectrum.ref_level")?.unit || "dBFS"));
  const flagged = (flag: string): number => measured.filter((point) => point.flags.includes(flag)).length;

  const unit = $derived.by((): PlotUnit | null => {
    if (run === null || measured.length < 2) {
      return null;
    }
    const data = responseData(measured, run.sweep, unitName, reference);
    const compression = reference === null ? (result?.compression ?? null) : null;
    const marks = compression === null ? [] : [{ x: compression.in, y: compression.gain_db - compression.db, label: `P1dB ${levelText(compression.in, "dBm")}` }];
    const log = run.logarithmic && run.sweep === "frequency";
    const scaled = scaleFrequency(Array.from(data.x), data.xUnit);
    return {
      key: `response:${run.sweep}`,
      data: log ? data : { ...data, x: Float64Array.from(scaled.values), xUnit: scaled.unit },
      axis,
      markers: [],
      art: { bands: [], lines: [], segments: [], marks },
      memoryNames: [],
      xs: measured.map((point) => point.x),
      readouts: [],
      logX: log ? "decades" : undefined,
      yName: data.series[0].unit === "dB" ? "Gain" : undefined,
      xName: log ? "Frequency" : run.sweep === "level" ? "Generator level (dBm)" : undefined,
    };
  });

  export async function open(): Promise<void> {
    shown = true;
    error = null;
    scheme = document.documentElement.dataset.scheme === "dark" ? "dark" : "light";
    if (frequency === "") {
      const tune = tuneParameter(session.schema);
      const center = tune === undefined ? undefined : session.values[tune.id];
      frequency = formatQuantity(typeof center === "number" ? center : 1e8, "Hz");
    }
    dialog?.showModal();
    try {
      const { devices } = await session.client.request<{ devices: { device: string }[] }>("devices.list");
      if (shown) {
        others = devices.filter((entry) => entry.device !== session.deviceId).map((entry) => pool.acquire(entry.device));
      }
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  async function start(): Promise<void> {
    error = null;
    axis = null;
    try {
      await session.startResponse({
        generator: generator!.deviceId,
        sweep,
        start: request.start,
        stop: request.stop,
        points: request.points,
        settle_ms: request.settle! * 1000,
        ...(sweep === "frequency" ? { log: logarithmic, level_dbm: request.fixed } : { frequency_hz: request.fixed }),
      });
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  function exportCsv(): void {
    const about = [`device=${session.deviceName}`, `time=${run!.ended}`, ...(result === undefined ? [] : [`without the tone=${result.floor} ${result.unit}`])];
    downloadBlob(new Blob([responseCsv(measured, run!.sweep, unitName, reference, about)], { type: "text/csv" }), exportFileName(session.deviceName, "response", run!.ended, "csv"));
  }

  const nothing = (): void => {};
</script>

<dialog bind:this={dialog} class="calibration response" aria-label="Response of {session.deviceName}" onclose={() => { shown = false; others = []; }}>
  {#if shown}
    <h3>Response</h3>
    {#if generators.length === 0}
      <p class="dim">No open device has a generator. <a href="#/">Devices</a></p>
    {/if}
    <div class="fields">
      <label>Generator
        <select value={generator?.deviceId ?? ""} onchange={(event) => (source = event.currentTarget.value)}>
          {#each generators as entry (entry.deviceId)}<option value={entry.deviceId}>{nameOf(entry)}</option>{/each}
        </select>
      </label>
      <label>Sweep
        <select bind:value={sweep}>
          <option value="frequency">Frequency</option>
          <option value="level">Level</option>
        </select>
      </label>
      <label>Start <input type="text" inputmode="decimal" placeholder={shared === null || sweep === "level" ? "" : formatQuantity(shared.start, "Hz", 4)} bind:value={ends[sweep].start} /></label>
      <label>Stop <input type="text" inputmode="decimal" placeholder={shared === null || sweep === "level" ? "" : formatQuantity(shared.stop, "Hz", 4)} bind:value={ends[sweep].stop} /></label>
      {#if sweep === "frequency"}
        <label>Generator level <input type="text" inputmode="decimal" bind:value={level} /></label>
      {:else}
        <label>Frequency <input type="text" inputmode="decimal" bind:value={frequency} /></label>
      {/if}
      <label>Points <input type="text" inputmode="numeric" bind:value={points} /></label>
      <label>Settling <input type="text" inputmode="decimal" bind:value={settle} /></label>
      {#if sweep === "frequency"}
        <label class="check"><input type="checkbox" bind:checked={logarithmic} /> Log steps</label>
      {/if}
    </div>
    {#if problem !== null}
      <p role="alert">{problem}</p>
    {:else if maxInput !== null && highest !== null && highest > maxInput}
      <p class="warn">{levelText(highest, "dBm")} is above the input's {levelText(maxInput, "dBm")}: use an attenuator.</p>
    {/if}
    {#if error !== null}
      <p role="alert">{error}</p>
    {/if}
    {#if running}
      <div class="progress" role="status">
        <progress value={progress?.fraction ?? undefined} max={1} aria-label="Response progress"></progress>
        <span>{progress?.note || "starting"}</span>
      </div>
    {:else if run?.done?.error !== undefined}
      <p role="alert">{run.done.error.message || run.done.error.code}</p>
    {/if}
    {#if run?.done?.restore_problem !== undefined}
      <p role="alert">Device settings not restored: {run.done.restore_problem}</p>
    {/if}
    {#if unit !== null}
      <div class="chart">
        <TracePlot
          {session}
          {unit}
          {scheme}
          stale={false}
          streamId="response"
          label="Response"
          markers={[]}
          activeId=""
          frameXUnit={run!.sweep === "frequency" ? "Hz" : "dBm"}
          onDown={nothing}
          onMove={nothing}
          onMenu={nothing}
          onRange={(range) => (axis = range)}
          onFit={() => (axis = null)}
          onAutoRange={() => (axis = null)}
          onResetRange={() => (axis = null)}
        />
      </div>
      <p class="facts" data-testid="response-facts">
        {#if result?.compression != null}
          <span>P1dB {levelText(result.compression.in, "dBm")} in, {levelText(result.compression.out, result.unit)} out</span>
          <span>Gain {levelText(result.compression.gain_db, "dB")}</span>
        {:else if result?.sweep === "level"}
          <span>P1dB not reached</span>
        {/if}
        {#if result !== undefined}<span>Without the tone {levelText(result.floor, result.unit)}</span>{/if}
        {#if flagged("weak") > 0}<span class="warn">Near the noise: {flagged("weak")} of {measured.length}</span>{/if}
        {#if flagged("overload") > 0}<span class="warn">Overload: {flagged("overload")} of {measured.length}</span>{/if}
      </p>
    {/if}
    <div class="bar">
      {#if running}
        <button disabled={run!.operation === null} onclick={() => session.cancelOperation(run!.operation!)}>Cancel</button>
      {:else}
        <button class="primary" disabled={problem !== null || generator === null} onclick={() => void start()}>Start</button>
      {/if}
      <button disabled={running || measured.length < 2} onclick={() => (session.responseReference = { sweep: run!.sweep, points: measured })}>Set as reference</button>
      {#if session.responseReference !== null}
        <button onclick={() => (session.responseReference = null)}>Clear reference</button>
      {/if}
      <button disabled={running || measured.length === 0} onclick={exportCsv}>CSV</button>
      <span class="spacer"></span>
      <button onclick={() => dialog?.close()}>Close</button>
    </div>
  {/if}
</dialog>

<style>
  dialog.response {
    width: min(60rem, calc(100vw - 1rem));
  }
  .fields {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(9rem, 1fr));
    gap: 0.5rem 0.8rem;
    align-items: end;
    margin: 0.4rem 0;
  }
  .fields label {
    display: grid;
    gap: 0.15rem;
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .fields :is(input:not([type="checkbox"]), select) {
    min-width: 0;
    width: 100%;
    box-sizing: border-box;
  }
  .fields .check {
    display: flex;
    align-items: center;
    gap: 0.4rem;
  }
  .chart {
    display: flex;
    height: min(22rem, 45dvh);
  }
  .facts {
    display: flex;
    flex-wrap: wrap;
    gap: 0.2rem 1.2rem;
  }
  .dim {
    color: var(--text-dim);
  }
  .warn {
    color: var(--warn);
  }
  p[role="alert"] {
    color: var(--danger);
  }
</style>
