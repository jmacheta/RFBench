<script lang="ts">
  import Tree from "./Tree.svelte";
  import Divider from "./Divider.svelte";
  import type { PlaceOps } from "./tile_ops";
  import { minSize, shownOf, type LayoutNode, type Tile } from "./lib/layout";

  // A node of the layout tree: a split lays its children out by their weights with a divider between neighbours; a tile
  // or a group is a place, whose element the workspace puts the shown tile into. A group has a strip of tabs above it.
  let {
    node,
    path = [],
    places,
    onResize,
  }: {
    node: LayoutNode;
    path?: number[];
    places: PlaceOps;
    onResize: (path: number[], sizes: number[]) => void;
  } = $props();

  /** The arrows step through the tabs of a strip. */
  function onTabKeydown(event: KeyboardEvent, tiles: Tile[], at: number): void {
    const step = event.altKey ? 0 : event.key === "ArrowLeft" ? -1 : event.key === "ArrowRight" ? 1 : 0;
    if (step === 0) {
      return;
    }
    event.preventDefault();
    const next = tiles[(at + step + tiles.length) % tiles.length];
    places.show(next.id);
    const strip = (event.currentTarget as HTMLElement).closest("[data-strip]");
    strip?.querySelector<HTMLElement>(`[data-tab="${next.id}"] [role=tab]`)?.focus();
  }
</script>

{#if node.t === "split"}
  {@const row = node.dir === "row"}
  <div class="split {node.dir}" data-split={node.dir}>
    {#each node.kids as kid, index}
      {@const least = minSize(kid)}
      <div class="cell" style:flex="{node.sizes[index]} 1 0" style:min-width="{least.width}px" style:min-height="{least.height}px">
        <Tree node={kid} path={[...path, index]} {places} {onResize} />
      </div>
      {#if index < node.kids.length - 1}
        {@const next = minSize(node.kids[index + 1])}
        <Divider {row} sizes={node.sizes} {index} mins={row ? [least.width, next.width] : [least.height, next.height]} onSizes={(sizes) => onResize(path, sizes)} />
      {/if}
    {/each}
  </div>
{:else}
  <div class="place" data-place={shownOf(node).id}>
    {#if node.t === "group"}
      <div class="strip" role="tablist" aria-label="Tiles of a group" data-strip>
        {#each node.tiles as tile, at (tile.id)}
          {@const active = at === node.shown}
          {@const title = places.title(tile)}
          <span class="tile-tab" class:active data-tab={tile.id}>
            <button
              role="tab"
              data-drag
              aria-selected={active}
              tabindex={active ? 0 : -1}
              {title}
              onclick={() => places.show(tile.id)}
              onpointerdown={(event) => places.drag(event, tile.id)}
              oncontextmenu={(event) => places.menu(event, tile.id)}
              onkeydown={(event) => onTabKeydown(event, node.tiles, at)}>{title}</button
            >
            <button class="tab-close" aria-label="Close {title}" title="Close tile" onclick={() => places.close(tile.id)}>×</button>
          </span>
        {/each}
      </div>
    {/if}
    <div class="slot" {@attach places.slot(shownOf(node).id)}></div>
  </div>
{/if}

<style>
  .split {
    display: flex;
    flex: 1;
    min-width: 0;
    min-height: 0;
  }
  .split.row {
    flex-direction: row;
  }
  .split.col {
    flex-direction: column;
  }
  .cell {
    display: flex;
  }
  .place {
    flex: 1;
    min-width: 0;
    min-height: 0;
    display: flex;
    flex-direction: column;
  }
  .slot {
    flex: 1;
    min-width: 0;
    min-height: 0;
    display: flex;
  }
  /* As high as `strip_height` of the layout model. */
  .strip {
    flex: none;
    height: 26px;
    display: flex;
    gap: 2px;
    align-items: flex-end;
    overflow: hidden;
    user-select: none;
  }
  .tile-tab {
    display: flex;
    align-items: center;
    min-width: 0;
    height: 100%;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-bottom: none;
    border-radius: var(--radius) var(--radius) 0 0;
    font-size: 0.8em;
  }
  .tile-tab.active {
    box-shadow: inset 0 2px 0 var(--accent);
  }
  .tile-tab button {
    border: none;
    background: none;
    box-shadow: none;
    padding: 0 0.4rem;
  }
  .tile-tab [role="tab"] {
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    touch-action: none;
  }
  .tile-tab:not(.active) [role="tab"] {
    color: var(--text-dim);
  }
  .tile-tab .tab-close {
    flex: none;
    opacity: 0.6;
  }
</style>
