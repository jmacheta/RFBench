<script lang="ts">
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { measureOf } from "./lib/measure.svelte";
  import { nextRippleId, rippleSummary, windowEdges } from "./lib/limits";
  import { measureOfFrame, s_formats, sFormatUnit, type RippleTableSetting, type SFormat } from "./lib/measure";
  import { traceStreams } from "./lib/rendered";
  import { nameOf, traceName } from "./lib/traces";
  import { applies, type DataKind } from "./lib/data_kind";
  import FileButton from "./FileButton.svelte";
  import QuantityField from "./QuantityField.svelte";

  let { session, stream, frame, kind }: { session: DeviceSession; stream: string; frame: DecodedFrame | null; kind: DataKind } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  const channels = $derived(traceStreams(session.schema).find((candidate) => candidate.id === stream)?.channels ?? []);
  const header = $derived(frame === null ? null : measureOfFrame(frame));
  // The edge unit until a frame arrives.
  const pointUnit = $derived(frame?.header.x.unit ?? session.schema?.parameters?.find((parameter) => parameter.tag === "spectrum.start")?.unit ?? "Hz");
  const edges = (): [number, number] => windowEdges(session.schema, session.values, frame);
  const rippleTables = $derived(settings.ripple ?? []);
  let openRipple = $state(false);
  let openSects = $state<Record<string, boolean>>({});

  function rippleUnit(table: RippleTableSetting): string {
    return header?.ripple?.tables.find((candidate) => candidate.id === table.id)?.unit ?? sFormatUnit(table.format ?? "logmag");
  }

  function patchTable(id: string, patch: Partial<RippleTableSetting>): void {
    void measure.update(stream, { ripple: rippleTables.map((table) => (table.id === id ? { ...table, ...patch } : table)) });
  }

  function addTable(): void {
    const id = nextRippleId(rippleTables);
    const [from, to] = edges();
    void measure.update(stream, { ripple: [...rippleTables, { id, trace_no: 1, bands: [{ f1: from, f2: to, max: 0 }] }] });
    openSects[id] = true;
  }

  function removeTable(id: string): void {
    void measure.update(stream, { ripple: rippleTables.filter((table) => table.id !== id) });
  }

  /** A table whose last band reaches the window's end starts over at its start. */
  function addBand(table: RippleTableSetting): void {
    const [from, to] = edges();
    if (to <= from) {
      return;
    }
    const last = table.bands[table.bands.length - 1];
    const full = last === undefined || last.f2 >= to;
    const f1 = full ? from : last.f2;
    const f2 = full ? from + (to - from) / 2 : Math.min(last.f2 + (to - from) / 2, to);
    patchTable(table.id, { bands: [...table.bands, { f1, f2, max: 0 }] });
  }

  function setBand(table: RippleTableSetting, index: number, which: "f1" | "f2" | "max", value: number): void {
    patchTable(table.id, { bands: table.bands.map((band, at) => (at === index ? { ...band, [which]: value } : band)) });
  }
</script>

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
              <span class="st">{rippleSummary(table, nameOf(table.trace_no ?? 1, settings.traces, channels))}</span>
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
                  {#each settings.traces as trace (trace.id)}
                    <option value={String(trace.id)}>{traceName(trace, channels)}</option>
                  {/each}
                </select>
                {#if applies.s_format.includes(kind)}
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
                {/if}
                {#each table.bands as band, index (index)}
                  <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-f1-${index}`}>B{index + 1} f1</label></div>
                  <QuantityField
                    id={`${session.deviceId}-ripple-${table.id}-f1-${index}`}
                    label={`${table.id} band ${index + 1} f1`}
                    value={band.f1}
                    unit={pointUnit}
                    onSet={(value) => setBand(table, index, "f1", value)}
                  />
                  <div class="lab"><label for={`${session.deviceId}-ripple-${table.id}-f2-${index}`}>B{index + 1} f2</label></div>
                  <QuantityField
                    id={`${session.deviceId}-ripple-${table.id}-f2-${index}`}
                    label={`${table.id} band ${index + 1} f2`}
                    value={band.f2}
                    unit={pointUnit}
                    onSet={(value) => setBand(table, index, "f2", value)}
                  />
                  <div class="lab ptlab">
                    <label for={`${session.deviceId}-ripple-${table.id}-max-${index}`}>B{index + 1} max</label>
                    <button
                      class="trash"
                      aria-label={`Remove band ${index + 1} of ${table.id}`}
                      disabled={table.bands.length <= 1}
                      onclick={() => patchTable(table.id, { bands: table.bands.filter((_band, at) => at !== index) })}
                    ></button>
                  </div>
                  <QuantityField
                    id={`${session.deviceId}-ripple-${table.id}-max-${index}`}
                    label={`${table.id} band ${index + 1} max ripple`}
                    value={band.max}
                    unit={rippleUnit(table)}
                    onSet={(value) => setBand(table, index, "max", value)}
                  />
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
        <FileButton data-testid="import-ripple-button" testid="import-ripple" label="Import ripple tables" accept=".json,.csv,application/json,text/csv" onFile={(file) => measure.importRipple(stream, file)}>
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
  .message {
    margin: 0;
    font-size: 0.8em;
    color: var(--danger);
  }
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
