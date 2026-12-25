<script lang="ts">
  import { numberText, formatSI, parseQuantity } from "./lib/format";
  import { measureOfFrame, trace_modes, type TraceSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { applies, dataKind } from "./lib/data_kind";
  import { deviceTraceParameters, inForce, traceStreams } from "./lib/rendered";
  import { isBase, isS, mathLabel, memoryTime, nameOf, offTraceSwitches, traceName, traceSummary, trace_limit, unmeasured } from "./lib/traces";
  import { channelLabel } from "./lib/views";
  import type { SchemaParameter } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { Tile } from "./lib/layout";
  import IqControls from "./IqControls.svelte";
  import TimeDomainControls from "./TimeDomainControls.svelte";

  // One row per line on the plots. `timeTile` is the device's Time domain tile, whose unit the time boxes follow.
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
  const off = $derived(offTraceSwitches(schema, channels));
  const missing = $derived(unmeasured(schema, channels));
  let openRows = $state<Record<string, boolean>>({});
  let writeError = $state("");

  /** A row's name: "Trace 1", or the S-parameter. */
  const rowName = (trace: TraceSetting): string => (isS(trace.source) ? traceName(trace, channels) : `Trace ${trace.id}`);

  function summary(trace: TraceSetting): string {
    const name = current?.channel_labels === undefined || isS(trace.source) ? "" : channelLabel(current, trace.source);
    return [name, traceSummary(trace, traces, channels, schema, session.values)].filter((part) => part !== "").join(" · ");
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

  // From the newest frame: why a trace's math does not apply, and what the stream delivers.
  let reasons = $state<Record<number, string>>({});
  let xUnit = $state("");
  $effect(() => {
    reasons = {};
    xUnit = "";
    if (stream === "") {
      return;
    }
    return session.onFrame(stream, (frame) => {
      reasons = Object.fromEntries((measureOfFrame(frame)?.traces ?? []).flatMap((entry) => (entry.math_reason ? [[entry.id, entry.math_reason]] : [])));
      xUnit = frame.header.x.unit ?? "";
    });
  });
  const kind = $derived(dataKind(schema, current, xUnit));
  const processing = $derived(applies.trace_processing.includes(kind));
  const complex = $derived(applies.complex_processing.includes(kind));
  const modes = $derived(trace_modes.filter((mode) => mode.id !== "blank" && (processing || mode.id === "clear_write" || mode.id === "view")));

  /** The maths a trace can take: its memory, and the other traces of the same kind. */
  function maths(trace: TraceSetting): string[] {
    const others = traces.filter((other) => other.id !== trace.id && isS(other.source) === isS(trace.source));
    const list = ["", "MEM", ...others.map((other) => `T${other.id}`), ...others.map((other) => `+T${other.id}`)];
    const held = trace.math ?? "";
    return list.includes(held) ? list : [...list, held];
  }

  // With the generator's output on, a spectrum is a tracking measurement; a generator that can also send a fixed carrier
  // says when it does not track.
  const output = $derived(schema?.parameters?.find((parameter) => parameter.tag === "generator.output"));
  const normalised = $derived(traces.find((trace) => trace.id === 1)?.math === "MEM");
  const normalisable = $derived(
    output !== undefined && processing && !complex && (normalised || (session.values[output.id] === true && session.values["generator.tracking"] !== false)),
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
    {@const memory = measure.fileOf(stream, trace.id)}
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
              <div class="lab"><label for={`${id}-math`}>Math</label></div>
              <select class="box wide" id={`${id}-math`} aria-label={`Math of ${name}`} value={trace.math ?? ""} onchange={(event) => void measure.updateTrace(stream, trace.id, { math: event.currentTarget.value })}>
                {#each maths(trace) as math (math)}
                  <option value={math}>{mathLabel(math, complex, (other) => nameOf(other, traces, channels))}</option>
                {/each}
              </select>
            {/if}
            {#if complex}
              {@render number(`${id}-smoothing`, "Smoothing", `Smoothing of ${name}`, trace.smoothing ?? 0, "%", undefined, false, (value) => void measure.updateTrace(stream, trace.id, { smoothing: value }))}
            {/if}
          </div>
          {#if (reasons[trace.id] ?? "") !== ""}
            <p class="message">{reasons[trace.id]}</p>
          {/if}
          <div class="bar">
            <button aria-label={`Store ${name} in its memory`} onclick={() => void measure.store(stream, trace.id)}>Store memory</button>
            <label class="load">
              <span>Load…</span>
              <input
                type="file"
                aria-label={`Load the memory of ${name}`}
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
    {#if memory !== undefined}
      <div class="sect memory" data-memory={trace.id}>
        <div class="shead">
          <span class="shexpand">
            <span class="dash" style="border-color: var(--uplot-trace-{trace.id})"></span>
            <span class="nm">{name} mem</span>
            <span class="st">{memoryTime(memory)}</span>
          </span>
          <span class="sp">
            <button class="quiet" aria-label={`Save the memory of ${name}`} onclick={() => void measure.save(stream, trace.id, `${name} mem`)}>Save</button>
            <input type="checkbox" class="switch" aria-label={`Show the memory of ${name}`} checked={measure.shownMemories(stream).includes(trace.id)} onchange={() => measure.toggleShow(stream, trace.id)} />
            <button class="trash" aria-label={`Clear the memory of ${name}`} title="Clear the memory" onclick={() => void measure.clear(stream, trace.id)}></button>
          </span>
        </div>
      </div>
    {/if}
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
          onchange={(event) => void measure.update(stream, { delay_aperture: delayValue, delay_aperture_unit: event.currentTarget.value === "hz" ? "hz" : "pts" })}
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
    width: 0.7em;
    align-self: center;
    border-top: 2px dashed;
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
