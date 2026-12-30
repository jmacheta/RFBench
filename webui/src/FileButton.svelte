<script lang="ts">
  import type { Snippet } from "svelte";
  import type { HTMLButtonAttributes } from "svelte/elements";

  let {
    label,
    accept,
    onFile,
    testid,
    children,
    ...button
  }: HTMLButtonAttributes & { label: string; accept: string; onFile: (file: File) => unknown; testid?: string; children: Snippet } = $props();

  let input = $state<HTMLInputElement | undefined>(undefined);
</script>

<button type="button" {...button} onclick={() => input?.click()}>{@render children()}</button>
<input
  hidden
  bind:this={input}
  type="file"
  data-testid={testid}
  aria-label={label}
  {accept}
  onchange={(event) => {
    const file = event.currentTarget.files?.[0];
    event.currentTarget.value = "";
    if (file !== undefined) {
      void onFile(file);
    }
  }}
/>
