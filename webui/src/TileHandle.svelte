<script lang="ts">
  import Menu from "./Menu.svelte";
  import type { TileOps } from "./tile_ops";

  // The number of a tile in its title bar: the bar drags from it too, and it opens the menu that moves the tile without
  // a pointer (also by a right click on the bar).
  let { ops }: { ops: TileOps } = $props();

  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);
  let handle = $state<HTMLButtonElement | undefined>(undefined);

  /** Opens the menu at the pointer, or at the handle for a press without one. */
  export function open(event: MouseEvent): void {
    const items = ops.moves();
    if (items.length === 0 || handle === undefined) {
      return;
    }
    event.preventDefault();
    const box = handle.getBoundingClientRect();
    const pointed = event.clientX !== 0 || event.clientY !== 0;
    void menu?.show(pointed ? { x: event.clientX, y: event.clientY } : { x: box.left, y: box.bottom }, items, handle);
  }
</script>

<button bind:this={handle} class="handle" data-drag aria-label="Move tile {ops.index}" aria-haspopup="menu" title="Drag the bar to move the tile; this menu moves it too (Alt+G)" onclick={open}>{ops.index}</button>
<Menu bind:this={menu} label="Tile actions" />

<style>
  .handle {
    flex: none;
    border: none;
    background: none;
    box-shadow: none;
    color: var(--text-dim);
    font-size: 0.8em;
    cursor: grab;
  }
</style>
