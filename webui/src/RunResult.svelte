<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { emissionText, runCsv, runCsvName, stepText, verdictText, type RunStatus } from "./lib/run";

  let { run, device }: { run: RunStatus; device: string } = $props();

  const verdict = $derived(verdictText(run));

  function exportCsv(): void {
    const time = new Date().toISOString();
    downloadBlob(new Blob([runCsv(run, device, time)], { type: "text/csv" }), runCsvName(device, time));
  }
</script>

<section class="result" aria-label="Run result">
  <p class="verdict" class:pass={run.passed === true} class:fail={run.passed === false} data-testid="run-verdict">{verdict || " "}</p>
  {#if run.problem !== ""}<p class="fail" role="alert">{run.problem}</p>{/if}
  {#each run.warnings as warning (warning)}<p class="warning">{warning}</p>{/each}
  <table>
    <thead>
      <tr><th scope="col">Frequency</th><th scope="col">{run.unit}</th><th scope="col">Margin dB</th><th scope="col"><span class="sr-only">Stage</span></th></tr>
    </thead>
    {#each run.steps as step (step.id)}
      {@const said = stepText(step, run.unit)}
      <tbody>
        <tr class="step" data-testid="run-step">
          <th scope="rowgroup" title={step.name}>{step.name}</th>
          <td colspan="3" class={said.tone}>{said.text}</td>
        </tr>
        {#each step.warnings as warning (warning)}
          <tr><td colspan="4" class="warning">{warning}</td></tr>
        {/each}
        {#each run.emissions.filter((emission) => emission.step === step.id) as emission (emission.id)}
          {@const shown = emissionText(emission, run.unit)}
          <tr data-testid="run-emission" class:fail={emission.margin < 0}>
            <td title={shown.note === "" ? undefined : "Harmonic"}>{shown.x} <small>{shown.note}</small></td>
            <td>{shown.level}</td>
            <td>{shown.margin}</td>
            <td><span aria-hidden="true">{emission.stage === "final" ? "◆" : "◇"}</span><span class="sr-only">{emission.stage}</span></td>
          </tr>
        {/each}
      </tbody>
    {/each}
  </table>
  <button onclick={exportCsv}>Export CSV</button>
</section>

<style>
  .result {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    font-size: var(--t-s);
  }
  p {
    margin: 0;
  }
  .verdict {
    font-size: var(--t-l);
    font-weight: 700;
  }
  /* Fixed columns: digits change and nothing moves. */
  table {
    width: 100%;
    table-layout: fixed;
    border-collapse: collapse;
    font-variant-numeric: tabular-nums;
  }
  th,
  td {
    padding: 1px 0 1px 4px;
    overflow: hidden;
    white-space: nowrap;
    text-overflow: ellipsis;
    text-align: right;
  }
  th:first-child,
  td:first-child {
    padding-left: 0;
    text-align: left;
  }
  thead th {
    color: var(--text-dim);
    font-weight: 600;
  }
  thead th:nth-child(2) {
    width: 8ch;
  }
  thead th:nth-child(3) {
    width: 9ch;
  }
  thead th:nth-child(4) {
    width: 2.5ch;
  }
  .step th {
    font-weight: 600;
  }
  .step th,
  .step td {
    border-top: var(--border-w) solid var(--border);
    padding-top: 3px;
  }
  .step td {
    text-align: right;
    font-weight: 600;
  }
  .wait {
    color: var(--text-dim);
    font-weight: 400;
  }
  .pass {
    color: var(--ok);
  }
  .fail {
    color: var(--danger);
  }
  .warning {
    color: var(--warn);
    white-space: normal;
    text-align: left;
  }
</style>
