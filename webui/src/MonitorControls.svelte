<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { numberText, errorMessage, parseQuantity } from "./lib/format";
  import { monitorCsv, monitorCsvName, rows, timeline, type MonitorEvent } from "./lib/monitor";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, stream, lines, unit }: { session: DeviceSession; stream: string; lines: number; unit: string } = $props();

  const monitor = $derived(session.monitorStatus);
  const running = $derived(monitor?.state === "running");
  const list = $derived(monitor === null ? [] : rows(monitor.events, monitor.unit));
  const axis = $derived(monitor === null ? null : timeline(monitor));

  let open = $state(false);
  let more = $state(false);
  let threshold = $state<number | null>(null);
  let hysteresis = $state(1);
  let hold = $state(2);
  let message = $state("");
  let selected = $state(0);
  let body = $state<HTMLTableSectionElement>();

  const summary = $derived(monitor === null ? "off" : `${monitor.state} · ${monitor.total}`);

  async function send(action: () => Promise<unknown>): Promise<void> {
    message = "";
    try {
      await action();
    } catch (reason) {
      message = errorMessage(reason);
    }
  }

  function start(): void {
    open = true;
    if (lines === 0 && threshold === null) {
      message = "Threshold: no value";
      return;
    }
    const level = lines > 0 ? {} : { threshold };
    void send(() => session.monitor("start", { stream, ...level, hysteresis_db: hysteresis, hold_s: hold }));
  }

  function commit(input: HTMLInputElement, label: string, of: string, store: (value: number | null) => void): void {
    message = "";
    if (input.value.trim() === "") {
      store(null);
      return;
    }
    const parsed = parseQuantity(input.value, of, of);
    if (!parsed.ok) {
      message = `${label}: ${parsed.reason}`;
      return;
    }
    store(parsed.value);
  }

  const shown = (value: number | null): string => (value === null ? "" : numberText(value));

  function show(id: number, x: number | null): void {
    selected = id;
    if (x !== null && monitor !== null) {
      session.askZoom({ stream: monitor.stream, center: x });
    }
  }

  function mark(id: number): void {
    const event = list.find((row) => row.id === id);
    if (event !== undefined) {
      show(id, event.x);
      body?.querySelector(`[data-event="${id}"]`)?.scrollIntoView({ block: "nearest" });
    }
  }

  async function exportCsv(): Promise<void> {
    const events = await session.monitor<{ events: MonitorEvent[] }>("events");
    const time = new Date().toISOString();
    downloadBlob(new Blob([monitorCsv(events.events, monitor?.unit ?? unit)], { type: "text/csv" }), monitorCsvName(session.deviceName, time));
  }
</script>

