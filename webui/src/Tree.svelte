<script lang="ts">
  import Tree from "./Tree.svelte";
  import Tile from "./Tile.svelte";
  import TileClosed from "./TileClosed.svelte";
  import type { TileOps } from "./tile_ops";
  import { divider_size, minSize, resizeSizes, tile_min, type LayoutNode } from "./lib/layout";

  // A node of the layout tree (doc/webui.md#workspace): a split lays its children out by their weights with a divider
  // between neighbours, a tile shows its view. A divider drags with the pointer and moves with the arrow keys.
  let {
    node,
    path = [],
    scheme,
    opsFor,
    onResize,
  }: {
    node: LayoutNode;
    path?: number[];
    scheme: "light" | "dark";
    opsFor: (id: string) => TileOps;
    onResize: (path: number[], sizes: number[]) => void;
  } = $props();

  /** The share of a step of the keyboard, of the split's whole size; Shift takes the larger one. */
  const key_step = 0.02;
  const key_step_large = 0.1;

  /**
   * The length of a split along its direction that its children share, without the dividers.
   *
   * @param split the element of the split
   * @param row whether the split lays out side by side
   *
   * @return the length in CSS pixels
   */
  function sharedLength(split: HTMLElement, row: boolean): number {
    const kids = split.children.length;
    const dividers = Math.floor(kids / 2);
    return Math.max(1, (row ? split.clientWidth : split.clientHeight) - dividers * divider_size);
  }

  /**
   * Starts a drag of the divider after child `index`: the sizes at the start and the pointer's position are kept, and
   * every move recomputes the sizes from them, so the divider follows the pointer and stops at the minimum sizes.
   *
   * @param event the pointer-down event on the divider
   * @param index the child before the divider
   */
  function startDrag(event: PointerEvent, index: number): void {
    if (node.t !== "split" || event.button !== 0) {
      return;
    }
    event.preventDefault();
    const handle = event.currentTarget as HTMLElement;
    const split = handle.parentElement as HTMLElement;
    const row = node.dir === "row";
    const total = sharedLength(split, row);
    const min = (row ? tile_min.width : tile_min.height) / total;
    const start = row ? event.clientX : event.clientY;
    const sizes = [...node.sizes];
    handle.setPointerCapture(event.pointerId);
    handle.classList.add("dragging");
    const move = (moved: PointerEvent): void => {
      onResize(path, resizeSizes(sizes, index, ((row ? moved.clientX : moved.clientY) - start) / total, min));
    };
    const stop = (): void => {
      handle.classList.remove("dragging");
      handle.removeEventListener("pointermove", move);
      handle.removeEventListener("pointerup", stop);
      handle.removeEventListener("pointercancel", stop);
    };
    handle.addEventListener("pointermove", move);
    handle.addEventListener("pointerup", stop);
    handle.addEventListener("pointercancel", stop);
  }

  /**
   * Moves the divider after child `index` with the arrow keys along the split's direction.
   *
   * @param event the key event on the divider
   * @param index the child before the divider
   */
  function moveWithKey(event: KeyboardEvent, index: number): void {
    if (node.t !== "split") {
      return;
    }
    const row = node.dir === "row";
    const direction = event.key === (row ? "ArrowLeft" : "ArrowUp") ? -1 : event.key === (row ? "ArrowRight" : "ArrowDown") ? 1 : 0;
    if (direction === 0) {
      return;
    }
    event.preventDefault();
    const total = sharedLength((event.currentTarget as HTMLElement).parentElement as HTMLElement, row);
    const min = (row ? tile_min.width : tile_min.height) / total;
    onResize(path, resizeSizes(node.sizes, index, direction * (event.shiftKey ? key_step_large : key_step), min));
  }
</script>

{#if node.t === "tile"}
  {@const ops = opsFor(node.id)}
  <!-- The key is the tile's address and its session id: a tile moves between "not open" and its device when the id appears or goes. -->
  {#key `${node.device}|${ops.sessionId}`}
    {#if ops.sessionId === null}
      <TileClosed tile={node} {ops} />
    {:else}
      <Tile tile={node} {scheme} {ops} sessionId={ops.sessionId} />
    {/if}
  {/key}
{:else}
  <div class="split {node.dir}" data-split={node.dir}>
    {#each node.kids as kid, index (kid.t === "tile" ? kid.id : `split${index}`)}
      {@const least = minSize(kid)}
      <div class="cell" style:flex="{node.sizes[index]} 1 0" style:min-width="{least.width}px" style:min-height="{least.height}px">
        <Tree node={kid} path={[...path, index]} {scheme} {opsFor} {onResize} />
      </div>
      {#if index < node.kids.length - 1}
        <!-- A focusable separator is the WAI-ARIA window splitter: it takes the arrow keys. -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
        <div
          class="divider"
          role="separator"
          tabindex="0"
          aria-orientation={node.dir === "row" ? "vertical" : "horizontal"}
          aria-label="Resize"
          onpointerdown={(event) => startDrag(event, index)}
          onkeydown={(event) => moveWithKey(event, index)}
        ></div>
      {/if}
    {/each}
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
  .divider {
    flex: none;
    background: var(--bg);
    touch-action: none;
  }
  .row > .divider {
    width: 6px;
    cursor: col-resize;
  }
  .col > .divider {
    height: 6px;
    cursor: row-resize;
  }
  .divider:hover,
  .divider:focus-visible,
  .divider:global(.dragging) {
    background: var(--accent);
    outline: none;
  }
</style>
