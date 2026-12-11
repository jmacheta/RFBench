<script lang="ts">
  import { softkeyGroups } from "./lib/groups";
  import type { SchemaJson } from "./lib/panel";

  let {
    schema,
    openGroup,
    onToggle,
    detailsOpen,
    onToggleDetails,
  }: {
    schema: SchemaJson;
    openGroup: string | null;
    onToggle: (id: string) => void;
    detailsOpen: boolean;
    onToggleDetails: () => void;
  } = $props();

  const groups = $derived(softkeyGroups(schema));
</script>

<div class="softkey-bar" role="toolbar" aria-label="Softkeys">
  {#each groups as group (group.id)}
    <button aria-pressed={openGroup === group.id} onclick={() => onToggle(group.id)}>
      {group.label}
    </button>
  {/each}
  <!-- The raw values list and the provenance line live behind this key, closed by default (doc/plan.md#p5l). -->
  <button aria-pressed={detailsOpen} onclick={onToggleDetails}>Details</button>
  <!-- Room for the markers and measurements of the later steps (doc/plan.md#p6): a placeholder key. -->
  <button disabled aria-label="Markers and measurements, not available yet">Markers…</button>
</div>

<style>
  .softkey-bar {
    display: flex;
    flex-direction: column;
    gap: 0.35rem;
    min-height: 0;
  }
  .softkey-bar button {
    text-transform: uppercase;
    letter-spacing: 0.05em;
    font-size: 0.75em;
    padding: 0.25rem 0.5rem;
  }
  .softkey-bar button[aria-pressed="true"] {
    background: var(--key-active-bg);
    color: var(--key-active-text);
    border-color: var(--key-active-bg);
  }
</style>