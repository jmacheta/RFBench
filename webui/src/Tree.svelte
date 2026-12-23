<script lang="ts">
  import Tree from "./Tree.svelte";
  import Tile from "./Tile.svelte";
  import TileClosed from "./TileClosed.svelte";
  import Divider from "./Divider.svelte";
  import type { TileOps } from "./tile_ops";
  import { minSize, type LayoutNode } from "./lib/layout";

  // A node of the layout tree: a split lays its children out by their weights with a divider between neighbours, a tile
  // shows its view.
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
  {@const row = node.dir === "row"}
  <div class="split {node.dir}" data-split={node.dir}>
    {#each node.kids as kid, index (kid.t === "tile" ? kid.id : `split${index}`)}
      {@const least = minSize(kid)}
      <div class="cell" style:flex="{node.sizes[index]} 1 0" style:min-width="{least.width}px" style:min-height="{least.height}px">
        <Tree node={kid} path={[...path, index]} {scheme} {opsFor} {onResize} />
      </div>
      {#if index < node.kids.length - 1}
        {@const next = minSize(node.kids[index + 1])}
        <Divider {row} sizes={node.sizes} {index} mins={row ? [least.width, next.width] : [least.height, next.height]} onSizes={(sizes) => onResize(path, sizes)} />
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
</style>
