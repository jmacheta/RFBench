<script lang="ts">
  import type { Snippet } from "svelte";
  import Tree from "./Tree.svelte";
  import Tile from "./Tile.svelte";
  import type { LayoutNode, Tile as TileModel } from "./lib/layout";
  import type { JsonValue } from "./lib/panel";

  // A node of the layout tree: a split lays its children out by their weights, a tile shows its view.
  let {
    node,
    scheme,
    onSettings,
    extra,
  }: {
    node: LayoutNode;
    scheme: "light" | "dark";
    onSettings: (tile: string, patch: Record<string, JsonValue>) => void;
    extra?: Snippet<[TileModel]>;
  } = $props();
</script>

{#if node.t === "tile"}
  {#key node.device}
    {#snippet tileExtra()}{@render extra?.(node)}{/snippet}
    <Tile tile={node} {scheme} onSettings={(patch) => onSettings(node.id, patch)} extra={tileExtra} />
  {/key}
{:else}
  <div class="split {node.dir}">
    {#each node.kids as kid, index (kid.t === "tile" ? kid.id : index)}
      <div class="cell" style:flex="{node.sizes[index]} 1 0">
        <Tree node={kid} {scheme} {onSettings} {extra} />
      </div>
    {/each}
  </div>
{/if}

<style>
  .split {
    display: flex;
    flex: 1;
    min-width: 0;
    min-height: 0;
    gap: var(--gap);
  }
  .split.row {
    flex-direction: row;
  }
  .split.col {
    flex-direction: column;
  }
  .cell {
    display: flex;
    min-width: 0;
    min-height: 0;
  }
</style>
