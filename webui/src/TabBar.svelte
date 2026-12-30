<script lang="ts">
  import type { Snippet } from "svelte";
  import { tabByArrow } from "./lib/keys";

  let {
    titles,
    active,
    onSelect,
    onClose = undefined,
    onAdd = undefined,
    canAdd = false,
    children,
  }: {
    titles: string[];
    active: number | null; // null on the device list
    onSelect: (index: number) => void;
    onClose?: (index: number) => void;
    onAdd?: () => void;
    canAdd?: boolean;
    children: Snippet;
  } = $props();

  function onTabKeydown(event: KeyboardEvent, at: number): void {
    const to = tabByArrow(event, at, titles.length);
    if (to !== null) {
      event.preventDefault();
      onSelect(to);
      (event.currentTarget as HTMLElement).closest("[role=tablist]")?.querySelector<HTMLElement>(`[data-workspace-tab="${to}"]`)?.focus();
    }
  }
</script>

<header class="top-bar">
  <span class="tab" class:active={active === null}>
    <button aria-label="All devices" aria-current={active === null ? "page" : undefined} title="The list of devices" onclick={() => (window.location.hash = "#/")}>Devices</button>
  </span>
  <div class="tabs" role="tablist" aria-label="Layouts">
    {#each titles as title, index (index)}
      <span class="tab" class:active={index === active}>
        <button role="tab" data-workspace-tab={index} aria-selected={index === active} {title} onclick={() => onSelect(index)} onkeydown={(event) => onTabKeydown(event, index)}>{title}</button>
        {#if onClose !== undefined && titles.length > 1}
          <button class="tab-close" aria-label="Close tab {title}" title="Close tab" onclick={() => onClose(index)}>×</button>
        {/if}
      </span>
    {/each}
    {#if onAdd !== undefined}
      <button class="tab-add quiet" aria-label="New tab" title="New tab with this device's layout" onclick={onAdd} disabled={!canAdd}>+</button>
    {/if}
  </div>
  {@render children()}
</header>

<style>
  .top-bar {
    display: flex;
    align-items: center;
    gap: var(--pad);
    flex: none;
    min-height: 38px;
    padding: 0 var(--pad);
    background: var(--surface);
    border-bottom: var(--border-w) solid var(--border);
  }
  .tabs {
    display: flex;
    gap: var(--gap);
    align-items: center;
    flex: 1;
    min-width: 0;
    overflow-x: auto;
  }
  .tab {
    display: flex;
    align-items: center;
    height: 38px;
    border-bottom: 2px solid transparent;
  }
  .tab.active {
    border-bottom-color: var(--accent);
  }
  .tab button {
    border: none;
    background: none;
  }
  .tab.active > button:first-child {
    font-weight: 600;
  }
  .tab:not(.active) button {
    color: var(--text-dim);
  }
  .tab button[role="tab"] {
    min-width: 0;
    max-width: 18rem;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .tab .tab-close {
    padding-inline: 4px;
    color: var(--text-dim);
  }
</style>
