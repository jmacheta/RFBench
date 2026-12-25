<script lang="ts">
  import { measureOfFrame, provenanceLine, type MemoryNote } from "./lib/measure";
  import type { SchemaJson } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";

  // Under a trace plot: the compact provenance line of the shown frame; the shown memories are named in the line with
  // their times. The markers read out in the plot's corner (ReadoutCorner.svelte).
  let { frame, schema, memories = [], name = undefined }: {
    frame: DecodedFrame | null;
    schema: SchemaJson;
    memories?: MemoryNote[];
    name?: (id: number) => string; // a trace's name
  } = $props();

  const line = $derived(frame === null ? "" : provenanceLine(frame, schema, memories, name));
</script>

{#if line !== ""}
  <p class="trace-line" data-testid="trace-provenance">{line}</p>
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
</style>