<script lang="ts">
  import { tick } from "svelte";
  import type { MenuItem } from "./lib/menu";

  // A context menu at a point of the window: the arrows move, Escape and a press outside close it, and the focus returns
  // to where it was opened from.
  let { label }: { label: string } = $props();

  let items = $state<MenuItem[] | null>(null);
  let position = $state({ left: 0, top: 0 });
  let menu = $state<HTMLDivElement | null>(null);
  let opener: HTMLElement | null = null;

  export async function show(at: { x: number; y: number }, entries: MenuItem[], from: HTMLElement | null): Promise<void> {
    opener = from;
    position = { left: at.x, top: at.y };
    items = entries;
    await tick();
    if (menu !== null) {
      // Stays in the viewport.
      const box = menu.getBoundingClientRect();
      position = { left: Math.max(0, Math.min(at.x, window.innerWidth - box.width - 4)), top: Math.max(0, Math.min(at.y, window.innerHeight - box.height - 4)) };
      menu.querySelector<HTMLElement>("[role=menuitem]")?.focus();
    }
  }

  function close(refocus: boolean): void {
    items = null;
    if (refocus) {
      opener?.focus();
    }
  }

  function choose(item: MenuItem): void {
    if (item.reason === undefined) {
      close(true);
      item.run();
    }
  }

  function onKeydown(event: KeyboardEvent): void {
    const entries = [...(menu?.querySelectorAll<HTMLElement>("[role=menuitem]") ?? [])];
    const at = entries.indexOf(document.activeElement as HTMLElement);
    const to = { ArrowDown: at + 1, ArrowUp: at - 1, Home: 0, End: entries.length - 1 }[event.key];
    if (to !== undefined) {
      entries[(to + entries.length) % entries.length]?.focus();
    } else if (event.key === "Escape" || event.key === "Tab") {
      close(true);
    } else {
      return;
    }
    event.preventDefault();
    event.stopPropagation(); // the rail and the plot keep their own keys
  }

  function onOutside(event: Event): void {
    if (items !== null && !(event.target instanceof Node && menu?.contains(event.target))) {
      close(false);
    }
  }
</script>

<svelte:window onpointerdowncapture={onOutside} onblur={() => close(false)} />

{#if items !== null}
  <!-- svelte-ignore a11y_interactive_supports_focus -->
  <div bind:this={menu} class="menu" role="menu" aria-label={label} style:left="{position.left}px" style:top="{position.top}px" onkeydown={onKeydown} oncontextmenu={(event) => event.preventDefault()}>
    {#each items as item (item.label)}
      {#if item.separator === true}
        <hr />
      {/if}
      <button role="menuitem" tabindex="-1" aria-disabled={item.reason !== undefined} title={item.reason ?? ""} onclick={() => choose(item)}>
        {item.label}
        {#if item.reason !== undefined}<small>{item.reason}</small>{/if}
      </button>
    {/each}
  </div>
{/if}

<style>
  .menu {
    position: fixed;
    z-index: 100;
    display: flex;
    flex-direction: column;
    max-height: calc(100vh - 8px);
    overflow: auto;
    padding: 0.2rem;
    background: var(--surface);
    color: var(--text);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    font-size: 0.85rem;
  }
  .menu button {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    border: none;
    background: none;
    box-shadow: none;
    padding: 0.2rem 0.6rem;
    text-align: left;
    color: inherit;
  }
  .menu hr {
    width: 100%;
    margin: 0.2rem 0;
    border: none;
    border-top: var(--border-w) solid var(--border);
  }
  .menu button:hover,
  .menu button:focus-visible {
    background: var(--surface-2);
  }
  .menu button[aria-disabled="true"] {
    color: var(--text-dim);
    cursor: default;
  }
</style>
