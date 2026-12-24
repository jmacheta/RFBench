<script lang="ts">
  import { commaNumber, formatSI, parseQuantity } from "./lib/format";
  import {
    offTraceSwitches,
    distanceOfSeconds,
    memorySummary,
    memory_slots,
    secondsOfDistance,
    trace_modes,
    traceSummary,
    type TimeDomainReadout,
    type TimeDomainSetting,
    type TimeGateSetting,
    type TraceSetting,
    type SpectrumSetting,
  } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { applies, dataKind } from "./lib/data_kind";
  import { deviceTraceParameters, inForce, traceStreams } from "./lib/rendered";
  import { channelLabel } from "./lib/views";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { Tile } from "./lib/layout";
  import { shownChannels, timeBoxRule } from "./lib/vna";
  import IqControls from "./IqControls.svelte";

  // The Traces chip of a device card: the device's own traces as sections set up by the schema's trace parameters, "+
  // Add trace" for the server-computed traces up to T6 in total, and the memory sections under them. The stream select
  // is shared with the Measure key. `timeTile` is the device's first Time domain tile: its Distance switch and channel
  // decide the unit and the distance rule the time boxes follow.
  let { session, timeTile = undefined }: { session: DeviceSession; timeTile?: Tile } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const current = $derived(streams.find((candidate) => candidate.id === stream));
  const channels = $derived(current?.channels ?? []);

  /** A section's summary: the name of the channel it shows, where the schema names one, then its settings. */
  function summary(trace: TraceSetting, kind: "dev" | "srv"): string {
    const channel = trace.source || (channels[0] ?? "");
    const name = current?.channel_labels === undefined ? "" : channelLabel(current, channel);
    return [name, traceSummary(trace, kind, schema, session.values)].filter((part) => part !== "").join(" · ");
  }
  const dev = $derived(measure.devTraces(stream));
  const devNumbers = $derived(new Set(dev.map((entry) => entry.number)));
  // The sections: the device's traces first, then the server's, in trace order.
  const sections = $derived.by(() => {
    const out: { trace: TraceSetting; kind: "dev" | "srv" }[] = [];
    for (const entry of dev) {
      const trace = settings.traces.find((candidate) => candidate.id === entry.number);
      if (trace !== undefined) {
        out.push({ trace, kind: "dev" });
      }
    }
    for (const trace of settings.traces) {
      if (trace.mode !== "blank" && !devNumbers.has(trace.id)) {
        out.push({ trace, kind: "srv" });
      }
    }
    return out;
  });
  const offSwitches = $derived(offTraceSwitches(schema, channels));
  // The memory slots, in slot order: every slot is a section, the empty ones reading "empty".
  const memories = $derived(memory_slots);
  // The open sections of this chip; the state lives here, not in the settings.
  let openSects = $state<Record<string, boolean>>({});
  let writeError = $state("");

  /** Writes one device parameter; a refusal is shown in the chip. */
  async function write(parameter: SchemaParameter | undefined, value: unknown): Promise<void> {
    if (parameter === undefined || !session.hasControl) {
      return;
    }
    writeError = "";
    try {
      await session.write(parameter.id, value);
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  /** The math options of a server trace: none, the two trace maths and the memory one. */
  const mathOptions = [
    { value: "", label: "None" },
    { value: "sub", label: "Ta − Tb" },
    { value: "add", label: "Ta + Tb (power)" },
    { value: "mem", label: "Ta − MEM" },
  ];

  /** The math field's option value: none, sub, add or mem. */
  function mathKind(math: string): string {
    if (math === "") {
      return "";
    }
    if (math.startsWith("MEM")) {
      return "mem";
    }
    return math.startsWith("+") ? "add" : "sub";
  }

  /** The math field's value from its option and target. */
  function mathValue(kind: string, target: string): string {
    if (kind === "sub") {
      return target;
    }
    if (kind === "add") {
      return `+${target}`;
    }
    if (kind === "mem") {
      return target;
    }
    return "";
  }

  /** The target of a math field: its trace number or slot name. */
  function mathTarget(math: string): string {
    if (math === "") {
      return "";
    }
    return math.replace(/^\+/, "");
  }

  /** The math reasons of the newest frame's header, by trace number, shown under their Math selects. */
  let reasons = $state<Record<number, string>>({});
  // A stream of complex channels (the VNA's) takes the stream's data / memory math instead of the per-trace math; its
  // reason comes from the same header.
  let complex = $state(false);
  let xUnit = $state("");
  // What the stream delivers decides the trace functions (lib/data_kind.ts); a complex channel passes trace processing.
  const kind = $derived(dataKind(schema, streams.find((candidate) => candidate.id === stream), xUnit));
  const processing = $derived(applies.trace_processing.includes(kind));
  // A spectrum with the generator's output on is a tracking measurement: one press takes the reference, another ends the
  // comparison. A generator that can also send a fixed carrier says when it does not track.
  const output = $derived(schema?.parameters?.find((parameter) => parameter.tag === "generator.output"));
  const normalised = $derived((settings.memory_math ?? "") !== "");
  const normalisable = $derived(
    output !== undefined && processing && !complex && (normalised || (session.values[output.id] === true && session.values["generator.tracking"] !== false)),
  );
  let memoryReason = $state("");
  // The transform's time grid and the time of its highest peak, from the newest frame that computed one: the time
  // boxes' placeholders read the grid's ends and the gate's first tick seeds around the peak.
  let timeGrid = $state<{ lo: number; hi: number; peakTime: number } | null>(null);
  // The stream's frequency step, so the gate's first tick has a valid seed before any frame carried a transform.
  let freqStep = $state(0);
  $effect(() => {
    const current = stream;
    if (current === "") {
      reasons = {};
      complex = false;
      xUnit = "";
      memoryReason = "";
      timeGrid = null;
      freqStep = 0;
      return;
    }
    return session.onFrame(current, (frame) => {
      const header = (frame.header as {
        measure?: {
          traces?: { id: number; math_reason?: string }[];
          memory_math?: { reason: string };
          time_domain?: TimeDomainReadout | null;
        };
      }).measure;
      const next: Record<number, string> = {};
      for (const entry of header?.traces ?? []) {
        if (entry.math_reason !== undefined && entry.math_reason !== "") {
          next[entry.id] = entry.math_reason;
        }
      }
      reasons = next;
      complex = frame.channels.some((channel) => channel.complex);
      xUnit = frame.header.x.unit ?? "";
      memoryReason = header?.memory_math?.reason ?? "";
      const axis = frame.header.x;
      freqStep =
        axis.start !== undefined && axis.stop !== undefined && (axis.count ?? 0) >= 2
          ? (axis.stop - axis.start) / ((axis.count ?? 0) - 1)
          : 0;
      const td = header?.time_domain ?? null;
      const lo = td === null ? undefined : td.time[0];
      const hi = td === null || td.time.length === 0 ? undefined : td.time[td.time.length - 1];
      if (td === null || td.reason !== "" || typeof lo !== "number" || typeof hi !== "number") {
        timeGrid = null;
      } else {
        // The time of the shown channel's response's highest peak, the view's own; the first channel's when the tile
        // shows none of it.
        const values = td.channels[shownTimeChannel] ?? Object.values(td.channels)[0] ?? [];
        let best = -1;
        let peakTime = lo;
        for (const [index, value] of values.entries()) {
          if (typeof value === "number" && Math.abs(value) > best) {
            best = Math.abs(value);
            const at = td.time[index];
            peakTime = typeof at === "number" ? at : lo;
          }
        }
        timeGrid = { lo, hi, peakTime };
      }
    });
  });

  // The Data section's smoothing and group delay aperture.
  const smoothing = $derived(settings.smoothing ?? 0);
  const delayUnit = $derived(settings.delay_aperture_unit ?? "pts");
  const delayValue = $derived(settings.delay_aperture ?? 2);
  // The Data section's summary: the math, then what the VNA settings depart from their defaults.
  const dataState = $derived.by(() => {
    const math = settings.memory_math ?? "";
    const parts = [math === "" ? "no math" : `data / ${math}`];
    if (smoothing > 0) {
      parts.push(`smooth ${smoothing}%`);
    }
    if (delayValue !== 2 || delayUnit !== "pts") {
      parts.push(`delay ${delayValue} ${delayUnit === "hz" ? "Hz" : "pts"}`);
    }
    if (time.mode !== "off") {
      parts.push(timeState);
    }
    return parts.join(" · ");
  });

  /** The aperture box's text: the full SI quantity for an Hz aperture, so re-committing keeps its prefix, the decimal-comma number for points. */
  function apertureText(): string {
    if (delayUnit !== "hz") {
      return commaNumber(delayValue);
    }
    const parts = formatSI(delayValue, "Hz");
    return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
  }

  /** Commits the smoothing box on Enter: a percentage of the span with a decimal comma, the server refusing one outside 0–100. */
  function commitSmoothing(input: HTMLInputElement): void {
    const parsed = parseQuantity(input.value, "%");
    if (!parsed.ok) {
      writeError = "Smoothing is not a number";
      return;
    }
    writeError = "";
    void measure.update(stream, { smoothing: parsed.value });
  }

  // The FFT settings of a spectrum the server computes from IQ; absent fields are the server's defaults.
  const computed = $derived(stream.endsWith(".spectrum") && streams.find((candidate) => candidate.id === stream)?.source !== undefined);
  const fft = $derived(settings.spectrum ?? {});

  /** Sends the stream's spectrum settings with one of them changed. */
  function updateSpectrum(patch: Partial<SpectrumSetting>): void {
    void measure.update(stream, { spectrum: { ...fft, ...patch } });
  }

  /** Commits the spectrum's RBW box: a frequency with an optional SI prefix, empty or 0 for automatic. */
  function commitRbw(input: HTMLInputElement): void {
    if (input.value.trim() === "") {
      writeError = "";
      updateSpectrum({ rbw: 0 });
      return;
    }
    const parsed = parseQuantity(input.value, "Hz", formatSI(fft.rbw ?? 0, "Hz").unit);
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    writeError = "";
    updateSpectrum({ rbw: parsed.value });
  }

  /** Commits the delay aperture box on Enter, in the selected unit; an Hz text may carry an SI prefix. An unparseable one shows as an alert. */
  function commitDelay(input: HTMLInputElement): void {
    if (delayUnit !== "hz") {
      const points = parseQuantity(input.value, "");
      if (!points.ok) {
        writeError = "Delay aperture is not a number";
        return;
      }
      writeError = "";
      void measure.update(stream, { delay_aperture: points.value, delay_aperture_unit: delayUnit });
      return;
    }
    const parsed = parseQuantity(input.value, "Hz", formatSI(delayValue, "Hz").unit);
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    writeError = "";
    void measure.update(stream, { delay_aperture: parsed.value, delay_aperture_unit: "hz" });
  }

  /** Switches the aperture's unit; the value stays until the user edits it. */
  function commitDelayUnit(unit: string): void {
    void measure.update(stream, { delay_aperture: delayValue, delay_aperture_unit: unit === "hz" ? "hz" : "pts" });
  }

  // The Data section's time domain: the stream's transform settings, every field at its default until the user changes
  // it, and sent whole so the server's defaults and the chip's agree.
  const time_defaults: TimeDomainSetting = {
    mode: "off",
    window: "rect",
    kaiser_beta: 6,
    points: 1001,
    velocity_factor: 1,
    dtf_threshold: -30,
  };
  const gate_defaults: TimeGateSetting = { on: false, start: 0, stop: 0, shape: "rect", type: "bandpass" };
  const time = $derived(settings.time_domain ?? time_defaults);
  const gate = $derived(time.gate ?? gate_defaults);
  // The unit the group's four time boxes are typed in and the distance rule that converts it: the device's first Time
  // domain tile's Distance switch and shown channel, the same resolution the view follows. A UI preference only — the
  // server's time domain always takes seconds.
  const shownTimeChannel = $derived(
    shownChannels(timeTile === undefined ? {} : { channel: timeTile.settings.channel }, channels, false, true)[0] ?? "",
  );
  const boxRule = $derived(timeBoxRule(timeTile?.settings.time_distance === true, shownTimeChannel));

  /**
   * One time box's text as seconds: an SI quantity in seconds, or a distance in metres converted with the velocity
   * factor by the shown channel's rule; an empty box reads as unset.
   *
   * @param input the box
   *
   * @return the seconds, undefined for an empty box, or why the text is no quantity
   */
  function parseTimeBox(input: HTMLInputElement, held: number | undefined): { ok: true; value: number | undefined } | { ok: false; reason: string } {
    if (input.value.trim() === "") {
      return { ok: true, value: undefined };
    }
    if (boxRule.unit === "s") {
      const parsed = parseQuantity(input.value, "s", boxUnit(held) || "s");
      return parsed.ok ? { ok: true, value: parsed.value } : { ok: false, reason: parsed.reason };
    }
    const distance = parseQuantity(input.value, "m");
    return distance.ok ? { ok: true, value: secondsOfDistance(distance.value, time.velocity_factor, boxRule.reflection) } : distance;
  }

  /** The Data section's summary of the time domain: its mode, and the gate's interval when it is on. */
  const timeState = $derived.by(() => {
    if (time.mode === "off") {
      return "";
    }
    const parts = [time.mode === "bandpass" ? "band-pass" : `low-pass ${time.mode === "lowpass_step" ? "step" : "impulse"}`];
    if (gate.on) {
      parts.push(`gate ${timeText(gate.start)}–${timeText(gate.stop)}`);
    }
    return parts.join(" · ");
  });

  /** Sends the stream's time domain with one of its own fields changed. */
  function commitTime(patch: Partial<TimeDomainSetting>): void {
    writeError = "";
    void measure.update(stream, { time_domain: { ...time, ...patch } });
  }

  /** Sends the stream's time domain with one gate field changed. */
  function commitGate(patch: Partial<TimeGateSetting>): void {
    commitTime({ gate: { ...gate, ...patch } });
  }

  /** A time value as the Data section's summary shows it: the full SI quantity of the seconds, or the metres of cable. */
  function timeText(value: number): string {
    if (boxRule.unit === "m") {
      return `${commaNumber(distanceOfSeconds(value, time.velocity_factor, boxRule.reflection))} m`;
    }
    const parts = formatSI(value, "s");
    return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
  }

  /** One time box's text: the SI mantissa of the seconds, or the metres of cable — the unit sits in the unit column. */
  function boxText(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    if (boxRule.unit === "m") {
      return commaNumber(distanceOfSeconds(value, time.velocity_factor, boxRule.reflection));
    }
    return formatSI(value, "s").mantissa;
  }

  /** One time box's unit column: the prefixed SI unit of the seconds, or `m` for the metres. */
  function boxUnit(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    return boxRule.unit === "m" ? "m" : formatSI(value, "s").unit;
  }

  /** A time box's placeholder: the transform's grid end it stands for, in the group's unit, once a frame carried one. */
  function placeholderText(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    const unit = boxUnit(value);
    return unit === "" ? boxText(value) : `${boxText(value)} ${unit}`;
  }

  /** Commits the time grid's start or stop box on Enter; an empty box leaves the field unset; the box shows the committed value back. */
  function commitTimeEdge(input: HTMLInputElement, edge: "start" | "stop"): void {
    const parsed = parseTimeBox(input, time[edge] ?? (edge === "start" ? timeGrid?.lo : timeGrid?.hi));
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    if (parsed.value === undefined) {
      input.value = "";
      commitTime(edge === "start" ? { start: undefined } : { stop: undefined });
      return;
    }
    input.value = boxText(parsed.value);
    commitTime(edge === "start" ? { start: parsed.value } : { stop: parsed.value });
  }

  /** Commits a gate edge box on Enter; an empty box reads as 0; the box shows the committed value back. */
  function commitGateEdge(input: HTMLInputElement, edge: "start" | "stop"): void {
    const parsed = parseTimeBox(input, gate[edge]);
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    const value = parsed.value ?? 0;
    input.value = boxText(value);
    commitGate(edge === "start" ? { start: value } : { stop: value });
  }

  /**
   * Turns the gate on or off: a tick on an interval already above its start keeps it, and a tick on an invalid one
   * seeds a valid interval around the transform's highest peak, so the first tick never sends a gate the server
   * refuses.
   *
   * @param checked the box's new state
   */
  function commitGateOn(checked: boolean): void {
    if (!checked) {
      commitGate({ on: false });
      return;
    }
    if (gate.stop > gate.start) {
      commitGate({ on: true });
      return;
    }
    if (timeGrid !== null && timeGrid.hi > timeGrid.lo) {
      const span = timeGrid.hi - timeGrid.lo;
      commitGate({ on: true, start: Math.max(timeGrid.lo, timeGrid.peakTime - span / 10), stop: Math.min(timeGrid.hi, timeGrid.peakTime + span / 10) });
      return;
    }
    if (freqStep > 0) {
      // Before a frame carried the transform, 0…1/(10Δf) is a valid seed for any grid.
      commitGate({ on: true, start: 0, stop: 1 / (10 * freqStep) });
      return;
    }
    commitGate({ on: true });
  }

  /** Commits one plain number box on Enter: a decimal-comma number, then `apply` with it; U+2212 re-commits too. */
  function commitNumber(input: HTMLInputElement, label: string, apply: (value: number) => void): void {
    const parsed = parseQuantity(input.value, "");
    if (!parsed.ok) {
      writeError = `${label} is not a number`;
      return;
    }
    apply(parsed.value);
  }

  /** The four selects of the group: their text is one of the field's choices, so the cast is safe. */
  function commitTimeMode(value: string): void {
    commitTime({ mode: value as TimeDomainSetting["mode"] });
  }

  function commitTimeWindow(value: string): void {
    commitTime({ window: value as TimeDomainSetting["window"] });
  }

  function commitGateShape(value: string): void {
    commitGate({ shape: value as TimeGateSetting["shape"] });
  }

  function commitGateType(value: string): void {
    commitGate({ type: value as TimeGateSetting["type"] });
  }
</script>

<div class="traces" role="group" aria-label="Traces">
  {#if streams.length > 1}
    <label>Stream
      <select value={stream} aria-label="Traces stream" onchange={(event) => measure.pickStream(event.currentTarget.value)}>
        {#each streams as candidate (candidate.id)}
          <option value={candidate.id}>{candidate.label || candidate.id}</option>
        {/each}
      </select>
    </label>
  {/if}
  <div class="bar">
    <button aria-label="Reset" title="Restarts the average and the hold of every trace" onclick={() => void measure.reset(stream)}>Reset</button>
  </div>
  {#if computed}
    <div class="sect" data-trace-spectrum>
      <div class="shead"><span class="nm">Spectrum from IQ</span></div>
      <div class="sbody">
        <div class="pgrid">
        <div class="lab"><label for={`${session.deviceId}-fft-rbw`}>RBW</label></div>
        <input
          class="box"
          type="text"
          inputmode="decimal"
          id={`${session.deviceId}-fft-rbw`}
          aria-label="Spectrum RBW"
          title="Noise bandwidth of one bin; empty: 4096 points over the sample rate"
          placeholder="Auto"
          value={fft.rbw ? `${formatSI(fft.rbw, "Hz").mantissa} ${formatSI(fft.rbw, "Hz").unit}` : ""}
          onchange={(event) => commitRbw(event.currentTarget)}
        />
        <span class="unitcol"></span>
        <div class="lab"><label for={`${session.deviceId}-fft-window`}>Window</label></div>
        <select
          class="box"
          id={`${session.deviceId}-fft-window`}
          aria-label="Spectrum window"
          value={fft.window ?? "blackman_harris"}
          onchange={(event) => updateSpectrum({ window: event.currentTarget.value as SpectrumSetting["window"] })}
        >
          <option value="rectangle">Rectangle</option>
          <option value="hann">Hann</option>
          <option value="blackman_harris">Blackman-Harris</option>
          <option value="flat_top">Flat top</option>
        </select>
        <span class="unitcol"></span>
        <div class="lab"><label for={`${session.deviceId}-fft-detector`}>FFT detector</label></div>
        <select
          class="box"
          id={`${session.deviceId}-fft-detector`}
          aria-label="Spectrum detector"
          value={fft.detector ?? "average"}
          onchange={(event) => updateSpectrum({ detector: event.currentTarget.value as SpectrumSetting["detector"] })}
        >
          <option value="average">Average</option>
          <option value="peak">Peak</option>
        </select>
        <span class="unitcol"></span>
        </div>
      </div>
    </div>
  {/if}
  <IqControls {session} />
  {#if applies.complex_processing.includes(kind)}
    {@const math = settings.memory_math ?? ""}
    {@const open = openSects["data"] === true}
    <div class="sect" data-trace-data>
      <div class="shead">
        <button class="shexpand" aria-expanded={open} onclick={() => (openSects["data"] = !open)}>
          <span class="nm">Data</span>
          <span class="st">{dataState}</span>
        </button>
      </div>
      {#if open}
        <div class="sbody">
          <div class="pgrid">
            <div class="lab"><label for={`${session.deviceId}-data-math`}>Math</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-data-math`}
              aria-label="Trace math"
              value={math}
              onchange={(event) => void measure.update(stream, { memory_math: event.currentTarget.value === "" ? undefined : event.currentTarget.value })}
            >
              <option value="">None</option>
              {#each memories as slot (slot)}
                <option value={slot}>Data / {slot}</option>
              {/each}
            </select>
            <div class="lab"><label for={`${session.deviceId}-data-smoothing`}>Smoothing</label></div>
            <input
              class="box"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-data-smoothing`}
              aria-label="Smoothing"
              title="Moving average over this share of the span; 0 switches it off"
              value={commaNumber(smoothing)}
              onchange={(event) => commitSmoothing(event.currentTarget)}
            />
            <span class="unitcol">%</span>
            <div class="lab"><label for={`${session.deviceId}-data-delay`}>Delay</label></div>
            <input
              class="box"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-data-delay`}
              aria-label="Delay aperture"
              title="The group delay aperture: points either side, or a frequency span"
              value={apertureText()}
              onchange={(event) => commitDelay(event.currentTarget)}
            />
            <span class="unitcol">
              <select
                aria-label="Delay aperture unit"
                value={delayUnit}
                onchange={(event) => commitDelayUnit(event.currentTarget.value)}
              >
                <option value="pts">pts</option>
                <option value="hz">Hz</option>
              </select>
            </span>
            <div class="lab"><label for={`${session.deviceId}-data-time-mode`}>Mode</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-data-time-mode`}
              aria-label="Time domain mode"
              title="The VNA time domain transform of the stream's complex channels"
              value={time.mode}
              onchange={(event) => commitTimeMode(event.currentTarget.value)}
            >
              <option value="off">Off</option>
              <option value="lowpass_impulse">Low-pass impulse</option>
              <option value="lowpass_step">Low-pass step</option>
              <option value="bandpass">Band-pass</option>
            </select>
            {#if time.mode !== "off"}
              <div class="lab"><label for={`${session.deviceId}-data-time-window`}>Window</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-data-time-window`}
                aria-label="Time domain window"
                value={time.window}
                onchange={(event) => commitTimeWindow(event.currentTarget.value)}
              >
                <option value="rect">Rect</option>
                <option value="hamming">Hamming</option>
                <option value="hann">Hann</option>
                <option value="kaiser">Kaiser</option>
              </select>
              {#if time.window === "kaiser"}
                <div class="lab"><label for={`${session.deviceId}-data-time-beta`}>Kaiser β</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-data-time-beta`}
                  aria-label="Kaiser beta"
                  value={commaNumber(time.kaiser_beta)}
                  onchange={(event) => commitNumber(event.currentTarget, "Kaiser β", (value) => commitTime({ kaiser_beta: value }))}
                />
                <span class="unitcol"></span>
              {/if}
              <div class="lab"><label for={`${session.deviceId}-data-time-start`}>Time start</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-data-time-start`}
                aria-label="Time domain start"
                title="The time grid's low edge; empty reads as 0"
                placeholder={placeholderText(timeGrid?.lo)}
                value={boxText(time.start)}
                onchange={(event) => commitTimeEdge(event.currentTarget, "start")}
              />
              <span class="unitcol">{boxUnit(time.start)}</span>
              <div class="lab"><label for={`${session.deviceId}-data-time-stop`}>Time stop</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-data-time-stop`}
                aria-label="Time domain stop"
                title="The time grid's high edge; empty reads as the alias-free range"
                placeholder={placeholderText(timeGrid?.hi)}
                value={boxText(time.stop)}
                onchange={(event) => commitTimeEdge(event.currentTarget, "stop")}
              />
              <span class="unitcol">{boxUnit(time.stop)}</span>
              <div class="lab"><label for={`${session.deviceId}-data-time-points`}>Points</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-data-time-points`}
                aria-label="Time domain points"
                title="The time grid's point count, 2–10001"
                value={commaNumber(time.points)}
                onchange={(event) => commitNumber(event.currentTarget, "Points", (value) => commitTime({ points: value }))}
              />
              <span class="unitcol"></span>
              <div class="lab"><label for={`${session.deviceId}-data-time-vf`}>Velocity factor</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-data-time-vf`}
                aria-label="Velocity factor"
                title="The cable's velocity factor, above 0 and at most 1, for the distance"
                value={commaNumber(time.velocity_factor)}
                onchange={(event) => commitNumber(event.currentTarget, "Velocity factor", (value) => commitTime({ velocity_factor: value }))}
              />
              <span class="unitcol"></span>
              <div class="lab"><label for={`${session.deviceId}-data-time-dtf`}>DTF threshold</label></div>
              <input
                class="box"
                type="text"
                inputmode="decimal"
                id={`${session.deviceId}-data-time-dtf`}
                aria-label="Distance to fault threshold"
                title="A band-pass peak above this level, dB re full reflection, is listed as a fault"
                value={commaNumber(time.dtf_threshold)}
                onchange={(event) => commitNumber(event.currentTarget, "DTF threshold", (value) => commitTime({ dtf_threshold: value }))}
              />
              <span class="unitcol">dB</span>
              <div class="lab"><label for={`${session.deviceId}-data-time-gate`}>Gate</label></div>
              <input
                class="box"
                type="checkbox"
                id={`${session.deviceId}-data-time-gate`}
                aria-label="Time gate"
                checked={gate.on}
                onchange={(event) => commitGateOn(event.currentTarget.checked)}
              />
              <span class="unitcol"></span>
              {#if gate.on}
                <div class="lab"><label for={`${session.deviceId}-data-gate-start`}>Gate start</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-data-gate-start`}
                  aria-label="Time gate start"
                  value={boxText(gate.start)}
                  onchange={(event) => commitGateEdge(event.currentTarget, "start")}
                />
                <span class="unitcol">{boxUnit(gate.start)}</span>
                <div class="lab"><label for={`${session.deviceId}-data-gate-stop`}>Gate stop</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-data-gate-stop`}
                  aria-label="Time gate stop"
                  value={boxText(gate.stop)}
                  onchange={(event) => commitGateEdge(event.currentTarget, "stop")}
                />
                <span class="unitcol">{boxUnit(gate.stop)}</span>
                <div class="lab"><label for={`${session.deviceId}-data-gate-shape`}>Gate shape</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-data-gate-shape`}
                  aria-label="Time gate shape"
                  value={gate.shape}
                  onchange={(event) => commitGateShape(event.currentTarget.value)}
                >
                  <option value="rect">Rect</option>
                  <option value="normal">Normal</option>
                  <option value="wide">Wide</option>
                </select>
                <div class="lab"><label for={`${session.deviceId}-data-gate-type`}>Gate type</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-data-gate-type`}
                  aria-label="Time gate type"
                  value={gate.type}
                  onchange={(event) => commitGateType(event.currentTarget.value)}
                >
                  <option value="bandpass">Band-pass</option>
                  <option value="notch">Notch</option>
                </select>
              {/if}
            {/if}
          </div>
          {#if memoryReason !== ""}
            <p class="message">{memoryReason}</p>
          {/if}
          <div class="bar">
            <button aria-label="Store the data into a memory" title="Store the stream's data into a memory slot" onclick={() => void measure.storeFrom(stream, 1)}>→ MEM</button>
          </div>
        </div>
      {/if}
    </div>
  {/if}
  {#each sections as section (`${section.kind}-${section.trace.id}`)}
    {@const trace = section.trace}
    {@const open = openSects[`T${trace.id}`] === true}
    <div class="sect" data-trace={trace.id} data-kind={section.kind}>
      <div class="shead">
        <button class="shexpand" aria-expanded={open} onclick={() => (openSects[`T${trace.id}`] = !open)}>
          <span class="dot" style="background: var(--uplot-trace-{trace.id})"></span>
          <span class="nm">T{trace.id}</span>
          <span class="badge">{section.kind}</span>
          <span class="st">{summary(trace, section.kind)}</span>
        </button>
        <span class="sp">
          <input
            type="checkbox"
            class="switch"
            aria-label={`Show trace ${trace.id}`}
            checked={!(measure.hidden[stream] ?? []).includes(trace.id)}
            onchange={() => measure.toggleTrace(stream, trace.id)}
          />
          {#if section.kind === "srv"}
            <button class="trash" aria-label={`Delete trace ${trace.id}`} title="Delete the server trace" onclick={() => measure.removeServerTrace(stream, trace.id)}>🗑</button>
          {/if}
        </span>
      </div>
      {#if open}
        <div class="sbody">
          <div class="pgrid">
            {#if section.kind === "dev"}
              {@const own = deviceTraceParameters(schema, trace.source ?? "")}
              {@const mode = inForce(own.mode, session.values, schema?.parameters ?? []) ? own.mode : undefined}
              {#if mode !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-mode`}>{mode.label || mode.id}</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-mode`}
                  aria-label={mode.label || mode.id}
                  value={(session.values[mode.id] as string) ?? ""}
                  disabled={!session.hasControl || mode.access === "read"}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => void write(mode, event.currentTarget.value)}
                >
                  {#each mode.choices ?? [] as choice (choice.id)}
                    <option value={choice.id}>{choice.label || choice.id}</option>
                  {/each}
                </select>
              {/if}
              {@const detector = inForce(own.detector, session.values, schema?.parameters ?? []) ? own.detector : undefined}
              {#if detector !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-det`}>{detector.label || detector.id}</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-det`}
                  aria-label={`Detector of trace ${trace.id}`}
                  value={(session.values[detector.id] as string) ?? ""}
                  disabled={!session.hasControl || detector.access === "read"}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => void write(detector, event.currentTarget.value)}
                >
                  {#each detector.choices ?? [] as choice (choice.id)}
                    <option value={choice.id}>{choice.label || choice.id}</option>
                  {/each}
                </select>
              {/if}
              {@const count = inForce(own.count, session.values, schema?.parameters ?? []) ? own.count : undefined}
              {#if count !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-count`}>{count.label || count.id}</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-trace-${trace.id}-count`}
                  aria-label={`Sweep count of trace ${trace.id}`}
                  value={String((session.values[count.id] as number) ?? 10)}
                  disabled={!session.hasControl || count.access === "read"}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => commitNumber(event.currentTarget, "Sweep count", (value) => void write(count, value))}
                />
                <span class="unitcol"></span>
              {/if}
              {@const enable = own.enable}
              {#if enable !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-enable`}>{enable.label || enable.id}</label></div>
                <input
                  type="checkbox"
                  class="switch"
                  id={`${session.deviceId}-trace-${trace.id}-enable`}
                  aria-label={enable.label || enable.id}
                  checked={session.values[enable.id] === true}
                  disabled={!session.hasControl}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => void write(enable, event.currentTarget.checked)}
                />
                <span class="unitcol"></span>
              {/if}
            {:else}
              <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-mode`}>Trace mode</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-trace-${trace.id}-mode`}
                aria-label={`Mode of trace ${trace.id}`}
                value={trace.mode}
                onchange={(event) => void measure.updateTrace(stream, trace.id, { mode: event.currentTarget.value as TraceSetting["mode"] })}
              >
                {#each trace_modes.filter((mode) => mode.id !== "blank" && (processing || mode.id === "clear_write" || mode.id === "view")) as mode (mode.id)}
                  <option value={mode.id}>{mode.label}</option>
                {/each}
              </select>
              {#if trace.mode === "average"}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-count`}>Average count</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-trace-${trace.id}-count`}
                  aria-label={`Average count of trace ${trace.id}`}
                  value={String(trace.count ?? 10)}
                  onchange={(event) => commitNumber(event.currentTarget, "Average count", (value) => void measure.updateTrace(stream, trace.id, { count: Math.round(value) }))}
                />
                <span class="unitcol"></span>
              {/if}
              <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-source`}>Source</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-trace-${trace.id}-source`}
                aria-label={`Source of trace ${trace.id}`}
                value={trace.source || (channels[0] ?? "")}
                onchange={(event) => void measure.updateTrace(stream, trace.id, { source: event.currentTarget.value })}
              >
                {#each channels as channel (channel)}
                  <option value={channel}>{channelLabel(current, channel)}</option>
                {/each}
              </select>
              {#if processing}
              <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-math`}>Math</label></div>
              <select
                class="box wide"
                id={`${session.deviceId}-trace-${trace.id}-math`}
                aria-label={`Math of trace ${trace.id}`}
                value={mathKind(trace.math ?? "")}
                onchange={(event) => {
                  const kind = event.currentTarget.value;
                  const target = kind === "mem" ? "MEM1" : kind === "" ? "" : `T${trace.id === 1 ? 2 : 1}`;
                  void measure.updateTrace(stream, trace.id, { math: mathValue(kind, target) });
                }}
              >
                {#each mathOptions as option (option.value)}
                  <option value={option.value}>{option.label}</option>
                {/each}
              </select>
              {#if mathKind(trace.math ?? "") === "sub" || mathKind(trace.math ?? "") === "add"}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-target`}>Target</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-target`}
                  aria-label={`Math target of trace ${trace.id}`}
                  value={mathTarget(trace.math ?? "")}
                  onchange={(event) => void measure.updateTrace(stream, trace.id, { math: mathValue(mathKind(trace.math ?? ""), event.currentTarget.value) })}
                >
                  {#each [1, 2, 3, 4, 5, 6] as id (`T${id}`)}
                    {#if id !== trace.id}
                      <option value={`T${id}`}>T{id}</option>
                    {/if}
                  {/each}
                </select>
              {:else if mathKind(trace.math ?? "") === "mem"}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-slot`}>Memory</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-slot`}
                  aria-label={`Memory slot of trace ${trace.id}`}
                  value={mathTarget(trace.math ?? "")}
                  onchange={(event) => void measure.updateTrace(stream, trace.id, { math: mathValue("mem", event.currentTarget.value) })}
                >
                  {#each memory_slots as slot (slot)}
                    <option value={slot}>{slot}</option>
                  {/each}
                </select>
              {/if}
              {/if}
            {/if}
          </div>
          {#if (reasons[trace.id] ?? "") !== ""}
            <p class="message">{reasons[trace.id]}</p>
          {/if}
          <div class="bar">
            <button aria-label={`Store trace ${trace.id} into a memory`} title="Store this trace into a memory slot" onclick={() => void measure.storeFrom(stream, trace.id)}>→ MEM</button>
          </div>
        </div>
      {/if}
    </div>
  {/each}
  {#if offSwitches.length > 0}
    <div class="pgrid">
      {#each offSwitches as enable (enable.id)}
        <div class="lab"><label for={`${session.deviceId}-off-${enable.id}`}>{enable.label || enable.id}</label></div>
        <input
          type="checkbox"
          class="switch"
          id={`${session.deviceId}-off-${enable.id}`}
          aria-label={enable.label || enable.id}
          checked={session.values[enable.id] === true}
          disabled={!session.hasControl}
          title={session.hasControl ? undefined : "Take control to write the device"}
          onchange={(event) => void write(enable, event.currentTarget.checked)}
        />
        <span class="unitcol"></span>
      {/each}
    </div>
  {/if}
  <div class="bar">
    {#if normalisable}
      <button title={normalised ? "Show the levels again" : "Store trace 1 as the reference (connect a through first) and show the gain against it in dB"} onclick={() => void measure.normalise(stream)}>
        {normalised ? "End normalising" : "Normalise"}
      </button>
    {/if}
    <button aria-label="Add trace" title="Adds a trace computed in the server (layer 2), up to T6 in total" disabled={sections.length >= 6} onclick={() => measure.addServerTrace(stream)}>
      + Add trace
    </button>
  </div>
  <!-- A real stream has no Data section: why its memory math does not apply shows here. -->
  {#if !complex && memoryReason !== ""}
    <p class="message">{memoryReason}</p>
  {/if}
  {#each memories as slot (slot)}
    {@const open = openSects[slot] === true}
    <div class="sect" data-memory={slot}>
      <div class="shead">
        <button class="shexpand" aria-expanded={open} onclick={() => (openSects[slot] = !open)}>
          <span class="nm">{slot}</span>
          <span class="st">{memorySummary(slot, measure.fileOf(stream, slot))}</span>
        </button>
        <span class="sp">
          <input
            type="checkbox"
            class="switch"
            aria-label={`Show ${slot}`}
            checked={measure.shownSlots(stream).includes(slot)}
            onchange={() => measure.toggleShow(stream, slot)}
          />
          <button class="trash" aria-label={`Clear ${slot}`} title="Delete the memory" onclick={() => void measure.clear(stream, slot)}>🗑</button>
        </span>
      </div>
      {#if open}
        <div class="sbody">
          <div class="bar">
            <button aria-label={`Save ${slot}`} onclick={() => void measure.save(stream, slot)}>Save</button>
            <label class="load">
              Load
              <input
                type="file"
                aria-label={`Load ${slot}`}
                onchange={(event) => {
                  const file = event.currentTarget.files?.[0];
                  event.currentTarget.value = "";
                  if (file !== undefined) {
                    void measure.load(stream, slot, file);
                  }
                }}
              />
            </label>
          </div>
        </div>
      {/if}
    </div>
  {/each}
  {#if measure.error !== null}
    <p role="alert">{measure.error}</p>
  {/if}
  {#if writeError !== ""}
    <p role="alert">{writeError}</p>
  {/if}
</div>

<style>
  .traces {
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
    font-size: 0.85em;
  }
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
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
  }
  .nm {
    font-weight: 600;
    white-space: nowrap;
  }
  .badge {
    font-size: 0.75em;
    padding: 0 0.35em;
    border-radius: var(--radius);
    background: var(--surface);
    color: var(--text-dim);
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
  .trash {
    padding: 0 0.3rem;
    font-size: 0.9em;
  }
  .sbody {
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
    padding: 0.3rem 0.4rem;
  }
  .pgrid {
    display: grid;
    /* the label column takes what the 7rem value and the narrow unit column leave, so the longest labels fit */
    grid-template-columns: minmax(5rem, 1fr) 7rem 2.4rem;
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
  .unitcol {
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .switch {
    justify-self: start;
    margin: 0;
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
  .message {
    color: #d13c1e;
    margin: 0;
  }
</style>