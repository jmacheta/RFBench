<script lang="ts">
  import type { Snippet } from "svelte";

  // A button that opens a small panel under it: the platform's popover, so Escape and a press outside close it and the
  // focus order stays. The content gets the function that closes it.
  let {
    label,
    text,
    name = undefined,
    primary = false,
    offline = false,
    children,
  }: {
    label: string; // the accessible name of the panel, and the button's tooltip
    text: string;
    name?: string; // the button's accessible name where its text is only a sign
    primary?: boolean;
    offline?: boolean; // the button stays usable without the server (lib/offline.ts)
    children: Snippet<[close: () => void]>;
  } = $props();

  const id = $props.id();
  let button = $state<HTMLButtonElement | null>(null);
  let panel = $state<HTMLDivElement | null>(null);

  function place(event: ToggleEvent): void {
    if (event.newState === "open" && button !== null && panel !== null) {
      const box = button.getBoundingClientRect();
      panel.style.top = `${box.bottom + 4}px`;
      panel.style.right = `${Math.max(4, document.documentElement.clientWidth - box.right)}px`;
      panel.style.maxHeight = `${window.innerHeight - box.bottom - 12}px`;
    }
  }
</script>

<button bind:this={button} type="button" class={primary ? "primary" : "quiet"} popovertarget={id} data-offline={offline ? "" : undefined} aria-label={name} title={label}>{text}</button>
<div bind:this={panel} {id} popover="auto" class="popup" role="group" aria-label={label} onbeforetoggle={place}>
  {@render children(() => panel?.hidePopover())}
</div>

<style>
  .popup {
    position: fixed;
    inset: auto;
    margin: 0;
    padding: var(--gap);
    min-width: 13rem;
    max-width: 22rem;
    overflow: auto;
    background: var(--surface);
    color: var(--text);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    font-size: var(--t-m);
    font-weight: normal;
    cursor: default;
  }
  .popup:popover-open {
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  /* The entries read as a list, not as a stack of boxes. */
  .popup :global(button:not([aria-pressed="true"])) {
    width: 100%;
    text-align: left;
    background: none;
    border-color: transparent;
  }
  .popup :global(button:hover:not(:disabled, [aria-pressed="true"])) {
    background: var(--surface-2);
  }
  .popup :global(h3) {
    margin: var(--gap) 8px 0;
    font-size: var(--t-s);
    color: var(--text-dim);
  }
  .popup :global(hr) {
    width: 100%;
    margin: var(--gap) 0;
    border: none;
    border-top: var(--border-w) solid var(--border);
  }
</style>
