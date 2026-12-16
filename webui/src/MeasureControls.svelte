<script lang="ts">
  import { formatQuantity, parseQuantity } from "./lib/format";
  import { limitSummary, measurements, measureOfFrame, type LimitSetting, type MeasurementReadout, type MeasureHeader } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { axisValues } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Measure chip of a device card (doc/webui.md#layer-2): the measurements layer 2 computes as a select plus
  // their settings, the newest frame's result of the chosen one, and the stream's limit lines with their verdicts.
  // Nothing mock: a measurement the server does not compute is not listed.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  // The unit of the measurement's edges: the schema's start parameter's unit, Hz when it carries none.
  const edgeUnit = $derived((schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");
  let fieldError = $state("");

  // The newest frame of the chosen stream, for the measurement's result and the new line's window.
  let frame = $state<DecodedFrame | null>(null);
  let header = $state<MeasureHeader | null>(null);
  // The unit of the limit points' x: the newest frame's x unit, the edge unit until a frame arrives.
  const pointUnit = $derived(frame?.header.x.unit ?? edgeUnit);
  $effect(() => {
    const current = stream;
    if (current === "") {
      frame = null;
      header = null;
      return;
    }
    return session.onFrame(current, (next) => {
      frame = next;
      header = measureOfFrame(next);
    });
  });
  const limits = $derived(settings.limits ?? []);
  let openLimits = $state(false);
  let openSects = $state<Record<string, boolean>>({});
  const result = $derived<MeasurementReadout | null>(header?.measurement ?? null);
  const chosen = $derived(measurements.find((descriptor) => descriptor.id === settings.measurement?.id) ?? null);

  /** The edges' defaults: the schema's current window when the settings carry none. */
  function edge(id: "start" | "stop"): number {
    const held = settings.measurement?.[id];
    if (typeof held === "number") {
      return held;
    }
    const parameter = (schema?.parameters ?? []).find((candidate) => candidate.tag === (id === "start" ? "spectrum.start" : "spectrum.stop"));
    const value = parameter === undefined ? undefined : session.values[parameter.id];
    return typeof value === "number" ? value : 0;
  }

  /** Picks the measurement of the select; none clears it. */
  function pick(id: string): void {
    fieldError = "";
    if (id === "") {
      void measure.update(stream, { measurement: undefined });
      return;
    }
    void measure.update(stream, { measurement: { id, start: edge("start"), stop: edge("stop") } });
  }

  /** Commits one edge field: an SI-prefixed text, sent on Enter. */
  function commitEdge(id: "start" | "stop", text: string): void {
    const parsed = parseQuantity(text, edgeUnit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    fieldError = "";
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    void measure.update(stream, { measurement: { ...held, [id]: parsed.value } });
  }

  /** Adds a limit line across the newest frame's window, in the frame's channel unit — `dB` on a complex channel (doc/webui.md#layer-2). */
  function addLine(): void {
    fieldError = "";
    const xs = frame === null ? [] : axisValues(frame.header.x);
    const from = xs[0] ?? edge("start");
    const to = xs[xs.length - 1] ?? edge("stop");
    const channel = frame?.channels[0];
    const unit = channel === undefined ? "dBm" : channel.complex === true ? "dB" : channel.unit === "" ? "dBm" : channel.unit;
    measure.addLimitLine(stream, from, to, unit);
  }

  /** Commits one point field: x as an SI-prefixed text in the edge unit, y as a plain number, sent on Enter. */
  function commitPoint(line: LimitSetting, index: number, which: "x" | "y", text: string): void {
    fieldError = "";
    let value: number;
    if (which === "x") {
      const parsed = parseQuantity(text, pointUnit);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
    } else {
      value = Number(text);
      if (!Number.isFinite(value)) {
        fieldError = `${line.id}: y is not a number`;
        return;
      }
    }
    measure.patchLimitLine(stream, line.id, { points: line.points.map((point, at) => (at === index ? { ...point, [which]: value } : point)) });
  }
</script>

<div class="measure" role="group" aria-label="Measure">
  {#if streams.length > 1}
    <label>Stream
      <select value={stream} aria-label="Measure stream" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  <div class="pgrid">
    <div class="lab"><label for={`${session.deviceId}-measure-select`}>Measurement</label></div>
    <select
      class="box wide"
      id={`${session.deviceId}-measure-select`}
      aria-label="Measurement"
      value={settings.measurement?.id ?? ""}
      onchange={(event) => pick(event.currentTarget.value)}
    >
      <option value="">None</option>
      {#each measurements as descriptor (descriptor.id)}
        <option value={descriptor.id}>{descriptor.label}</option>
      {/each}
    </select>
    <span class="unitcol"></span>
    {#if chosen !== null}
      {#each chosen.fields as field (field.id)}
        <div class="lab"><label for={`${session.deviceId}-measure-${field.id}`}>{field.label}</label></div>
        <input
          class="box"
          type="text"
          inputmode="decimal"
          id={`${session.deviceId}-measure-${field.id}`}
          aria-label={`${field.label} of the measurement`}
          value={String(edge(field.id))}
          onkeydown={(event) => {
            if (event.key === "Enter") {
              commitEdge(field.id, event.currentTarget.value);
            }
          }}
        />
        <span class="unitcol">{edgeUnit}</span>
      {/each}
      <div class="lab"><span>{chosen.label}</span></div>
      <span class="box roval">{result?.value === undefined ? "—" : formatQuantity(result.value, result.unit, 4)}</span>
      <span class="unitcol">{result?.value === undefined ? "" : result.unit}</span>
      {#if result !== null && result.warnings.length > 0}
        <span class="message">{result.warnings.join("; ")}</span>
      {/if}
    {/if}
  </div>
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
                <span class="st">{limitSummary(line)}</span>
              </button>
              <span class="sp">
                <input
                  type="checkbox"
                  class="switch"
                  aria-label={`Draw ${line.id}`}
                  checked={measure.lineShown(stream, line.id)}
                  onchange={() => measure.toggleLimitShown(stream, line.id)}
                />
                <button class="trash" aria-label={`Delete ${line.id}`} title="Delete the limit line" onclick={() => measure.removeLimitLine(stream, line.id)}>🗑</button>
              </span>
            </div>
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
                  <span class="unitcol"></span>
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
                  <span class="unitcol"></span>
                  <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-trace`}>Trace</label></div>
                  <select
                    class="box wide"
                    id={`${session.deviceId}-limit-${line.id}-trace`}
                    aria-label={`Trace of ${line.id}`}
                    value={String(line.trace_no ?? 1)}
                    onchange={(event) => measure.patchLimitLine(stream, line.id, { trace_no: Number(event.currentTarget.value) })}
                  >
                    {#each [1, 2, 3, 4, 5, 6] as number (number)}
                      <option value={String(number)}>T{number}</option>
                    {/each}
                  </select>
                  <span class="unitcol"></span>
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
                  <span class="unitcol"></span>
                  <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-unit`}>Unit</label></div>
                  <input
                    class="box"
                    type="text"
                    id={`${session.deviceId}-limit-${line.id}-unit`}
                    aria-label={`Unit of ${line.id}`}
                    value={line.unit}
                    onchange={(event) => measure.patchLimitLine(stream, line.id, { unit: event.currentTarget.value })}
                  />
                  <span class="unitcol"></span>
                  <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-ref`}>Reference</label></div>
                  <select
                    class="box wide"
                    id={`${session.deviceId}-limit-${line.id}-ref`}
                    aria-label={`Reference of ${line.id}`}
                    value={line.relative === true ? (line.reference ?? "ref_level") : ""}
                    onchange={(event) =>
                      measure.patchLimitLine(
                        stream,
                        line.id,
                        event.currentTarget.value === "" ? { relative: undefined, reference: undefined } : { relative: true, reference: event.currentTarget.value },
                      )}
                  >
                    <option value="">None</option>
                    <option value="ref_level">Reference level</option>
                    {#each measure.of(stream).markers as marker (marker.id)}
                      <option value={marker.id}>{marker.id}</option>
                    {/each}
                  </select>
                  <span class="unitcol"></span>
                </div>
                <table class="pts">
                  <thead>
                    <tr>
                      <th>x</th>
                      <th>{pointUnit}</th>
                      <th>y</th>
                      <th>{line.unit}</th>
                      <th></th>
                    </tr>
                  </thead>
                  <tbody>
                    {#each line.points as point, index (index)}
                      <tr>
                        <td>
                          <input
                            class="box"
                            type="text"
                            inputmode="decimal"
                            aria-label={`${line.id} point ${index + 1} x`}
                            value={String(point.x)}
                            onkeydown={(event) => {
                              if (event.key === "Enter") {
                                commitPoint(line, index, "x", event.currentTarget.value);
                              }
                            }}
                          />
                        </td>
                        <td></td>
                        <td>
                          <input
                            class="box"
                            type="text"
                            inputmode="decimal"
                            aria-label={`${line.id} point ${index + 1} y`}
                            value={String(point.y)}
                            onkeydown={(event) => {
                              if (event.key === "Enter") {
                                commitPoint(line, index, "y", event.currentTarget.value);
                              }
                            }}
                          />
                        </td>
                        <td></td>
                        <td>
                          <button
                            class="trash"
                            aria-label={`Remove point ${index + 1} of ${line.id}`}
                            disabled={line.points.length <= 2}
                            onclick={() => measure.patchLimitLine(stream, line.id, { points: line.points.filter((_point, at) => at !== index) })}
                          >
                            ✕
                          </button>
                        </td>
                      </tr>
                    {/each}
                  </tbody>
                </table>
                <div class="bar">
                  <button
                    aria-label={`Add a point to ${line.id}`}
                    onclick={() => {
                      const last = line.points[line.points.length - 1];
                      measure.patchLimitLine(stream, line.id, { points: [...line.points, { x: (last?.x ?? 0) + 1, y: last?.y ?? 0 }] });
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
        <div class="bar">
          <button data-testid="add-limit" title="Adds an upper line at 0 across the shown window" onclick={addLine}>+ Add line</button>
          <label class="load">
            Import
            <input
              type="file"
              data-testid="import-limits"
              aria-label="Import limit lines"
              accept=".json,.csv,application/json,text/csv"
              onchange={(event) => {
                const file = event.currentTarget.files?.[0];
                event.currentTarget.value = "";
                if (file !== undefined) {
                  void measure.importLimits(stream, file);
                }
              }}
            />
          </label>
        </div>
      </div>
    {/if}
  </div>
  {#if fieldError !== ""}
    <p class="message">{fieldError}</p>
  {/if}
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
</div>

<style>
  .measure {
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    font-size: 0.85em;
  }
  .pgrid {
    display: grid;
    grid-template-columns: minmax(5rem, 1fr) 7rem 3.4rem;
    column-gap: 0.4rem;
    row-gap: 0.15rem;
    align-items: center;
  }
  .lab {
    display: flex;
    flex-direction: column;
    min-width: 0;
    color: var(--text-dim);
    font-size: 0.9em;
  }
  .lab label {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .box {
    width: 100%;
    min-width: 0;
    font-family: var(--font-readout);
    font-size: 0.85em;
    padding: 0.1rem 0.3rem;
    text-align: right;
  }
  .box.wide {
    grid-column: 2 / 4;
    width: 100%;
    text-align: left;
    font-family: inherit;
  }
  .roval {
    color: var(--text-dim);
  }
  .unitcol {
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .message {
    grid-column: 2 / 4;
    color: #b28600;
    font-size: 0.8em;
    margin: 0;
  }
  p.message {
    color: #d13c1e;
  }
  /* The Limit lines section (doc/webui.md#layer-2), in the sections' style of the Traces card. */
  .sect {
    display: flex;
    flex-direction: column;
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    overflow: hidden;
  }
  .shead {
    display: flex;
    align-items: center;
    gap: 0.35rem;
    width: 100%;
    background: var(--surface-2);
    padding: 0.2rem 0.4rem;
  }
  .shexpand {
    display: flex;
    align-items: center;
    gap: 0.35rem;
    flex: 1;
    min-width: 0;
    text-align: left;
    background: none;
    border: none;
    padding: 0;
    font: inherit;
    cursor: pointer;
  }
  .nm {
    font-weight: 600;
    white-space: nowrap;
  }
  .st {
    flex: 1;
    min-width: 0;
    color: var(--text-dim);
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .sp {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    flex: none;
  }
  .stopfail {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    white-space: nowrap;
  }
  .sbody {
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
    padding: 0.3rem 0.4rem;
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    flex-wrap: wrap;
  }
  .load {
    display: flex;
    align-items: center;
    gap: 0.2rem;
  }
  .load input {
    max-width: 8em;
    font-size: 0.8em;
  }
  .trash {
    padding: 0 0.3rem;
    font-size: 0.9em;
  }
  .switch {
    margin: 0;
  }
  .pts {
    border-collapse: collapse;
    width: 100%;
  }
  .pts th {
    text-align: left;
    color: var(--text-dim);
    font-size: 0.8em;
    font-weight: normal;
    padding: 0 0.2rem;
  }
  .pts td {
    padding: 0.05rem 0.2rem 0.05rem 0;
  }
</style>
