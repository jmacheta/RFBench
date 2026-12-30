<script lang="ts">
  import { numberText, formatSI, parseQuantity } from "./lib/format";
  import { frameStep } from "./lib/plot";
  import { measureOfFrame, trace_modes, type TraceSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { applies, dataKind } from "./lib/data_kind";
  import { deviceTraceParameters, inForce, traceStreams } from "./lib/rendered";
  import { isBase, isS, math_signs, memoryDash, memoryName, memoryTime, offTraceSwitches, parseMath, traceName, traceSummary, trace_limit, unmeasured, type StoredMemory, apertureIn } from "./lib/traces";
  import { channelLabel } from "./lib/views";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { Tile } from "./lib/layout";
  import IqControls from "./IqControls.svelte";
  import TimeDomainControls from "./TimeDomainControls.svelte";

  // The time boxes follow the unit of `timeTile`.
  let { session, timeTile = undefined }: { session: DeviceSession; timeTile?: Tile } = $props();

  const measure = $derived(measureOf(session));
  const schema = $derived(session.schema);
  const streams = $derived(traceStreams(schema));
  const stream = $derived(streams.some((candidate) => candidate.id === measure.chosen) ? measure.chosen : (streams[0]?.id ?? ""));
  const settings = $derived(measure.of(stream));
  const traces = $derived(settings.traces);
  const current = $derived(streams.find((candidate) => candidate.id === stream));
  const channels = $derived(current?.channels ?? []);
  const hidden = $derived(measure.hidden[stream] ?? []);
  const memories = $derived(measure.memoriesOf(stream));
  const off = $derived(offTraceSwitches(schema, channels));
  const missing = $derived(unmeasured(schema, channels));
  let openRows = $state<Record<string, boolean>>({});
  let writeError = $state("");

  const rowName = (trace: TraceSetting): string => (isS(trace.source) ? traceName(trace, channels) : `Trace ${trace.id}`);

  function summary(trace: TraceSetting): string {
    const name = current?.channel_labels === undefined || isS(trace.source) ? "" : channelLabel(current, trace.source);
    return [name, traceSummary(trace, traces, channels, schema, session.values, memories)].filter((part) => part !== "").join(" · ");
  }

  async function write(parameter: string, value: unknown): Promise<void> {
    writeError = "";
    try {
      await session.write(parameter, value);
    } catch (reason) {
      writeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  function addTrace(): void {
    const id = measure.addTrace(stream);
    if (id > 0) {
      openRows[`T${id}`] = true;
    }
  }

  function commitNumber(input: HTMLInputElement, label: string, apply: (value: number) => void): void {
    const parsed = parseQuantity(input.value, "");
    writeError = parsed.ok ? "" : `${label} is not a number`;
    if (parsed.ok) {
      apply(parsed.value);
    }
  }

  let reasons = $state<Record<number, string>>({});
  let xUnit = $state("");
  let step = 0; // of the last frame's axis
  $effect(() => {
    reasons = {};
    xUnit = "";
    step = 0;
    if (stream === "") {
      return;
    }
    return session.onFrame(stream, (frame) => {
      reasons = Object.fromEntries((measureOfFrame(frame)?.traces ?? []).flatMap((entry) => (entry.math_reason ? [[entry.id, entry.math_reason]] : [])));
      xUnit = frame.header.x.unit ?? "";
      step = frameStep(frame);
    });
  });
  const kind = $derived(dataKind(schema, current, xUnit));
  const processing = $derived(applies.trace_processing.includes(kind));
  const complex = $derived(applies.complex_processing.includes(kind));
  const modes = $derived(trace_modes.filter((mode) => mode.id !== "blank" && (processing || mode.id === "clear_write" || mode.id === "view")));

  const nameOfMemory = (memory: StoredMemory): string => memoryName(memory.trace, memory.slot, traces, channels, memories);

  /** A trace takes maths only with its own kind. */
  function operands(trace: TraceSetting): { value: string; label: string }[] {
    const alike = traces.filter((other) => isS(other.source) === isS(trace.source));
    return [
      ...alike.filter((other) => other.id !== trace.id).map((other) => ({ value: `T${other.id}`, label: traceName(other, channels) })),
      ...memories.filter((memory) => alike.some((other) => other.id === memory.trace)).map((memory) => ({ value: `T${memory.trace}M${memory.slot}`, label: nameOfMemory(memory) })),
    ].sort((a, b) => Number(b.value.startsWith(`T${trace.id}M`)) - Number(a.value.startsWith(`T${trace.id}M`)));
  }

  const setMath = (trace: TraceSetting, math: string): void => void measure.updateTrace(stream, trace.id, { math });

  // A generator that can also send a fixed carrier says when it does not track.
  const output = $derived(schema?.parameters?.find((parameter) => parameter.tag === "generator.output"));
  const normalised = $derived(measure.normalised(stream));
  const normalisable = $derived(
    output !== undefined && processing && !complex && session.values[output.id] === true && session.values["generator.tracking"] !== false,
  );

  const delayUnit = $derived(settings.delay_aperture_unit ?? "pts");
  const delayValue = $derived(settings.delay_aperture ?? 2);

  function apertureText(): string {
    if (delayUnit !== "hz") {
      return numberText(delayValue);
    }
    const parts = formatSI(delayValue, "Hz");
    return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
  }

  function switchDelayUnit(unit: "pts" | "hz"): void {
    const edge = (side: "start" | "stop"): number => Number(session.values[schema?.parameters?.find((parameter) => parameter.tag === `spectrum.${side}`)?.id ?? ""] ?? 0);
    void measure.update(stream, { delay_aperture: apertureIn(unit, delayValue, step, edge("stop") - edge("start")), delay_aperture_unit: unit });
  }

  function commitDelay(input: HTMLInputElement): void {
    if (delayUnit !== "hz") {
      commitNumber(input, "Delay aperture", (value) => void measure.update(stream, { delay_aperture: value, delay_aperture_unit: "pts" }));
      return;
    }
    const parsed = parseQuantity(input.value, "Hz", formatSI(delayValue, "Hz").unit);
    writeError = parsed.ok ? "" : parsed.reason;
    if (parsed.ok) {
      void measure.update(stream, { delay_aperture: parsed.value, delay_aperture_unit: "hz" });
    }
  }
</script>

{#snippet deviceChoice(parameter: SchemaParameter, id: string, label: string)}
  <div class="lab"><label for={id}>{parameter.label || parameter.id}</label></div>
  <select
    class="box wide"
    {id}
    aria-label={label}
    value={(session.values[parameter.id] as string) ?? ""}
    disabled={parameter.access === "read"}
    onchange={(event) => void write(parameter.id, event.currentTarget.value)}
  >
    {#each parameter.choices ?? [] as choice (choice.id)}
      <option value={choice.id}>{choice.label || choice.id}</option>
    {/each}
  </select>
{/snippet}

{#snippet number(id: string, text: string, label: string, value: number, unit: string, step: string | undefined, disabled: boolean, apply: (value: number) => void)}
  <div class="lab"><label for={id}>{text}</label></div>
  <input
    class="box"
    type="text"
    inputmode="decimal"
    data-step={step}
    {id}
    aria-label={label}
    value={numberText(value)}
    {disabled}
    onchange={(event) => commitNumber(event.currentTarget, text, apply)}
  />
  <span class="unitcol">{unit}</span>
{/snippet}

<div class="traces" role="group" aria-label="Traces">
  <IqControls {session} />
  {#each traces as trace (trace.id)}
    {@const name = rowName(trace)}
    {@const open = openRows[`T${trace.id}`] === true}
    {@const base = isBase(trace, channels)}
    {@const id = `${session.deviceId}-trace-${trace.id}`}
    <div class="sect" data-trace={trace.id} data-kind={base ? "own" : "derived"}>
      <div class="shead">
        <button class="shexpand" aria-expanded={open} onclick={() => (openRows[`T${trace.id}`] = !open)}>
          <span class="dot" style="background: var(--uplot-trace-{trace.id})"></span>
          <span class="nm">{name}</span>
          <span class="st" title={summary(trace)}>{summary(trace)}</span>
        </button>
        <span class="sp">
          <input type="checkbox" class="switch" aria-label={`Show ${name}`} checked={!hidden.includes(trace.id)} onchange={() => measure.toggleTrace(stream, trace.id)} />
          {#if !base}
            <button class="trash" aria-label={`Delete ${name}`} title={`Delete ${name}`} onclick={() => void measure.removeTrace(stream, trace.id)}></button>
          {/if}
        </span>
      </div>
      {#if open}
        {@const own = base ? deviceTraceParameters(schema, trace.source) : {}}
        {@const drawn = (parameter: SchemaParameter | undefined) => (inForce(parameter, session.values, schema?.parameters ?? []) ? parameter : undefined)}
        {@const mode = drawn(own.mode)}
        {@const detector = drawn(own.detector)}
        {@const count = drawn(own.count)}
        {@const full = measure.freeSlot(stream, trace.id) === 0}
        <div class="sbody">
          <div class="pgrid">
            {#if mode !== undefined}
              {@render deviceChoice(mode, `${id}-mode`, `Mode of ${name}`)}
            {/if}
            {#if detector !== undefined}
              {@render deviceChoice(detector, `${id}-det`, `Detector of ${name}`)}
            {/if}
            {#if count !== undefined}
              {@render number(`${id}-count`, count.label || count.id, `Sweep count of ${name}`, (session.values[count.id] as number) ?? 10, "", "1", count.access === "read", (value) => void write(count.id, value))}
            {/if}
            {#if own.enable !== undefined}
              {@const enable = own.enable}
              <div class="lab"><label for={`${id}-enable`}>{enable.label || enable.id}</label></div>
              <input type="checkbox" class="switch" id={`${id}-enable`} aria-label={`Measure ${name}`} checked={session.values[enable.id] === true} onchange={(event) => void write(enable.id, event.currentTarget.checked)} />
              <span class="unitcol"></span>
            {/if}
            {#if !base}
              <div class="lab"><label for={`${id}-source`}>Source</label></div>
              <select class="box wide" id={`${id}-source`} aria-label={`Source of ${name}`} value={trace.source} onchange={(event) => void measure.updateTrace(stream, trace.id, { source: event.currentTarget.value })}>
                {#each channels as channel (channel)}
                  <option value={channel}>{isS(channel) ? channel.toUpperCase() : channelLabel(current, channel)}</option>
                {/each}
              </select>
            {/if}
            {#if mode === undefined}
              <div class="lab"><label for={`${id}-mode`}>Mode</label></div>
              <select
                class="box wide"
                id={`${id}-mode`}
                aria-label={`Mode of ${name}`}
                value={trace.mode}
                onchange={(event) => void measure.updateTrace(stream, trace.id, { mode: event.currentTarget.value as TraceSetting["mode"] })}
              >
                {#each modes as entry (entry.id)}
                  <option value={entry.id}>{entry.label}</option>
                {/each}
              </select>
              {#if trace.mode === "average"}
                {@render number(`${id}-average`, "Average count", `Average count of ${name}`, trace.count ?? 10, "", "1", false, (value) => void measure.updateTrace(stream, trace.id, { count: Math.round(value) }))}
              {/if}
            {/if}
            {#if processing}
              {@const others = operands(trace)}
              {@const math = parseMath(trace.math)}
              <div class="lab"><label for={`${id}-math`}>Math</label></div>
              <span class="math">
                <select
                  class="box"
                  id={`${id}-math`}
                  aria-label={`Math of ${name}`}
                  title={others.length === 0 ? "Needs a memory or another trace" : ""}
                  disabled={others.length === 0 && math === null}
                  value={math?.op ?? ""}
                  onchange={(event) => setMath(trace, event.currentTarget.value === "" ? "" : `${event.currentTarget.value}${math === null ? others[0].value : trace.math?.slice(1)}`)}
                >
                  <option value="">None</option>
                  {#each complex ? ["-", "+", "*", "/"] : ["-", "+"] as op (op)}
                    <option value={op}>{math_signs[op]}</option>
                  {/each}
                </select>
                {#if math !== null}
                  <select class="box" aria-label={`Operand of ${name}`} value={trace.math?.slice(1)} onchange={(event) => setMath(trace, `${math.op}${event.currentTarget.value}`)}>
                    {#each others as other (other.value)}
                      <option value={other.value}>{other.label}</option>
                    {/each}
                  </select>
                {/if}
              </span>
              {@render number(`${id}-offset`, "Offset", `Offset of ${name}`, trace.offset ?? 0, "dB", "1", false, (value) => void measure.updateTrace(stream, trace.id, { offset: value }))}
            {/if}
            {#if complex}
              {@render number(`${id}-smoothing`, "Smoothing", `Smoothing of ${name}`, trace.smoothing ?? 0, "%", undefined, false, (value) => void measure.updateTrace(stream, trace.id, { smoothing: value }))}
            {/if}
          </div>
          {#if (reasons[trace.id] ?? "") !== ""}
            <p class="message">{reasons[trace.id]}</p>
          {/if}
          <div class="bar">
            <button aria-label={`Store ${name} in a memory`} disabled={full} title={full ? "Clear a memory first" : ""} onclick={() => void measure.store(stream, trace.id)}>Store memory</button>
            <label class="load" class:full title={full ? "Clear a memory first" : ""}>
              <span>Load…</span>
              <input
                type="file"
                disabled={full}
                aria-label={`Load a memory of ${name}`}
                onchange={(event) => {
                  const file = event.currentTarget.files?.[0];
                  event.currentTarget.value = "";
                  if (file !== undefined) {
                    void measure.load(stream, trace.id, file);
                  }
                }}
              />
            </label>
          </div>
        </div>
      {/if}
    </div>
    {#each measure.memoriesOf(stream, trace.id) as memory (memory.slot)}
      {@const own = nameOfMemory(memory)}
      <div class="sect memory" data-memory="T{memory.trace}M{memory.slot}">
        <div class="shead">
          <span class="shexpand">
            <svg class="dash" viewBox="0 0 18 2" aria-hidden="true"><line x1="0" y1="1" x2="18" y2="1" stroke="var(--uplot-trace-{trace.id})" stroke-width="2" stroke-dasharray={memoryDash(memory.slot).join()} /></svg>
            <input class="nm" type="text" aria-label={`Name of ${own}`} value={own} onchange={(event) => {
              measure.renameMemory(stream, memory, event.currentTarget.value);
              event.currentTarget.value = memoryName(memory.trace, memory.slot, traces, channels, measure.memoriesOf(stream));
            }} />
            <span class="st">{memoryTime(memory.frame)}</span>
          </span>
          <span class="sp">
            <button class="quiet" aria-label={`Save ${own}`} onclick={() => void measure.save(stream, memory, own)}>Save</button>
            <input type="checkbox" class="switch" aria-label={`Show ${own}`} checked={memory.shown} onchange={(event) => measure.patchMemory(stream, memory, { shown: event.currentTarget.checked })} />
            <button class="trash" aria-label={`Clear ${own}`} title="Clear the memory" onclick={() => void measure.clear(stream, [memory])}></button>
          </span>
        </div>
      </div>
    {/each}
  {/each}
  {#each missing as entry (entry.channel)}
    <div class="sect off" data-unmeasured={entry.channel}>
      <div class="shead">
        <span class="shexpand">
          <span class="dot"></span>
          <span class="nm">{entry.channel.toUpperCase()}</span>
          <span class="st">not measured</span>
        </span>
        <span class="sp">
          <input type="checkbox" class="switch" aria-label={`Measure ${entry.channel.toUpperCase()}`} checked={false} onchange={() => void write(entry.parameter, entry.value)} />
        </span>
      </div>
    </div>
  {/each}
  {#each off as enable (enable.id)}
    <div class="sect off">
      <div class="shead">
        <span class="shexpand">
          <span class="dot"></span>
          <span class="nm">Trace {enable.id.match(/\[(\d+)\]/)?.[1] ?? ""}</span>
          <span class="st">off</span>
        </span>
        <span class="sp">
          <input type="checkbox" class="switch" aria-label={enable.label || enable.id} checked={session.values[enable.id] === true} onchange={(event) => void write(enable.id, event.currentTarget.checked)} />
        </span>
      </div>
    </div>
  {/each}
  <div class="bar">
    {#if normalisable}
      <button title={normalised ? "Show the levels again" : "Connect a through first"} onclick={() => void measure.normalise(stream)}>
        {normalised ? "End normalising" : "Normalise"}
      </button>
    {/if}
    <button aria-label="Add trace" disabled={channels.length === 0 || traces.length >= trace_limit} onclick={addTrace}>+ Add trace</button>
    <button title="Restart averages and holds" onclick={() => void measure.reset(stream)}>Restart traces</button>
  </div>
  {#if complex}
    <div class="pgrid">
      <div class="lab"><label for={`${session.deviceId}-delay`}>Delay aperture</label></div>
      <input class="box" type="text" inputmode="decimal" id={`${session.deviceId}-delay`} aria-label="Delay aperture" value={apertureText()} onchange={(event) => commitDelay(event.currentTarget)} />
      <span class="unitcol">
        <select
          class="aperture"
          aria-label="Delay aperture unit"
          value={delayUnit}
          onchange={(event) => switchDelayUnit(event.currentTarget.value === "hz" ? "hz" : "pts")}
        >
          <option value="pts">pts</option>
          <option value="hz">Hz</option>
        </select>
      </span>
    </div>
    <TimeDomainControls {session} {stream} {channels} {timeTile} />
  {/if}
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
    gap: var(--gap);
  }
  .dot {
    flex: none;
    width: 0.7em;
    height: 0.7em;
    border-radius: 50%;
    align-self: center;
  }
  .off .dot {
    border: 1px solid var(--text-dim);
  }
  .off .nm {
    color: var(--text-dim);
  }
  .dash {
    flex: none;
    width: 1.5em;
    align-self: center;
  }
  .math {
    grid-column: 2 / 4;
    display: flex;
    gap: var(--gap);
  }
  .math select {
    text-align: left;
  }
  .math select:not(:last-child) {
    flex: none;
    width: 3rem;
  }
  input.nm {
    flex: 1 1 0;
    min-width: 0;
    padding: 0 2px;
    border-color: transparent;
    background: none;
  }
  input.nm:hover,
  input.nm:focus {
    border-color: var(--border-control);
  }
  .load.full {
    opacity: 0.5;
    cursor: default;
  }
  .message {
    color: var(--danger);
    margin: 0;
  }
  .load {
    flex: 1;
    display: flex;
    align-items: center;
    justify-content: center;
    min-height: var(--control-h);
    border: var(--border-w) solid var(--border-control);
    border-radius: var(--radius);
    background: var(--surface);
    cursor: pointer;
  }
  .load:hover {
    background: var(--surface-2);
  }
  .load:focus-within {
    outline: 2px solid var(--accent);
  }
  .aperture {
    width: 100%;
    padding: 4px;
    background-image: none;
  }
  .load input {
    position: absolute;
    opacity: 0;
    width: 1px;
  }
</style>
