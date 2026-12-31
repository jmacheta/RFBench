<script lang="ts">
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { measureOf } from "./lib/measure.svelte";
  import { addLimitPoint, limitLevel, limitSummary, lineUnit, referLimit, windowEdges, type LimitChange } from "./lib/limits";
  import { measureOfFrame, s_formats, type LimitSetting, type SFormat } from "./lib/measure";
  import { traceStreams } from "./lib/rendered";
  import { baseNumber, nameOf, traceName } from "./lib/traces";
  import { applies, type DataKind } from "./lib/data_kind";
  import FileButton from "./FileButton.svelte";
  import QuantityField from "./QuantityField.svelte";

  let { session, stream, frame, kind }: { session: DeviceSession; stream: string; frame: DecodedFrame | null; kind: DataKind } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  const channels = $derived(traceStreams(session.schema).find((candidate) => candidate.id === stream)?.channels ?? []);
  const header = $derived(frame === null ? null : measureOfFrame(frame));
  // The edge unit until a frame arrives.
  const hasRefLevel = $derived((session.schema?.parameters ?? []).some((parameter) => parameter.tag === "spectrum.ref_level"));
  const pointUnit = $derived(frame?.header.x.unit ?? session.schema?.parameters?.find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");
  const edges = (): [number, number] => windowEdges(session.schema, session.values, frame);
  const limits = $derived(settings.limits ?? []);
  let openLimits = $state(false);
  let openSects = $state<Record<string, boolean>>({});

  function addLine(): void {
    const [from, to] = edges();
    const channel = frame?.channels[0];
    const reference = session.shown?.schema.parameters?.find((parameter) => parameter.tag === "spectrum.ref_level");
    const unit = lineUnit(channel, applies.s_format.includes(kind), reference?.unit);
    const top = reference === undefined || reference.unit !== unit ? undefined : session.shown?.values[reference.id];
    const level = channel === undefined || channel.complex ? 0 : limitLevel(channel.values, unit, typeof top === "number" ? top : undefined);
    measure.addLimitLine(stream, from, to, unit, level);
  }

  /** An imported line can name a channel instead. */
  const lineTrace = (line: LimitSetting): number => (line.channel ? baseNumber(line.channel, channels) : (line.trace_no ?? 1));

  function refer(line: LimitSetting, change: LimitChange): void {
    const traceNo = change.trace_no ?? lineTrace(line);
    const source = settings.traces.find((trace) => trace.id === traceNo)?.source;
    measure.patchLimitLine(stream, line.id, referLimit(line, change, frame?.channels.find((channel) => channel.id === source)));
  }

  function setPoint(line: LimitSetting, index: number, which: "x" | "y", value: number): void {
    measure.patchLimitLine(stream, line.id, { points: line.points.map((point, at) => (at === index ? { ...point, [which]: value } : point)) });
  }
</script>

<div class="sect" data-testid="limit-lines">
  <div class="shead">
    <button class="shexpand" aria-expanded={openLimits} onclick={() => (openLimits = !openLimits)}>
      <span class="nm">Limit lines</span>
      <span class="st">{limits.length === 0 ? "none" : `${limits.length} ${limits.length === 1 ? "line" : "lines"}`}</span>
    </button>
    <span class="sp">
      <label class="stopfail">
        <input
          type="checkbox"
          data-testid="stop-on-fail"
          checked={settings.stop_on_fail === true}
          onchange={(event) => void measure.update(stream, { stop_on_fail: event.currentTarget.checked })}
        />
        Stop on fail
      </label>
    </span>
  </div>
  {#if openLimits}
    <div class="sbody">
      {#each limits as line (line.id)}
        {@const open = openSects[line.id] === true}
        <div class="sect" data-limit={line.id}>
          <div class="shead">
            <button class="shexpand" aria-expanded={open} onclick={() => (openSects[line.id] = !open)}>
              <span class="nm">{line.name === undefined || line.name === "" ? line.id : line.name}</span>
              <span class="st">{limitSummary(line, nameOf(lineTrace(line), settings.traces, channels))}</span>
            </button>
            <span class="sp">
              <input
                type="checkbox"
                class="switch"
                aria-label={`Draw ${line.id}`}
                checked={measure.lineShown(stream, line.id)}
                onchange={() => measure.toggleLimitShown(stream, line.id)}
              />
              <button class="trash" aria-label={`Delete ${line.id}`} title="Delete the limit line" onclick={() => measure.removeLimitLine(stream, line.id)}></button>
            </span>
          </div>
          {#each header?.limits?.lines.filter((entry) => entry.id === line.id && entry.passed === undefined) ?? [] as verdict (verdict.id)}
            <p class="message">Not evaluated: {verdict.reason}</p>
          {/each}
          {#if open}
            <div class="sbody">
              <div class="pgrid">
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-name`}>Name</label></div>
                <input
                  class="box wide"
                  type="text"
                  id={`${session.deviceId}-limit-${line.id}-name`}
                  aria-label={`Name of ${line.id}`}
                  value={line.name ?? ""}
                  onchange={(event) => measure.patchLimitLine(stream, line.id, { name: event.currentTarget.value })}
                />
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-kind`}>Kind</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-limit-${line.id}-kind`}
                  aria-label={`Kind of ${line.id}`}
                  value={line.kind}
                  onchange={(event) => measure.patchLimitLine(stream, line.id, { kind: event.currentTarget.value === "lower" ? "lower" : "upper" })}
                >
                  <option value="upper">Upper</option>
                  <option value="lower">Lower</option>
                </select>
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-trace`}>Trace</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-limit-${line.id}-trace`}
                  aria-label={`Trace of ${line.id}`}
                  value={String(lineTrace(line))}
                  onchange={(event) => refer(line, { trace_no: Number(event.currentTarget.value), channel: undefined })}
                >
                  {#each settings.traces as trace (trace.id)}
                    <option value={String(trace.id)}>{traceName(trace, channels)}</option>
                  {/each}
                </select>
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-interp`}>Interp</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-limit-${line.id}-interp`}
                  aria-label={`Interpolation of ${line.id}`}
                  value={line.interp ?? "lin"}
                  onchange={(event) => measure.patchLimitLine(stream, line.id, { interp: event.currentTarget.value === "log" ? "log" : "lin" })}
                >
                  <option value="lin">Linear</option>
                  <option value="log">Log</option>
                </select>
                {#if applies.s_format.includes(kind)}
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-format`}>Format</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-limit-${line.id}-format`}
                  aria-label={`Format of ${line.id}`}
                  value={line.format ?? "logmag"}
                  disabled={line.relative === true}
                  title={line.relative === true ? "Relative lines are in dB" : "Format to compare"}
                  onchange={(event) => refer(line, { format: event.currentTarget.value as SFormat })}
                >
                  {#each s_formats as candidate (candidate.id)}
                    <option value={candidate.id}>{candidate.label}{candidate.unit === "" ? "" : ` (${candidate.unit})`}</option>
                  {/each}
                </select>
                {/if}
                <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-ref`}>Reference</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-limit-${line.id}-ref`}
                  aria-label={`Reference of ${line.id}`}
                  value={line.relative === true ? (line.reference ?? "ref_level") : ""}
                  onchange={(event) => refer(line, { reference: event.currentTarget.value })}
                >
                  <option value="">None</option>
                  {#if hasRefLevel || (line.relative === true && (line.reference ?? "ref_level") === "ref_level")}
                    <option value="ref_level">Reference level</option>
                  {/if}
                  {#each measure.of(stream).markers as marker (marker.id)}
                    <option value={marker.id}>{marker.id}</option>
                  {/each}
                </select>
              </div>
              <div class="pgrid">
                {#each line.points as point, index (index)}
                  <div class="lab"><label for={`${session.deviceId}-${line.id}-x${index}`}>x{index + 1}</label></div>
                  <QuantityField
                    id={`${session.deviceId}-${line.id}-x${index}`}
                    label={`${line.id} point ${index + 1} x`}
                    value={point.x}
                    unit={pointUnit}
                    onSet={(value) => setPoint(line, index, "x", value)}
                  />
                  <div class="lab ptlab">
                    <label for={`${session.deviceId}-${line.id}-y${index}`}>y{index + 1}</label>
                    <button
                      class="trash"
                      aria-label={`Remove point ${index + 1} of ${line.id}`}
                      disabled={line.points.length <= 2}
                      onclick={() => measure.patchLimitLine(stream, line.id, { points: line.points.filter((_point, at) => at !== index) })}
                    ></button>
                  </div>
                  <QuantityField
                    id={`${session.deviceId}-${line.id}-y${index}`}
                    label={`${line.id} point ${index + 1} y`}
                    value={point.y}
                    unit={line.unit}
                    onSet={(value) => setPoint(line, index, "y", value)}
                  />
                {/each}
              </div>
              <div class="bar two">
                <button
                  class="full"
                  aria-label={`Add a point to ${line.id}`}
                  onclick={() => {
                    measure.patchLimitLine(stream, line.id, { points: addLimitPoint(line.points, ...edges()) });
                  }}
                >
                  + Add point
                </button>
                <button aria-label={`Export ${line.id} as JSON`} onclick={() => void measure.exportLimit(stream, line.id, "json")}>Export JSON</button>
                <button aria-label={`Export ${line.id} as CSV`} onclick={() => void measure.exportLimit(stream, line.id, "csv")}>Export CSV</button>
              </div>
            </div>
          {/if}
        </div>
      {/each}
      <div class="bar two">
        <button data-testid="add-limit" onclick={addLine}>+ Add line</button>
        <FileButton data-testid="import-button" testid="import-limits" label="Import limit lines" accept=".json,.csv,application/json,text/csv" onFile={(file) => measure.importLimits(stream, file)}>
          Import…
        </FileButton>
      </div>
    </div>
  {/if}
</div>

<style>
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .bar .full {
    grid-column: 1 / 3;
  }
  .message {
    margin: 0;
    font-size: 0.8em;
    color: var(--danger);
  }
  .stopfail {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    white-space: nowrap;
  }
  .lab.ptlab {
    flex-direction: row;
    align-items: center;
    justify-content: space-between;
    gap: 0.3rem;
  }
</style>