<div class="sect" data-testid="monitor">
  <div class="shead">
    <button class="shexpand" aria-expanded={open} onclick={() => (open = !open)}>
      <span class="nm">Monitor</span>
      <span class="st">{summary}</span>
    </button>
    <span class="sp">
      {#if running}
        <button onclick={() => void send(() => session.monitor("stop"))}>Stop</button>
      {:else}
        <button onclick={start}>Start</button>
      {/if}
    </span>
  </div>
  {#if open}
    <div class="sbody">
      <div class="pgrid">
        {#if lines === 0}
          <div class="lab"><label for={`${session.deviceId}-monitor-threshold`}>Threshold</label></div>
          <input class="box" type="text" inputmode="decimal" id={`${session.deviceId}-monitor-threshold`} disabled={running} value={shown(running ? monitor!.threshold : threshold)} onchange={(event) => commit(event.currentTarget, "Threshold", unit, (value) => (threshold = value))} />
          <span class="unitcol">{unit}</span>
        {/if}
        {#if more}
          <div class="lab"><label for={`${session.deviceId}-monitor-hysteresis`}>Hysteresis</label></div>
          <input class="box" type="text" inputmode="decimal" id={`${session.deviceId}-monitor-hysteresis`} disabled={running} value={shown(running ? monitor!.hysteresis_db : hysteresis)} onchange={(event) => commit(event.currentTarget, "Hysteresis", "dB", (value) => (hysteresis = value ?? 1))} />
          <span class="unitcol">dB</span>
          <div class="lab"><label for={`${session.deviceId}-monitor-hold`}>Hold</label></div>
          <input class="box" type="text" inputmode="decimal" id={`${session.deviceId}-monitor-hold`} disabled={running} value={shown(running ? monitor!.hold_s : hold)} onchange={(event) => commit(event.currentTarget, "Hold", "s", (value) => (hold = value ?? 2))} />
          <span class="unitcol">s</span>
        {/if}
      </div>
      <button class="quiet less" aria-expanded={more} onclick={() => (more = !more)}>More</button>
      {#if monitor !== null && axis !== null}
        {#if monitor.problem !== ""}<p class="alert" role="alert">{monitor.problem}</p>{/if}
        <div class="axis" data-testid="monitor-timeline">
          {#each axis.bars as bar (bar.from)}
            <span class={["bar", bar.tone]} style:left="{bar.from * 100}%" style:width="{(bar.to - bar.from) * 100}%"></span>
          {/each}
          {#each axis.marks as one (one.id)}
            <button class={["mark", one.id === selected && "selected"]} style:left="{one.at * 100}%" aria-label={`Event ${one.id}`} onclick={() => mark(one.id)}></button>
          {/each}
        </div>
        <div class="list">
          <table>
            <thead>
              <tr><th scope="col">Time</th><th scope="col">Length</th><th scope="col">Frequency</th><th scope="col">{monitor.unit}</th><th scope="col">dB</th></tr>
            </thead>
            <tbody bind:this={body}>
              {#each list as row (row.id)}
                <tr data-event={row.id} class={[row.id === selected && "selected", row.over && "over"]}>
                  <td><button class="time" onclick={() => show(row.id, row.x)}>{row.time}</button></td>
                  {#if row.note !== ""}
                    <td colspan="4" class="note">{row.note}</td>
                  {:else}
                    <td>{row.duration}</td>
                    <td title={row.frequency}>{row.frequency}</td>
                    <td>{row.level}</td>
                    <td>{row.margin}</td>
                  {/if}
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
        {#if monitor.total > monitor.events.length}<p class="note">{monitor.events.length} of {monitor.total}</p>{/if}
        {#if monitor.dropped > 0}<p class="note">{monitor.dropped} dropped</p>{/if}
        <div class="bar two">
          <button disabled={monitor.total === 0} onclick={() => void send(exportCsv)}>Export CSV</button>
          <button disabled={running} onclick={() => void send(() => session.monitor("clear"))}>Clear</button>
        </div>
      {/if}
    </div>
  {/if}
  {#if message !== ""}<p class="alert" role="alert">{message}</p>{/if}
</div>

<style>
  p {
    margin: 0;
    font-size: var(--t-s);
  }
  .alert {
    color: var(--danger);
  }
  button.less {
    align-self: flex-start;
  }
  .note {
    color: var(--text-dim);
  }
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .axis {
    position: relative;
    height: 18px;
    border-bottom: 1px solid var(--text-dim);
  }
  .axis .bar {
    position: absolute;
    top: 0;
    height: 10px;
    min-width: 1px;
  }
  .bar.pass {
    background: var(--ok);
  }
  .bar.close {
    background: var(--warn);
  }
  .bar.fail {
    background: var(--danger);
  }
  .axis .mark {
    position: absolute;
    bottom: 0;
    width: 7px;
    min-width: 0;
    min-height: 0;
    height: 7px;
    padding: 0;
    border: 0;
    border-radius: 50%;
    transform: translateX(-50%);
    background: var(--text-dim);
  }
  .axis .mark.selected {
    background: currentColor;
  }
  .list {
    max-height: 240px;
    overflow-y: auto;
  }
  /* Fixed columns: digits change and nothing moves. */
  table {
    width: 100%;
    table-layout: fixed;
    border-collapse: collapse;
    font-size: var(--t-s);
    font-variant-numeric: tabular-nums;
  }
  th,
  td {
    padding: 1px 0 1px 2px;
    overflow: hidden;
    white-space: nowrap;
    text-align: right;
  }
  th:first-child,
  td:first-child {
    width: 22%;
    padding-left: 0;
    text-align: left;
  }
  th:nth-child(3) {
    width: 30%;
  }
  th:last-child {
    width: 15%;
  }
  thead th {
    position: sticky;
    top: 0;
    background: var(--panel, Canvas);
  }
  .note[colspan] {
    text-align: left;
  }
  .time {
    min-height: 0;
    padding: 0;
    border: 0;
    background: none;
    font: inherit;
    color: inherit;
    text-decoration: underline;
    cursor: pointer;
  }
  tr.over td {
    font-weight: 700;
  }
  tr.selected {
    background: color-mix(in srgb, currentColor 12%, transparent);
  }
</style>
