<script lang="ts">
  import type { Snippet } from "svelte";
  import type { HTMLButtonAttributes } from "svelte/elements";

  let {
    label,
    text = "",
    name = undefined,
    primary = false,
    offline = false,
    face,
    attributes,
    fromLeft = false,
    onopen,
    children,
  }: {
    label: string;
    text?: string;
    name?: string; // where the button's text is only a sign
    primary?: boolean;
    offline?: boolean; // usable without the server (lib/offline.ts)
    face?: Snippet; // the button's content in place of the text
    attributes?: HTMLButtonAttributes;
    fromLeft?: boolean; // lines up with the button's left edge
    onopen?: (open: boolean) => void;
    children: Snippet<[close: () => void]>;
  } = $props();

  const id = $props.id();
  let button = $state<HTMLButtonElement | null>(null);
  let panel = $state<HTMLDivElement | null>(null);

  /** For a second way in; the first control takes the focus. */
  export function open(): void {
    panel?.showPopover();
    panel?.querySelector<HTMLElement>("input:not(:disabled), select, button")?.focus();
  }

  function place(event: ToggleEvent): void {
    if (event.newState === "open" && button !== null && panel !== null) {
      const box = button.getBoundingClientRect();
      panel.style.top = `${box.bottom + 4}px`;
      if (fromLeft) {
        panel.style.left = `${box.left}px`;
      } else {
        panel.style.right = `${Math.max(4, document.documentElement.clientWidth - box.right)}px`;
      }
      panel.style.maxHeight = `${window.innerHeight - box.bottom - 12}px`;
    }
  }
</script>

<button bind:this={button} type="button" class={primary ? "primary" : "quiet"} popovertarget={id} data-offline={offline ? "" : undefined} aria-label={name} title={label} {...attributes}>{#if face !== undefined}{@render face()}{:else}{text}{/if}</button>
<div bind:this={panel} {id} popover="auto" class="popup" role="group" aria-label={label} onbeforetoggle={(event) => {
  // Told before it shows, so what is rendered for it takes the first Tab; after it hid, so the focus can go back.
  if (event.newState === "open") {
    onopen?.(true);
  }
  place(event);
}} ontoggle={(event) => event.newState === "closed" && onopen?.(false)}>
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
