<script lang="ts">
  import { formatParts, formatSI, parseQuantity } from "./lib/format";
  import {
    defaultMeasurement,
    limitSummary,
    measurementRows,
    measurementValue,
    measurementsFor,
    measureOfFrame,
    type LimitSetting,
    type MeasurementField,
    type MeasurementReadout,
    type MeasurementSetting,
    type MeasureHeader,
  } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { axisValues } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Measure chip of a device card (doc/webui.md#layer-2): the measurements layer 2 computes as a select, the
  // chosen one's settings in the chip grid, the newest frame's result as a compact table, and the stream's limit
  // lines with their verdicts. Nothing mock: a measurement the server does not compute is not listed.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  // The unit of the measurement's Hz fields: the schema's start parameter's unit, Hz when it carries none.
  const edgeUnit = $derived((schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");
  let fieldError = $state("");
  let fileInput = $state<HTMLInputElement | undefined>(undefined);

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
  // The measurements the select lists: the zero-span ones on a zero-span view (x in s), the spectrum ones otherwise.
  const list = $derived(measurementsFor(pointUnit));
  const chosen = $derived(list.find((descriptor) => descriptor.id === settings.measurement?.id) ?? null);
  // The OBW's mode select and the result table's rows (doc/webui.md#layer-2).
  const obwMode = $derived(settings.measurement?.mode ?? "percent");
  const rows = $derived(measurementRows(result, pointUnit, frame?.channels[0]?.unit ?? ""));
  // The threshold's unit column: the newest frame's channel unit, dBm until a frame arrives.
  const levelUnit = $derived(frame?.channels[0]?.unit || "dBm");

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

  /** Picks the measurement of the select: its kind's defaults around the schema's current window; none clears it. */
  function pick(id: string): void {
    fieldError = "";
    if (id === "") {
      void measure.update(stream, { measurement: undefined });
      return;
    }
    void measure.update(stream, { measurement: defaultMeasurement(id, edge("start"), edge("stop")) });
  }

  /** The current value of one settings field, undefined when it is unset. */
  function fieldValue(field: MeasurementField): number | undefined {
    const held: number | undefined = settings.measurement?.[field.id];
    return held;
  }

  /** The SI unit of one settings field: the schema's edge unit for an Hz field, seconds for an `s` field. */
  function fieldSiUnit(field: MeasurementField): string {
    return field.unit === "s" ? "s" : edgeUnit;
  }

  /** One settings field's box text: the SI mantissa for an Hz or s field, the plain number for the rest. */
  function fieldText(field: MeasurementField): string {
    const value = fieldValue(field);
    if (value === undefined) {
      return "";
    }
    return field.unit === "hz" || field.unit === "s" ? formatSI(value, fieldSiUnit(field)).mantissa : String(value);
  }

  /** One settings field's unit column: the SI unit of its value, or its kind's unit. */
  function fieldUnit(field: MeasurementField): string {
    switch (field.unit) {
      case "hz":
      case "s": {
        const value = fieldValue(field);
        return value === undefined ? fieldSiUnit(field) : formatSI(value, fieldSiUnit(field)).unit;
      }
      case "percent":
        return "%";
      case "db":
        return "dB";
      case "level":
        return levelUnit;
      default:
        return "";
    }
  }

  /** Commits one settings field on Enter: an SI-prefixed text for an Hz field, a plain number for the rest; an empty optional field leaves it unset. */
  function commitField(field: MeasurementField, text: string): void {
    fieldError = "";
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    let value: number | undefined;
    if (text.trim() === "") {
      if (field.optional !== true) {
        fieldError = `${field.label} is not a number`;
        return;
      }
    } else if (field.unit === "hz" || field.unit === "s") {
      const parsed = parseQuantity(text, fieldSiUnit(field));
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
    } else {
      value = Number(text);
      if (!Number.isFinite(value)) {
        fieldError = `${field.label} is not a number`;
        return;
      }
    }
    const next: MeasurementSetting = { ...held };
    if (value === undefined) {
      delete next[field.id];
    } else {
      next[field.id] = value;
    }
    void measure.update(stream, { measurement: next });
  }

  /** Commits the OBW's mode select. */
  function commitMode(mode: string): void {
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    void measure.update(stream, { measurement: { ...held, mode: mode === "db_down" ? "db_down" : "percent" } });
  }

  /** Adds an adjacent channel at the main channel's width (doc/webui.md#layer-2). */
  function addAdjacent(): void {
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    const width = (held.stop ?? 0) - (held.start ?? 0);
    void measure.update(stream, { measurement: { ...held, adjacent: [...(held.adjacent ?? []), { offset: width, bandwidth: width }] } });
  }

  /** Removes one adjacent channel. */
  function removeAdjacent(index: number): void {
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    void measure.update(stream, { measurement: { ...held, adjacent: (held.adjacent ?? []).filter((_band, at) => at !== index) } });
  }

  /** Commits one adjacent channel's field on Enter: an SI-prefixed text in the edge unit. */
  function commitAdjacent(index: number, which: "offset" | "bandwidth", text: string): void {
    fieldError = "";
    const held = settings.measurement;
    if (held === undefined) {
      return;
    }
    const parsed = parseQuantity(text, edgeUnit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    const adjacent = (held.adjacent ?? []).map((band, at) => (at === index ? { ...band, [which]: parsed.value } : band));
    void measure.update(stream, { measurement: { ...held, adjacent } });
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

  /** A limit point's x as the chip grid shows it: the SI mantissa in the box, the unit in the unit column. */
  function xParts(value: number): { mantissa: string; unit: string } {
    return pointUnit === "Hz" || pointUnit === "s" ? formatSI(value, pointUnit) : formatParts(value, pointUnit);
  }

  /** Commits one point field on Enter: x as an SI-prefixed text in the point unit, y as a plain number; an x box shows the value back. */
  function commitPoint(line: LimitSetting, index: number, which: "x" | "y", input: HTMLInputElement): void {
    fieldError = "";
    let value: number;
    if (which === "x") {
      const parsed = parseQuantity(input.value, pointUnit);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
      input.value = xParts(value).mantissa;
    } else {
      value = Number(input.value);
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
      {#each list as descriptor (descriptor.id)}
        <option value={descriptor.id}>{descriptor.label}</option>
      {/each}
    </select>
    {#if chosen !== null}
      {#if chosen.id === "obw"}
        <div class="lab"><label for={`${session.deviceId}-measure-mode`}>Mode</label></div>
        <select
          class="box wide"
          id={`${session.deviceId}-measure-mode`}
          aria-label="OBW mode"
          value={obwMode}
          onchange={(event) => commitMode(event.currentTarget.value)}
        >
          <option value="percent">x % power</option>
          <option value="db_down">x dB down</option>
        </select>
      {/if}
      {#each chosen.fields as field (field.id)}
        {#if chosen.id !== "obw" || (field.id === "percent") === (obwMode === "percent")}
          <div class="lab"><label for={`${session.deviceId}-measure-${field.id}`}>{field.label}</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-measure-${field.id}`}
            aria-label={`${field.label} of the measurement`}
            value={fieldText(field)}
            disabled={chosen.id === "burst" && field.id === "db" && (settings.measurement?.threshold ?? null) !== null}
            placeholder={field.optional === true && (field.unit === "hz" || field.unit === "s") ? "auto" : ""}
            onkeydown={(event) => {
              if (event.key === "Enter") {
                commitField(field, event.currentTarget.value);
              }
            }}
          />
          <span class="unitcol">{fieldUnit(field)}</span>
        {/if}
      {/each}
      {#if chosen.id === "aclr"}
        {#each settings.measurement?.adjacent ?? [] as band, index (index)}
          <div class="lab"><label for={`${session.deviceId}-measure-a${index}-offset`}>A{index + 1} offset</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-measure-a${index}-offset`}
            aria-label={`A${index + 1} offset of the measurement`}
            value={formatSI(band.offset, edgeUnit).mantissa}
            onkeydown={(event) => {
              if (event.key === "Enter") {
                commitAdjacent(index, "offset", event.currentTarget.value);
              }
            }}
          />
          <span class="unitcol">{formatSI(band.offset, edgeUnit).unit}</span>
          <div class="lab ptlab">
            <label for={`${session.deviceId}-measure-a${index}-bandwidth`}>A{index + 1} width</label>
            <button
              class="trash"
              aria-label={`Remove adjacent channel ${index + 1}`}
              title="Remove the adjacent channel"
              onclick={() => removeAdjacent(index)}
            >
              ✕
            </button>
          </div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-measure-a${index}-bandwidth`}
            aria-label={`A${index + 1} width of the measurement`}
            value={formatSI(band.bandwidth, edgeUnit).mantissa}
            onkeydown={(event) => {
              if (event.key === "Enter") {
                commitAdjacent(index, "bandwidth", event.currentTarget.value);
              }
            }}
          />
          <span class="unitcol">{formatSI(band.bandwidth, edgeUnit).unit}</span>
        {/each}
        {#if (settings.measurement?.adjacent?.length ?? 0) < 4}
          <button
            class="addadj"
            aria-label="Add an adjacent channel"
            title="Adds an adjacent channel pair at the main channel's width"
            onclick={addAdjacent}
          >
            + Add adjacent channel
          </button>
        {/if}
      {/if}
      <div class="lab"><span>{chosen.label}</span></div>
      <span class="box roval rowval" data-testid="measurement-value">{measurementValue(result)}</span>
      {#if result !== null && result.warnings.length > 0}
        <span class="message">{result.warnings.join("; ")}</span>
      {/if}
      {#each rows as row, index (index)}
        <div class="lab"><span>{row.label}</span></div>
        <span class="box roval rowval" data-testid="measurement-row">{row.value}</span>
      {/each}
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
                    value={String(line.trace_no ?? 1)}
                    onchange={(event) => measure.patchLimitLine(stream, line.id, { trace_no: Number(event.currentTarget.value) })}
                  >
                    {#each [1, 2, 3, 4, 5, 6] as number (number)}
                      <option value={String(number)}>T{number}</option>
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
                </div>
                <div class="pgrid">
                  {#each line.points as point, index (index)}
                    {@const xs = xParts(point.x)}
                    <div class="lab"><label for={`${session.deviceId}-${line.id}-x${index}`}>x{index + 1}</label></div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-${line.id}-x${index}`}
                      aria-label={`${line.id} point ${index + 1} x`}
                      value={xs.mantissa}
                      onkeydown={(event) => {
                        if (event.key === "Enter") {
                          commitPoint(line, index, "x", event.currentTarget);
                        }
                      }}
                    />
                    <span class="unitcol">{xs.unit}</span>
                    <div class="lab ptlab">
                      <label for={`${session.deviceId}-${line.id}-y${index}`}>y{index + 1}</label>
                      <button
                        class="trash"
                        aria-label={`Remove point ${index + 1} of ${line.id}`}
                        disabled={line.points.length <= 2}
                        onclick={() => measure.patchLimitLine(stream, line.id, { points: line.points.filter((_point, at) => at !== index) })}
                      >
                        ✕
                      </button>
                    </div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-${line.id}-y${index}`}
                      aria-label={`${line.id} point ${index + 1} y`}
                      value={String(point.y)}
                      onkeydown={(event) => {
                        if (event.key === "Enter") {
                          commitPoint(line, index, "y", event.currentTarget);
                        }
                      }}
                    />
                    <span class="unitcol">{line.unit}</span>
                  {/each}
                </div>
                <div class="bar">
                  <button
                    class="full"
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
          <button data-testid="import-button" onclick={() => fileInput?.click()}>Import…</button>
          <input
            hidden
            bind:this={fileInput}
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
    min-width: 0;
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
  /* A result-table row has no unit column of its own: its value spans the box and unit columns. */
  .rowval {
    grid-column: 2 / 4;
  }
  .unitcol {
    white-space: nowrap;
    overflow: hidden;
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
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 0.3rem;
  }
  .bar .full {
    grid-column: 1 / 3;
  }
  .trash {
    padding: 0 0.3rem;
    font-size: 0.9em;
  }
  /* The ACLR's adjacent-channel add button spans the chip grid's columns. */
  .addadj {
    grid-column: 1 / 4;
    margin-top: 0.15rem;
  }
  .switch {
    margin: 0;
  }
  .ptlab {
    flex-direction: row;
    align-items: center;
    gap: 0.3rem;
  }
</style>
