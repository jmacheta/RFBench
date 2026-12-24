<script lang="ts">
  import Popup from "./Popup.svelte";
  import type { SchemeChoice } from "./lib/theme";

  // The page's own settings: the colour scheme and, on a device screen, the layout file.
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
  let fileInput = $state<HTMLInputElement | null>(null);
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
      <button onclick={() => fileInput?.click()}>Import layout</button>
      <input bind:this={fileInput} type="file" accept="application/json,.json" hidden aria-label="Layout file" onchange={(event) => {
        const file = event.currentTarget.files?.[0];
        event.currentTarget.value = "";
        if (file !== undefined) {
          close();
          onImport(file);
        }
      }} />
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
