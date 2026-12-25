<script lang="ts">
  import { traceStreams } from "./lib/rendered";
  import TransmitterControls from "./TransmitterControls.svelte";
  import { channelLabel } from "./lib/views";
  import { errorMessage, numberText, formatParts, formatSI, parseQuantity } from "./lib/format";
  import { addLimitPoint, distanceOfSeconds, moveFixtureUp, secondsOfDistance, type ExtensionSetting, type FixtureSetting, type PortExtensionSetting } from "./lib/measure";
  import {
    channelWindow,
    defaultMeasurement,
    limitLevel,
    limitSummary,
    measurementRows,
    measurementValue,
    measurementsFor,
    measureOfFrame,
    nextRippleId,
    rippleSummary,
    s_formats,
    sFormatUnit,
    type LimitSetting,
    newTransducer,
    type TransducerKind,
    type TransducerSetting,
    type MeasurementField,
    type MeasurementReadout,
    type MeasurementSetting,
    type MeasureHeader,
    type RippleTableSetting,
    type SFormat,
    noiseDetector,
  } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { axisValues, frameStep } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { applies, dataKind } from "./lib/data_kind";

  // The Measure chip of a device card: the measurements layer 2 computes as a select, the chosen one's settings in the
  // chip grid, the newest frame's result as a compact table, and the stream's limit lines with their verdicts. Nothing
  // mock: a measurement the server does not compute is not listed.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const current = $derived(streams.find((candidate) => candidate.id === stream));
  const channels = $derived(current?.channels ?? []);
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
  // What the stream delivers decides which measurements and sections the chip offers (lib/data_kind.ts).
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), frame?.header.x.unit ?? ""));
  const list = $derived(measurementsFor(kind));
  const chosen = $derived(list.find((descriptor) => descriptor.id === settings.measurement?.id) ?? null);
  const transmitter = $derived(["phase_noise", "sem", "spurious"].includes(chosen?.id ?? ""));
  // The OBW's mode select and the result table's rows.
  const obwMode = $derived(settings.measurement?.mode ?? "percent");
  const rows = $derived(measurementRows(result, pointUnit, frame?.channels[0]?.unit ?? "", frameStep(frame)));
  // The threshold's unit column: the newest frame's channel unit, dBm until a frame arrives.
  const levelUnit = $derived(frame?.channels[0]?.unit || "dBm");

  /** The edges' defaults: the schema's current window when the settings carry none, or when `own` is false. */
  function edge(id: "start" | "stop", own = true): number {
    const held = own ? settings.measurement?.[id] : undefined;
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
    // A mask and a spurious range are laid out on the whole span, not on a channel window picked before.
    const own = id !== "sem" && id !== "spurious";
    let window = { start: edge("start", own), stop: edge("stop", own) };
    if (id === "aclr" || id === "cnr") {
      window = channelWindow(window, { start: edge("start", false), stop: edge("stop", false) });
    }
    void measure.update(stream, { measurement: defaultMeasurement(id, window.start, window.stop) });
  }

  /** The current value of one settings field, undefined when it is unset. */
  function fieldValue(field: MeasurementField): number | undefined {
    const held: number | undefined = settings.measurement?.[field.id];
    return held;
  }

  /** The SI unit of one settings field: the schema's edge unit for an Hz field, seconds for an `s` field, metres for a length. */
  function fieldSiUnit(field: MeasurementField): string {
    if (field.unit === "s") {
      return "s";
    }
    return field.unit === "m" ? "m" : edgeUnit;
  }

  /** The detector a noise density needs, where the device has it and another is set. */
  const detector = $derived(noiseDetector(schema, frame?.channels[0]?.id ?? "", session.values));

  async function setDetector(): Promise<void> {
    fieldError = "";
    try {
      await session.write(detector!.id, detector!.value);
    } catch (reason) {
      fieldError = errorMessage(reason);
    }
  }

  /** One settings field's box text: the SI mantissa for an Hz, s or m field, the plain number for the rest. */
  function fieldText(field: MeasurementField): string {
    const value = fieldValue(field);
    if (value === undefined) {
      return "";
    }
    return field.unit === "hz" || field.unit === "s" ? formatSI(value, fieldSiUnit(field)).mantissa : numberText(value);
  }

  /** One settings field's unit column: the SI unit of its value, or its kind's unit. */
  function fieldUnit(field: MeasurementField): string {
    switch (field.unit) {
      case "hz":
      case "s": {
        const value = fieldValue(field);
        return value === undefined ? fieldSiUnit(field) : formatSI(value, fieldSiUnit(field)).unit;
      }
      case "m":
        return "m";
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
    } else {
      const shown = fieldUnit(field);
      const parsed = parseQuantity(text, field.unit === "hz" || field.unit === "s" ? fieldSiUnit(field) : shown, shown);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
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

  /** Adds an adjacent channel at the main channel's width. */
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
    const band = held.adjacent?.[index];
    const parsed = parseQuantity(text, edgeUnit, band === undefined ? edgeUnit : formatSI(band[which], edgeUnit).unit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    const adjacent = (held.adjacent ?? []).map((band, at) => (at === index ? { ...band, [which]: parsed.value } : band));
    void measure.update(stream, { measurement: { ...held, adjacent } });
  }

  /** Adds a limit line across the newest frame's window, in the frame's channel unit — `dB` on a complex channel. */
  function addLine(): void {
    fieldError = "";
    const xs = frame === null ? [] : axisValues(frame.header.x);
    const from = xs[0] ?? edge("start");
    const to = xs[xs.length - 1] ?? edge("stop");
    const channel = frame?.channels[0];
    const unit = channel === undefined ? "dBm" : channel.complex === true ? "dB" : channel.unit === "" ? "dBm" : channel.unit;
    const reference = session.shown?.schema.parameters?.find((parameter) => parameter.tag === "spectrum.ref_level");
    const top = reference === undefined || reference.unit !== unit ? undefined : session.shown?.values[reference.id];
    const level = channel === undefined || channel.complex ? 0 : limitLevel(channel.values, unit, typeof top === "number" ? top : undefined);
    measure.addLimitLine(stream, from, to, unit, level);
  }

  /**
   * A band's max unit column: the unit the server reports for the table in `ripple.tables[].unit`, the format's unit
   * until a frame carries one.
   */
  function rippleUnit(table: RippleTableSetting): string {
    return header?.ripple?.tables.find((candidate) => candidate.id === table.id)?.unit ?? sFormatUnit(table.format ?? "logmag");
  }

  /** A number box's text in its unit: the SI mantissa for an `s` or `Hz` unit, the plain formatter's for the rest. */
  function unitParts(unit: string, value: number): { mantissa: string; unit: string } {
    return unit === "s" || unit === "Hz" ? formatSI(value, unit) : formatParts(value, unit);
  }

  /** A limit point's x as the chip grid shows it: the SI mantissa in the box, the unit in the unit column. */
  function xParts(value: number): { mantissa: string; unit: string } {
    return pointUnit === "Hz" || pointUnit === "s" ? formatSI(value, pointUnit) : formatParts(value, pointUnit);
  }

  /** Commits one point field on Enter: x and y as quantity texts in their units; the box shows the value back. */
  function commitPoint(line: LimitSetting, index: number, which: "x" | "y", input: HTMLInputElement): void {
    fieldError = "";
    let value: number;
    if (which === "x") {
      const parsed = parseQuantity(input.value, pointUnit, xParts(line.points[index].x).unit);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
      input.value = xParts(value).mantissa;
    } else {
      const parsed = parseQuantity(input.value, line.unit, unitParts(line.unit, line.points[index].y).unit);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
      input.value = unitParts(line.unit, value).mantissa;
    }
    measure.patchLimitLine(stream, line.id, { points: line.points.map((point, at) => (at === index ? { ...point, [which]: value } : point)) });
  }

  // The transducer chain of the stream: each edit sends the whole list.
  const transducers = $derived(settings.transducers ?? []);
  let openTransducers = $state(false);
  let openFactors = $state<Record<number, boolean>>({});
  let transducerInput = $state<HTMLInputElement | undefined>(undefined);

  function setTransducers(next: TransducerSetting[]): void {
    void measure.update(stream, { transducers: next });
  }

  function patchTransducer(index: number, patch: Partial<TransducerSetting>): void {
    setTransducers(transducers.map((factor, at) => (at === index ? { ...factor, ...patch } : factor)));
  }

  function addTransducer(): void {
    const xs = frame?.header.x.unit === "Hz" ? axisValues(frame.header.x) : [];
    setTransducers([...transducers, newTransducer(transducers, xs[0] ?? edge("start"), xs[xs.length - 1] ?? edge("stop"))]);
  }

  /** Commits one table field on Enter: `column` 0 is the frequency, 1 the factor in dB. */
  function commitFactor(index: number, point: number, column: 0 | 1, input: HTMLInputElement): void {
    fieldError = "";
    const unit = column === 0 ? "Hz" : "dB";
    const held = transducers[index]?.points[point]?.[column] ?? 0;
    const parsed = parseQuantity(input.value, unit, unitParts(unit, held).unit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    input.value = unitParts(unit, parsed.value).mantissa;
    const points = (transducers[index]?.points ?? []).map((pair, at): [number, number] =>
      at !== point ? pair : column === 0 ? [parsed.value, pair[1]] : [pair[0], parsed.value],
    );
    patchTransducer(index, { points });
  }

  // Port extension and fixtures of an S-parameter stream.
  const extension = $derived<ExtensionSetting>(settings.port_extension ?? { on: false, ports: [{}, {}] });
  const fixtures = $derived(settings.fixtures ?? []);
  let openDeembed = $state(false);
  let maxDelay = $state<number | null>(null);
  let fixtureInputs = $state<(HTMLInputElement | undefined)[]>([]);
  const port_numbers = [1, 2] as const;
  const extension_fields = [
    { key: "delay", label: "delay", unit: "s" },
    { key: "loss", label: "loss", unit: "dB" },
    { key: "loss_hz", label: "loss at", unit: "Hz" },
    { key: "dc_loss", label: "DC loss", unit: "dB" },
  ] as const;

  function patchPort(port: 1 | 2, patch: Partial<PortExtensionSetting>): void {
    const ports: ExtensionSetting["ports"] = [...extension.ports];
    ports[port - 1] = { ...ports[port - 1], ...patch };
    void measure.update(stream, { port_extension: { ...extension, ports } });
  }

  /** The text of an extension field: the value in its unit, the defaults shown where unset. */
  function extensionText(port: 1 | 2, key: (typeof extension_fields)[number]["key"], unit: string): string {
    const value = extension.ports[port - 1][key] ?? (key === "loss_hz" ? 1e9 : 0);
    if (unit === "dB") {
      return `${numberText(value)} dB`;
    }
    const parts = formatSI(value, unit);
    return `${parts.mantissa} ${parts.unit}`;
  }

  function commitExtension(port: 1 | 2, key: (typeof extension_fields)[number]["key"], unit: string, input: HTMLInputElement): void {
    fieldError = "";
    const held = extension.ports[port - 1][key] ?? (key === "loss_hz" ? 1e9 : 0);
    const parsed = parseQuantity(input.value, unit, unit === "dB" ? unit : formatSI(held, unit).unit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    patchPort(port, { [key]: parsed.value });
  }

  /** The length and the velocity factor are another way to enter the delay; a length is one way. */
  function commitLength(port: 1 | 2, length: string, factor: string): void {
    fieldError = "";
    const parsedLength = parseQuantity(length, "m");
    const parsedFactor = parseQuantity(factor, "");
    const metres = parsedLength.ok ? parsedLength.value : NaN;
    const vf = parsedFactor.ok ? parsedFactor.value : NaN;
    if (!Number.isFinite(metres) || !(vf > 0 && vf <= 1)) {
      fieldError = "a length is a number in m and a velocity factor above 0 and at most 1";
      return;
    }
    patchPort(port, { velocity_factor: vf, delay: secondsOfDistance(metres, vf, false) });
  }

  function setFixtures(next: FixtureSetting[]): void {
    void measure.update(stream, { fixtures: next });
  }

  function patchFixture(index: number, patch: Partial<FixtureSetting>): void {
    setFixtures(fixtures.map((fixture, at) => (at === index ? { ...fixture, ...patch } : fixture)));
  }

  // The ripple tables of the stream: up to eight, edited in their own section.
  const rippleTables = $derived(settings.ripple ?? []);
  let openRipple = $state(false);
  let rippleInput = $state<HTMLInputElement | undefined>(undefined);

  /** The x values of the newest frame's window, for a new table's band. */
  function windowEdges(): [number, number] {
    const xs = frame === null ? [] : axisValues(frame.header.x);
    return [xs[0] ?? edge("start"), xs[xs.length - 1] ?? edge("stop")];
  }

  /** Patches one ripple table and sends the settings. */
  function patchTable(id: string, patch: Partial<RippleTableSetting>): void {
    fieldError = "";
    void measure.update(stream, { ripple: rippleTables.map((table) => (table.id === id ? { ...table, ...patch } : table)) });
  }

  /** Adds a ripple table over the newest frame's window and opens it. */
  function addTable(): void {
    fieldError = "";
    const id = nextRippleId(rippleTables);
    const [from, to] = windowEdges();
    void measure.update(stream, { ripple: [...rippleTables, { id, trace_no: 1, bands: [{ f1: from, f2: to, max: 0 }] }] });
    openSects[id] = true;
  }

  /** Removes a ripple table and sends the settings. */
  function removeTable(id: string): void {
    void measure.update(stream, { ripple: rippleTables.filter((table) => table.id !== id) });
  }

  /** Adds a band after the table's last one, half the window wide at most; a table whose last band reaches the window's end starts over at its start, and a window of no width adds nothing. */
  function addBand(table: RippleTableSetting): void {
    const [from, to] = windowEdges();
    if (to <= from) {
      return;
    }
    const last = table.bands[table.bands.length - 1];
    const full = last === undefined || last.f2 >= to;
    const f1 = full ? from : last.f2;
    const f2 = full ? from + (to - from) / 2 : Math.min(last.f2 + (to - from) / 2, to);
    patchTable(table.id, { bands: [...table.bands, { f1, f2, max: 0 }] });
  }

  /** Commits one band field on Enter: the edges as quantity texts in the point unit, max as one in the table's unit; the box shows the value back. */
  function commitBand(table: RippleTableSetting, index: number, which: "f1" | "f2" | "max", input: HTMLInputElement): void {
    fieldError = "";
    let value: number;
    if (which === "max") {
      const parsed = parseQuantity(input.value, rippleUnit(table), unitParts(rippleUnit(table), table.bands[index].max).unit);
      if (!parsed.ok) {
        fieldError = `${table.id}: ${parsed.reason}`;
        return;
      }
      value = parsed.value;
      input.value = unitParts(rippleUnit(table), value).mantissa;
    } else {
      const parsed = parseQuantity(input.value, pointUnit, xParts(table.bands[index][which]).unit);
      if (!parsed.ok) {
        fieldError = parsed.reason;
        return;
      }
      value = parsed.value;
      input.value = xParts(value).mantissa;
    }
    patchTable(table.id, { bands: table.bands.map((band, at) => (at === index ? { ...band, [which]: value } : band)) });
  }
</script>

<div class="measure" role="group" aria-label="Measure">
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
            onchange={(event) => commitField(field, event.currentTarget.value)}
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
            onchange={(event) => commitAdjacent(index, "offset", event.currentTarget.value)}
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
            onchange={(event) => commitAdjacent(index, "bandwidth", event.currentTarget.value)}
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
      {#if !transmitter}
        {@render results()}
      {/if}
    {/if}
  </div>
  {#snippet results()}
    {#if chosen !== null}
      <div class="lab"><span>{chosen.label}</span></div>
      <span class="box roval rowval" data-testid="measurement-value">{result === null ? "waiting for a sweep" : measurementValue(result, frameStep(frame))}</span>
      {#if result !== null && result.warnings.length > 0}
        <span class="message">{result.warnings.join("; ")}</span>
        {#if result.warnings.some((warning) => warning.includes("detector")) && detector !== null}
          <button class="message-act" onclick={() => void setDetector()}>Set the detector to {detector.label}</button>
        {/if}
      {/if}
      {#each rows as row, index (index)}
        <div class="lab"><span>{row.label}</span></div>
        <span class="box roval rowval" data-testid="measurement-row">{row.value}</span>
      {/each}
    {/if}
  {/snippet}
  {#if settings.measurement !== undefined && transmitter}
    <TransmitterControls
      id={`${session.deviceId}-measure`}
      setting={settings.measurement}
      {result}
      xUnit={pointUnit}
      {edgeUnit}
      {levelUnit}
      serverError={measure.error}
      onchange={(next) => void measure.update(stream, { measurement: next })}
      {results}
      {session}
      {stream}
    />
  {/if}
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
                    value={String(line.trace_no ?? 1)}
                    onchange={(event) => measure.patchLimitLine(stream, line.id, { trace_no: Number(event.currentTarget.value) })}
                  >
                    {#each [1, 2, 3, 4, 5, 6] as number (number)}
                      <option value={String(number)}>T{number}</option>
                    {/each}
                  </select>
                  {#if channels.length > 1}
                    <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-channel`}>Channel</label></div>
                    <select
                      class="box wide"
                      id={`${session.deviceId}-limit-${line.id}-channel`}
                      aria-label={`Channel of ${line.id}`}
                      value={line.channel ?? ""}
                      onchange={(event) => measure.patchLimitLine(stream, line.id, { channel: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
                    >
                      <option value="">The trace's</option>
                      {#each channels as channel (channel)}
                        <option value={channel}>{channelLabel(current, channel)}</option>
                      {/each}
                    </select>
                  {/if}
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
                  {#if applies.limit_format.includes(kind)}
                  <div class="lab"><label for={`${session.deviceId}-limit-${line.id}-format`}>Format</label></div>
                  <select
                    class="box wide"
                    id={`${session.deviceId}-limit-${line.id}-format`}
                    aria-label={`Format of ${line.id}`}
                    value={line.format ?? "logmag"}
                    disabled={line.relative === true}
                    title={line.relative === true ? "A relative line compares in dB" : "The format an absolute line on a complex channel compares in"}
                    onchange={(event) => {
                      const format = event.currentTarget.value as SFormat;
                      measure.patchLimitLine(stream, line.id, { format, unit: sFormatUnit(format) });
                    }}
                  >
                    {#each s_formats as candidate (candidate.id)}
                      <option value={candidate.id}>{candidate.label}{candidate.unit === "" ? "" : ` (${candidate.unit})`}</option>
                    {/each}
                  </select>
                  {/if}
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
                    {@const ys = unitParts(line.unit, point.y)}
                    <div class="lab"><label for={`${session.deviceId}-${line.id}-x${index}`}>x{index + 1}</label></div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-${line.id}-x${index}`}
                      aria-label={`${line.id} point ${index + 1} x`}
                      value={xs.mantissa}
                      onchange={(event) => commitPoint(line, index, "x", event.currentTarget)}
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
                      value={ys.mantissa}
                      onchange={(event) => commitPoint(line, index, "y", event.currentTarget)}
                    />
                    <span class="unitcol">{ys.unit}</span>
                  {/each}
                </div>
                <div class="bar two">
                  <button
                    class="full"
                    aria-label={`Add a point to ${line.id}`}
                    onclick={() => {
                      measure.patchLimitLine(stream, line.id, { points: addLimitPoint(line.points, ...windowEdges()) });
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
  {#if kind === "sparam"}
    <div class="sect" data-testid="deembed">
      <div class="shead">
        <button class="shexpand" aria-expanded={openDeembed} onclick={() => (openDeembed = !openDeembed)}>
          <span class="nm">De-embedding</span>
          <span class="st">{extension.on ? "extension on" : "extension off"} · {fixtures.filter((fixture) => fixture.enabled !== false).length} fixtures on</span>
        </button>
      </div>
      {#if openDeembed}
        <div class="sbody">
          <label class="opt">
            <input type="checkbox" class="switch" checked={extension.on} onchange={(event) => void measure.update(stream, { port_extension: { ...extension, on: event.currentTarget.checked } })} />
            Port extension
          </label>
          {#each port_numbers as port (port)}
            {@const delay = extension.ports[port - 1].delay ?? 0}
            {@const vf = extension.ports[port - 1].velocity_factor ?? 1}
            <div class="pgrid" data-port={port}>
              {#each extension_fields as field (field.key)}
                <div class="lab"><label for={`${session.deviceId}-ext-${port}-${field.key}`}>P{port} {field.label}</label></div>
                <input
                  class="box wide"
                  type="text"
                  id={`${session.deviceId}-ext-${port}-${field.key}`}
                  aria-label={`Port ${port} ${field.label}`}
                  value={extensionText(port, field.key, field.unit)}
                  onchange={(event) => commitExtension(port, field.key, field.unit, event.currentTarget)}
                />
              {/each}
              <div class="lab"><label for={`${session.deviceId}-ext-${port}-length`}>P{port} length (m)</label></div>
              <input
                class="box wide"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-ext-${port}-length`}
                aria-label={`Port ${port} length`}
                value={numberText(Number(distanceOfSeconds(delay, vf, false).toPrecision(6)))}
                onchange={(event) => commitLength(port, event.currentTarget.value, String(vf))}
              />
              <div class="lab"><label for={`${session.deviceId}-ext-${port}-vf`}>P{port} vel. factor</label></div>
              <input
                class="box wide"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-ext-${port}-vf`}
                aria-label={`Port ${port} velocity factor`}
                value={numberText(vf)}
                onchange={(event) => {
                  const next = Number(event.currentTarget.value.replace(",", "."));
                  if (next > 0 && next <= 1) {
                    patchPort(port, { velocity_factor: next });
                  }
                }}
              />
            </div>
            <div class="bar two">
              <button title="Connect an open or a short at the end of the port's line first" onclick={() => void measure.autoExtension(stream, port).then((limit) => (maxDelay = limit ?? maxDelay))}>
                Auto port {port} (open or short)
              </button>
            </div>
          {/each}
          {#if maxDelay !== null}
            <p class="twarn" data-testid="max-delay">The fit is unambiguous up to a delay of {formatSI(maxDelay, "s").mantissa} {formatSI(maxDelay, "s").unit} at this point spacing.</p>
          {/if}
          {#each port_numbers as port (port)}
            {#each fixtures as fixture, index (index)}
              {#if fixture.port === port}
                <div class="sect" data-fixture={fixture.name}>
                  <div class="shead">
                    <span class="nm">P{port} {fixture.name}</span>
                    <span class="sp">
                      <input type="checkbox" class="switch" aria-label={`Apply ${fixture.name} on port ${port}`} checked={fixture.enabled !== false} onchange={(event) => patchFixture(index, { enabled: event.currentTarget.checked })} />
                      <button class="trash" aria-label={`Move ${fixture.name} on port ${port} earlier`} title="Apply earlier" onclick={() => setFixtures(moveFixtureUp(fixtures, index))}>↑</button>
                      <button class="trash" aria-label={`Delete ${fixture.name} on port ${port}`} title="Delete the fixture" onclick={() => setFixtures(fixtures.filter((_fixture, at) => at !== index))}></button>
                    </span>
                  </div>
                  <div class="pgrid">
                    <div class="lab"><label for={`${session.deviceId}-fixture-${index}-mode`}>Action</label></div>
                    <select class="box wide" id={`${session.deviceId}-fixture-${index}-mode`} aria-label={`Action of ${fixture.name} on port ${port}`} value={fixture.mode} onchange={(event) => patchFixture(index, { mode: event.currentTarget.value === "embed" ? "embed" : "deembed" })}>
                      <option value="deembed">De-embed (remove)</option>
                      <option value="embed">Embed (add)</option>
                    </select>
                    <div class="lab"><label for={`${session.deviceId}-fixture-${index}-side`}>Faces VNA</label></div>
                    <select class="box wide" id={`${session.deviceId}-fixture-${index}-side`} aria-label={`VNA side of ${fixture.name} on port ${port}`} value={String(fixture.vna_side)} onchange={(event) => patchFixture(index, { vna_side: event.currentTarget.value === "2" ? 2 : 1 })}>
                      <option value="1">File port 1</option>
                      <option value="2">File port 2</option>
                    </select>
                  </div>
                </div>
              {/if}
            {/each}
            <div class="bar two">
              <button onclick={() => fixtureInputs[port - 1]?.click()}>Import .s2p to port {port}…</button>
              <input
                hidden
                bind:this={fixtureInputs[port - 1]}
                type="file"
                data-testid={`import-fixture-${port}`}
                aria-label={`Import a fixture of port ${port}`}
                accept=".s2p"
                onchange={(event) => {
                  const file = event.currentTarget.files?.[0];
                  event.currentTarget.value = "";
                  if (file !== undefined) {
                    void measure.importFixture(stream, port, file);
                  }
                }}
              />
            </div>
          {/each}
          {#each header?.deembed?.warnings ?? [] as warning (warning)}
            <p class="twarn" data-testid="deembed-warning">{warning}</p>
          {/each}
        </div>
      {/if}
    </div>
  {/if}
  {#if applies.transducers.includes(kind)}
    <div class="sect" data-testid="transducers">
      <div class="shead">
        <button class="shexpand" aria-expanded={openTransducers} onclick={() => (openTransducers = !openTransducers)}>
          <span class="nm">Transducers</span>
          <span class="st">{transducers.length === 0 ? "none" : `${transducers.filter((factor) => factor.enabled !== false).length} of ${transducers.length} on`}</span>
        </button>
      </div>
      {#if openTransducers}
        <div class="sbody">
          {#each transducers as factor, index (index)}
            {@const open = openFactors[index] === true}
            <div class="sect" data-transducer={factor.name}>
              <div class="shead">
                <button class="shexpand" aria-expanded={open} onclick={() => (openFactors[index] = !open)}>
                  <span class="nm">{factor.name}</span>
                  <span class="st">{factor.kind} · {factor.points.length} points</span>
                </button>
                <span class="sp">
                  <input
                    type="checkbox"
                    class="switch"
                    aria-label={`Apply ${factor.name}`}
                    checked={factor.enabled !== false}
                    onchange={(event) => patchTransducer(index, { enabled: event.currentTarget.checked })}
                  />
                  <button class="trash" aria-label={`Delete ${factor.name}`} title="Delete the factor" onclick={() => setTransducers(transducers.filter((_factor, at) => at !== index))}></button>
                </span>
              </div>
              {#if open}
                <div class="sbody">
                  <div class="pgrid">
                    <div class="lab"><label for={`${session.deviceId}-transducer-${index}-name`}>Name</label></div>
                    <input
                      class="box wide"
                      type="text"
                      id={`${session.deviceId}-transducer-${index}-name`}
                      aria-label={`Name of ${factor.name}`}
                      value={factor.name}
                      onchange={(event) => patchTransducer(index, { name: event.currentTarget.value })}
                    />
                    <div class="lab"><label for={`${session.deviceId}-transducer-${index}-kind`}>Kind</label></div>
                    <select
                      class="box wide"
                      id={`${session.deviceId}-transducer-${index}-kind`}
                      aria-label={`Kind of ${factor.name}`}
                      value={factor.kind}
                      onchange={(event) => patchTransducer(index, { kind: event.currentTarget.value as TransducerKind })}
                    >
                      <option value="loss">Loss (added)</option>
                      <option value="gain">Gain (subtracted)</option>
                      <option value="antenna">Antenna factor (dB/m)</option>
                    </select>
                  </div>
                  <div class="pgrid">
                    {#each factor.points as point, at (at)}
                      {@const f = unitParts("Hz", point[0])}
                      <div class="lab"><label for={`${session.deviceId}-transducer-${index}-f${at}`}>f{at + 1}</label></div>
                      <input
                        class="box"
                        type="text"
                        inputmode="decimal"
                        id={`${session.deviceId}-transducer-${index}-f${at}`}
                        aria-label={`${factor.name} point ${at + 1} frequency`}
                        value={f.mantissa}
                        onchange={(event) => commitFactor(index, at, 0, event.currentTarget)}
                      />
                      <span class="unitcol">{f.unit}</span>
                      <div class="lab ptlab">
                        <label for={`${session.deviceId}-transducer-${index}-db${at}`}>dB{at + 1}</label>
                        <button
                          class="trash"
                          aria-label={`Remove point ${at + 1} of ${factor.name}`}
                          disabled={factor.points.length <= 2}
                          onclick={() => patchTransducer(index, { points: factor.points.filter((_point, other) => other !== at) })}
                        >
                          ✕
                        </button>
                      </div>
                      <input
                        class="box"
                        type="text"
                        inputmode="decimal"
                        id={`${session.deviceId}-transducer-${index}-db${at}`}
                        aria-label={`${factor.name} point ${at + 1} factor`}
                        value={String(point[1])}
                        onchange={(event) => commitFactor(index, at, 1, event.currentTarget)}
                      />
                      <span class="unitcol">dB</span>
                    {/each}
                  </div>
                  <div class="bar two">
                    <button
                      class="full"
                      aria-label={`Add a point to ${factor.name}`}
                      onclick={() => {
                        const last = factor.points[factor.points.length - 1] ?? [1, 0];
                        patchTransducer(index, { points: [...factor.points, [last[0] * 2, last[1]]] });
                      }}
                    >
                      + Add point
                    </button>
                    <button aria-label={`Export ${factor.name} as JSON`} onclick={() => void measure.exportTransducer(stream, factor.name, "json")}>Export JSON</button>
                    <button aria-label={`Export ${factor.name} as CSV`} onclick={() => void measure.exportTransducer(stream, factor.name, "csv")}>Export CSV</button>
                  </div>
                </div>
              {/if}
            </div>
          {/each}
          {#each header?.transducers?.warnings ?? [] as warning (warning)}
            <p class="twarn" data-testid="transducer-warning">{warning}</p>
          {/each}
          <div class="bar two">
            <button data-testid="add-transducer" title="Adds a 0 dB loss across the shown window" onclick={addTransducer}>+ Add factor</button>
            <button onclick={() => transducerInput?.click()}>Import…</button>
            <input
              hidden
              bind:this={transducerInput}
              type="file"
              data-testid="import-transducers"
              aria-label="Import transducer factors"
              accept=".json,.csv,application/json,text/csv"
              onchange={(event) => {
                const file = event.currentTarget.files?.[0];
                event.currentTarget.value = "";
                if (file !== undefined) {
                  void measure.importTransducers(stream, file);
                }
              }}
            />
          </div>
        </div>
      {/if}
    </div>
  {/if}
  <div class="sect" data-testid="ripple">
    <div class="shead">
      <button class="shexpand" aria-expanded={openRipple} onclick={() => (openRipple = !openRipple)}>
        <span class="nm">Ripple</span>
        <span class="st">{rippleTables.length === 0 ? "none" : `${rippleTables.length} ${rippleTables.length === 1 ? "table" : "tables"}`}</span>
      </button>
    </div>
    {#if openRipple}
      <div class="sbody">
        {#each rippleTables as table (table.id)}
          {@const openTable = openSects[table.id] === true}
          <div class="sect" data-ripple={table.id}>
            <div class="shead">
              <button class="shexpand" aria-expanded={openTable} onclick={() => (openSects[table.id] = !openTable)}>
                <span class="nm">{table.name === undefined || table.name === "" ? table.id : table.name}</span>
                <span class="st">{rippleSummary(table)}</span>
              </button>
              <span class="sp">
                <button class="trash" aria-label={`Delete ${table.id}`} title="Delete the ripple table" onclick={() => removeTable(table.id)}></button>
              </span>
            </div>
            {#each header?.ripple?.tables.filter((entry) => entry.id === table.id && entry.passed === undefined) ?? [] as verdict (verdict.id)}
              <p class="message">Not evaluated: {verdict.reason}</p>
            {/each}
            {#if openTable}
              <div class="sbody">
                <div class="pgrid">
                  <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-name`}>Name</label></div>
                  <input
                    class="box wide"
                    type="text"
                    id={`${session.deviceId}-ripple-${table.id}-name`}
                    aria-label={`Name of ${table.id}`}
                    value={table.name ?? ""}
                    onchange={(event) => patchTable(table.id, { name: event.currentTarget.value })}
                  />
                  <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-trace`}>Trace</label></div>
                  <select
                    class="box wide"
                    id={`${session.deviceId}-ripple-${table.id}-trace`}
                    aria-label={`Trace of ${table.id}`}
                    value={String(table.trace_no ?? 1)}
                    onchange={(event) => patchTable(table.id, { trace_no: Number(event.currentTarget.value) })}
                  >
                    {#each [1, 2, 3, 4, 5, 6] as number (number)}
                      <option value={String(number)}>T{number}</option>
                    {/each}
                  </select>
                  <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-format`}>Format</label></div>
                  <select
                    class="box wide"
                    id={`${session.deviceId}-ripple-${table.id}-format`}
                    aria-label={`Format of ${table.id}`}
                    value={table.format ?? "logmag"}
                    onchange={(event) => patchTable(table.id, { format: event.currentTarget.value as SFormat })}
                  >
                    {#each s_formats as candidate (candidate.id)}
                      <option value={candidate.id}>{candidate.label}{candidate.unit === "" ? "" : ` (${candidate.unit})`}</option>
                    {/each}
                  </select>
                  {#each table.bands as band, index (index)}
                    {@const f1 = xParts(band.f1)}
                    {@const f2 = xParts(band.f2)}
                    {@const ms = unitParts(rippleUnit(table), band.max)}
                    <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-f1-${index}`}>B{index + 1} f1</label></div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-ripple-${table.id}-f1-${index}`}
                      aria-label={`${table.id} band ${index + 1} f1`}
                      value={f1.mantissa}
                      onchange={(event) => commitBand(table, index, "f1", event.currentTarget)}
                    />
                    <span class="unitcol">{f1.unit}</span>
                    <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-f2-${index}`}>B{index + 1} f2</label></div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-ripple-${table.id}-f2-${index}`}
                      aria-label={`${table.id} band ${index + 1} f2`}
                      value={f2.mantissa}
                      onchange={(event) => commitBand(table, index, "f2", event.currentTarget)}
                    />
                    <span class="unitcol">{f2.unit}</span>
                    <div class="lab ptlab">
                      <label for={`${session.deviceId}-ripple-${table.id}-max-${index}`}>B{index + 1} max</label>
                      <button
                        class="trash"
                        aria-label={`Remove band ${index + 1} of ${table.id}`}
                        disabled={table.bands.length <= 1}
                        onclick={() => patchTable(table.id, { bands: table.bands.filter((_band, at) => at !== index) })}
                      >
                        ✕
                      </button>
                    </div>
                    <input
                      class="box"
                      type="text"
                      inputmode="decimal"
                      id={`${session.deviceId}-ripple-${table.id}-max-${index}`}
                      aria-label={`${table.id} band ${index + 1} max ripple`}
                      value={ms.mantissa}
                      onchange={(event) => commitBand(table, index, "max", event.currentTarget)}
                    />
                    <span class="unitcol">{ms.unit}</span>
                  {/each}
                  {#if table.bands.length < 64}
                    <button class="addadj" aria-label={`Add a band to ${table.id}`} title="Adds a band after the last one" onclick={() => addBand(table)}>
                      + Add band
                    </button>
                  {/if}
                </div>
                <div class="bar two">
                  <button aria-label={`Export ${table.id} as JSON`} onclick={() => void measure.exportRipple(stream, table.id, "json")}>Export JSON</button>
                  <button aria-label={`Export ${table.id} as CSV`} onclick={() => void measure.exportRipple(stream, table.id, "csv")}>Export CSV</button>
                </div>
              </div>
            {/if}
          </div>
        {/each}
        <div class="bar two">
          <button data-testid="add-ripple" title="Adds a ripple table over the shown window" disabled={rippleTables.length >= 8} onclick={addTable}>+ Add table</button>
          <button data-testid="import-ripple-button" onclick={() => rippleInput?.click()}>Import…</button>
          <input
            hidden
            bind:this={rippleInput}
            type="file"
            data-testid="import-ripple"
            aria-label="Import ripple tables"
            accept=".json,.csv,application/json,text/csv"
            onchange={(event) => {
              const file = event.currentTarget.files?.[0];
              event.currentTarget.value = "";
              if (file !== undefined) {
                void measure.importRipple(stream, file);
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
    gap: var(--gap);
  }
  .roval {
    color: var(--text-dim);
  }
  /* A result-table row has no unit column of its own: its value spans the box and unit columns. */
  .rowval {
    grid-column: 2 / 4;
    white-space: nowrap;
    font-variant-numeric: tabular-nums;
  }
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .bar .full {
    grid-column: 1 / 3;
  }
  .message {
    grid-column: 2 / 4;
    color: #b28600;
    font-size: 0.8em;
    margin: 0;
  }
  .message-act {
    grid-column: 2 / 4;
    justify-self: start;
  }
  p.message {
    color: var(--danger);
  }
  .opt {
    display: flex;
    gap: 0.4rem;
    align-items: center;
  }
  .twarn {
    margin: 0;
    color: var(--text-dim);
    font-size: 0.9em;
  }
  .stopfail {
    display: flex;
    align-items: center;
    gap: 0.2rem;
    white-space: nowrap;
  }
  /* An add button spans the chip grid's columns. */
  .addadj {
    grid-column: 1 / 4;
    margin-top: 0.15rem;
  }
  .lab.ptlab {
    flex-direction: row;
    align-items: center;
    justify-content: space-between;
    gap: 0.3rem;
  }
</style>
