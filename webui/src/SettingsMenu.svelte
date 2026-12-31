<script lang="ts">
  import FileButton from "./FileButton.svelte";
  import Popup from "./Popup.svelte";
  import type { SchemeChoice } from "./lib/theme";

  let {
    schemeChoice,
    onScheme,
    onExport = undefined,
    onImport = undefined,
  }: {
    schemeChoice: SchemeChoice;
    onScheme: (choice: SchemeChoice) => void;
    onExport?: () => void;
    onImport?: (file: File) => void;
  } = $props();

  const scheme_choices: SchemeChoice[] = ["auto", "light", "dark"];
  const id = $props.id();
</script>

<Popup label="Settings" text="Settings ▾">
  {#snippet children(close)}
    <h3 id={`${id}-scheme`}>Colour scheme</h3>
    <div class="seg" role="group" aria-labelledby={`${id}-scheme`}>
      {#each scheme_choices as choice (choice)}
        <button aria-pressed={schemeChoice === choice} onclick={() => onScheme(choice)}>{choice[0].toUpperCase() + choice.slice(1)}</button>
      {/each}
    </div>
    {#if onExport !== undefined && onImport !== undefined}
      <hr />
      <button onclick={() => { close(); onExport(); }}>Export layout</button>
      <FileButton label="Layout file" accept="application/json,.json" onFile={(file) => { close(); onImport(file); }}>Import layout</FileButton>
    {/if}
  {/snippet}
</Popup>

<style>
  .seg {
    display: flex;
    gap: var(--gap);
    padding: 0 8px var(--gap);
  }
  .seg button {
    flex: 1;
  }
</style>
