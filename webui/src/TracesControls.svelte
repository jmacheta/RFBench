<script lang="ts">
  import { commaNumber, formatSI, parseQuantity } from "./lib/format";
  import {
    detectorParameter,
    memorySummary,
    memory_slots,
    trace_modes,
    traceSummary,
    type TraceSetting,
  } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The Traces chip of a device card (doc/webui.md#layer-2): the device's own traces as sections set up by the
  // schema's trace parameters, "+ Add trace" for the server-computed traces up to T6 in total, and the memory
  // sections under them. The stream select is shared with the Measure key.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const channels = $derived(streams.find((candidate) => candidate.id === stream)?.channels ?? []);
  const dev = $derived(measure.devTraces(stream));
  const devNumbers = $derived(new Set(dev.map((entry) => entry.number)));
  // The sections: the device's traces first, then the server's, in trace order (doc/webui.md#layer-2).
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
  // The memory slots, in slot order: every slot is a section, the empty ones reading "empty" (doc/webui.md#layer-2).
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
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, value]] });
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  /** The math options of a server trace: none, the two trace maths and the memory one (doc/webui.md#layer-2). */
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
  let memoryReason = $state("");
  $effect(() => {
    const current = stream;
    if (current === "") {
      reasons = {};
      complex = false;
      memoryReason = "";
      return;
    }
    return session.onFrame(current, (frame) => {
      const header = (frame.header as { measure?: { traces?: { id: number; math_reason?: string }[]; memory_math?: { reason: string } } }).measure;
      const next: Record<number, string> = {};
      for (const entry of header?.traces ?? []) {
        if (entry.math_reason !== undefined && entry.math_reason !== "") {
          next[entry.id] = entry.math_reason;
        }
      }
      reasons = next;
      complex = frame.channels.some((channel) => channel.complex);
      memoryReason = header?.memory_math?.reason ?? "";
    });
  });

  // The Data section's smoothing and group delay aperture (doc/measurement.md#smoothing, #group-delay).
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
    const value = Number(input.value.replaceAll(",", "."));
    if (!Number.isFinite(value)) {
      writeError = "Smoothing is not a number";
      return;
    }
    writeError = "";
    void measure.update(stream, { smoothing: value });
  }

  /** Commits the delay aperture box on Enter, in the selected unit; an Hz text may carry an SI prefix. An unparseable one shows as an alert. */
  function commitDelay(input: HTMLInputElement): void {
    if (delayUnit !== "hz") {
      const value = Number(input.value.replaceAll(",", "."));
      if (!Number.isFinite(value)) {
        writeError = "Delay aperture is not a number";
        return;
      }
      writeError = "";
      void measure.update(stream, { delay_aperture: value, delay_aperture_unit: delayUnit });
      return;
    }
    const parsed = parseQuantity(input.value, "Hz");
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
  {#if complex}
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
              onkeydown={(event) => {
                if (event.key === "Enter") {
                  commitSmoothing(event.currentTarget);
                }
              }}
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
              onkeydown={(event) => {
                if (event.key === "Enter") {
                  commitDelay(event.currentTarget);
                }
              }}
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
          <span class="st">{traceSummary(trace, section.kind, schema, session.values)}</span>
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
              {@const mode = (schema?.parameters ?? []).find((parameter) => parameter.id === `trace[${trace.id}].mode`)}
              {#if mode !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-mode`}>{mode.label || mode.id}</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-mode`}
                  aria-label={mode.label || mode.id}
                  value={(session.values[mode.id] as string) ?? ""}
                  disabled={!session.hasControl}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => void write(mode, event.currentTarget.value)}
                >
                  {#each mode.choices ?? [] as choice (choice.id)}
                    <option value={choice.id}>{choice.label || choice.id}</option>
                  {/each}
                </select>
                <span class="unitcol"></span>
              {/if}
              {@const detector = detectorParameter(schema, trace.source || (channels[0] ?? ""))}
              {#if detector !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-det`}>{detector.label || detector.id}</label></div>
                <select
                  class="box wide"
                  id={`${session.deviceId}-trace-${trace.id}-det`}
                  aria-label={`Detector of trace ${trace.id}`}
                  value={(session.values[detector.id] as string) ?? ""}
                  disabled={!session.hasControl}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onchange={(event) => void write(detector, event.currentTarget.value)}
                >
                  {#each detector.choices ?? [] as choice (choice.id)}
                    <option value={choice.id}>{choice.label || choice.id}</option>
                  {/each}
                </select>
                <span class="unitcol"></span>
              {/if}
              {@const count = (schema?.parameters ?? []).find((parameter) => parameter.id === `trace[${trace.id}].average_count`)}
              {#if count !== undefined}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-count`}>{count.label || count.id}</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-trace-${trace.id}-count`}
                  aria-label={`Sweep count of trace ${trace.id}`}
                  value={String((session.values[count.id] as number) ?? 10)}
                  disabled={!session.hasControl}
                  title={session.hasControl ? undefined : "Take control to write the device"}
                  onkeydown={(event) => {
                    if (event.key === "Enter") {
                      void write(count, Number(event.currentTarget.value));
                    }
                  }}
                />
                <span class="unitcol"></span>
              {/if}
              {@const enable = (schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.trace_enabled" && parameter.id === `${trace.source}.enabled`)}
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
                {#each trace_modes.filter((mode) => mode.id !== "blank") as mode (mode.id)}
                  <option value={mode.id}>{mode.label}</option>
                {/each}
              </select>
              <span class="unitcol"></span>
              {#if trace.mode === "average"}
                <div class="lab"><label for={`${session.deviceId}-trace-${trace.id}-count`}>Average count</label></div>
                <input
                  class="box"
                  type="text"
                  inputmode="decimal"
                  id={`${session.deviceId}-trace-${trace.id}-count`}
                  aria-label={`Average count of trace ${trace.id}`}
                  value={String(trace.count ?? 10)}
                  onkeydown={(event) => {
                    if (event.key === "Enter") {
                      void measure.updateTrace(stream, trace.id, { count: Math.round(Number(event.currentTarget.value)) });
                    }
                  }}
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
                  <option value={channel}>{channel}</option>
                {/each}
              </select>
              <span class="unitcol"></span>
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
              <span class="unitcol"></span>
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
                <span class="unitcol"></span>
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
                <span class="unitcol"></span>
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
  <div class="bar">
    <button aria-label="Add trace" title="Adds a trace computed in the server (layer 2), up to T6 in total" disabled={sections.length >= 6} onclick={() => measure.addServerTrace(stream)}>
      + Add trace
    </button>
  </div>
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