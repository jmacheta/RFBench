<script lang="ts">
  import { markerRows, measureOfFrame, provenanceLine, type MarkerSetting, type MemoryNote } from "./lib/measure";
  import type { SchemaJson } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";

  // Under a trace plot (doc/webui.md#layer-2): the compact provenance line of the shown frame and the table of its marker
  // readouts; the shown memories are named in the line with their times, and the trace column joins the marker's setting.
  let { frame, schema, deviceName, memories = [], markers = [] }: {
    frame: DecodedFrame | null;
    schema: SchemaJson;
    deviceName: string;
    memories?: MemoryNote[];
    markers?: MarkerSetting[];
  } = $props();

  const line = $derived(frame === null ? "" : provenanceLine(frame, schema, deviceName, memories));
  const rows = $derived(markerRows(measureOfFrame(frame)?.markers ?? [], frame?.header.x.unit ?? "", markers));
</script>

{#if line !== ""}
  <p class="trace-line" data-testid="trace-provenance">{line}</p>
{/if}
{#if rows.length > 0}
  <table class="marker-table" aria-label="Marker readouts">
    <tbody>
      {#each rows as row (row.id)}
        <tr data-marker={row.id}>
          <th>{row.id}</th>
          <td class="trace">{row.trace}</td>
          <td class="x">{row.x}</td>
          <td class="y">{row.y}</td>
          <td class="delta">{row.delta}</td>
          <td class="extra">{row.extra}</td>
          <td class="warnings">{row.warnings}</td>
        </tr>
      {/each}
    </tbody>
  </table>
{/if}

<style>
  .trace-line {
    margin: 0.15rem 0 0;
    font-size: 0.8em;
    color: var(--text-dim);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .marker-table {
    width: auto;
    align-self: flex-start;
    font-family: var(--font-readout);
    font-size: 0.8em;
    border-collapse: collapse;
  }
  .marker-table th,
  .marker-table td {
    padding: 0 0.6em 0 0;
    text-align: left;
    white-space: nowrap;
  }
  .warnings {
    color: var(--text-dim);
  }
</style>
