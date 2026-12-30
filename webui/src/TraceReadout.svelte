<script lang="ts">
  import { measureOfFrame, type MemoryNote } from "./lib/measure";
  import { provenanceLine } from "./lib/readout";
  import type { SchemaJson } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";

  let { frame, schema, memories = [], name = undefined }: {
    frame: DecodedFrame | null;
    schema: SchemaJson;
    memories?: MemoryNote[];
    name?: (id: number) => string;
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