<script lang="ts">
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { measureOf } from "./lib/measure.svelte";
  import { windowEdges } from "./lib/limits";
  import { measureOfFrame, newTransducer, type TransducerKind, type TransducerSetting } from "./lib/measure";
  import { applies, type DataKind } from "./lib/data_kind";
  import FileButton from "./FileButton.svelte";
  import QuantityField from "./QuantityField.svelte";

  let { session, stream, frame, kind }: { session: DeviceSession; stream: string; frame: DecodedFrame | null; kind: DataKind } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  const header = $derived(frame === null ? null : measureOfFrame(frame));
  const transducers = $derived(settings.transducers ?? []);
  let openTransducers = $state(false);
  let openFactors = $state<Record<string, boolean>>({});

  function setTransducers(next: TransducerSetting[]): void {
    void measure.update(stream, { transducers: next });
  }

  function patchTransducer(index: number, patch: Partial<TransducerSetting>): void {
    setTransducers(transducers.map((factor, at) => (at === index ? { ...factor, ...patch } : factor)));
  }

  function addTransducer(): void {
    const [from, to] = windowEdges(session.schema, session.values, frame?.header.x.unit === "Hz" ? frame : null);
    setTransducers([...transducers, newTransducer(transducers, from, to)]);
  }

  function setFactor(index: number, point: number, column: 0 | 1, value: number): void {
    const points = (transducers[index]?.points ?? []).map((pair, at): [number, number] =>
      at !== point ? pair : column === 0 ? [value, pair[1]] : [pair[0], value],
    );
    patchTransducer(index, { points });
  }
</script>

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
          {@const open = openFactors[factor.name] === true}
          <div class="sect" data-transducer={factor.name}>
            <div class="shead">
              <button class="shexpand" aria-expanded={open} onclick={() => (openFactors[factor.name] = !open)}>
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
                    <div class="lab"><label for={`${session.deviceId}-transducer-${index}-f${at}`}>f{at + 1}</label></div>
                    <QuantityField
                      id={`${session.deviceId}-transducer-${index}-f${at}`}
                      label={`${factor.name} point ${at + 1} frequency`}
                      value={point[0]}
                      unit={"Hz"}
                      onSet={(value) => setFactor(index, at, 0, value)}
                    />
                    <div class="lab ptlab">
                      <label for={`${session.deviceId}-transducer-${index}-db${at}`}>dB{at + 1}</label>
                      <button
                        class="trash"
                        aria-label={`Remove point ${at + 1} of ${factor.name}`}
                        disabled={factor.points.length <= 2}
                        onclick={() => patchTransducer(index, { points: factor.points.filter((_point, other) => other !== at) })}
                      ></button>
                    </div>
                    <QuantityField
                      id={`${session.deviceId}-transducer-${index}-db${at}`}
                      label={`${factor.name} point ${at + 1} factor`}
                      value={point[1]}
                      unit={"dB"}
                      onSet={(value) => setFactor(index, at, 1, value)}
                    />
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
        {#each header?.transducers?.warnings ?? [] as warning, at (at)}
          <p class="twarn" data-testid="transducer-warning">{warning}</p>
        {/each}
        <div class="bar two">
          <button data-testid="add-transducer" title="Adds a 0 dB loss across the shown window" onclick={addTransducer}>+ Add factor</button>
          <FileButton testid="import-transducers" label="Import transducer factors" accept=".json,.csv,application/json,text/csv" onFile={(file) => measure.importTransducers(stream, file)}>
            Import…
          </FileButton>
        </div>
      </div>
    {/if}
  </div>
{/if}

<style>
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .bar .full {
    grid-column: 1 / 3;
  }
  .twarn {
    margin: 0;
    color: var(--text-dim);
    font-size: 0.9em;
  }
  .lab.ptlab {
    flex-direction: row;
    align-items: center;
    justify-content: space-between;
    gap: 0.3rem;
  }
</style>
