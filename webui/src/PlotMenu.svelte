<script lang="ts">
  import { getContext, tick } from "svelte";
  import { measureOfFrame, writableParameter } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { plotMenu, type MenuContext, type MenuItem } from "./lib/menu";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";

  // The context menu of one plot: a right click or the context-menu key opens it at the pointer; the arrows move, Escape
  // and a press outside close it, and the focus returns to the plot.
  let { session, streamId }: { session: DeviceSession; streamId: string } = $props();

  const exports = getContext<TileExports | undefined>("exports");
  const measure = $derived(measureOf(session));

  let items = $state<MenuItem[] | null>(null);
  let position = $state({ left: 0, top: 0 });
  let menu = $state<HTMLDivElement | null>(null);
  let opener: HTMLElement | null = null;

  /** What the plot says about the press; the session supplies the rest. */
  export interface Press {
    x: number | null;
    hit: string;
    frame: DecodedFrame | null;
    markable: boolean;
    channel?: string;
    traceNo?: number;
    autoscale?: MenuContext["autoscale"];
    resetZoom?: () => void;
    axes?: MenuItem[];
  }

  async function write(id: string, value: number): Promise<void> {
    try {
      await session.write(id, value);
    } catch (reason) {
      session.takeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  export async function open(event: MouseEvent, press: Press): Promise<void> {
    const markers = measure.of(streamId).markers;
    const activeId = measure.active(streamId);
    const active = measureOfFrame(press.frame)?.markers.find((readout) => readout.id === activeId);
    const schema = session.schema;
    const next = plotMenu({
      x: press.x,
      hit: press.hit,
      markers: press.markable ? markers : null,
      activeId,
      activeX: active?.x ?? null,
      channel: press.channel,
      traceNo: press.traceNo,
      xUnit: press.frame?.header.x.unit ?? "",
      center: writableParameter(schema, "spectrum.center"),
      start: writableParameter(schema, "spectrum.start"),
      stop: writableParameter(schema, "spectrum.stop"),
      hasControl: session.hasControl,
      setMarkers: (list) => void measure.update(streamId, { markers: list }),
      write: (parameter, value) => void write(parameter.id, value),
      autoscale: press.autoscale,
      resetZoom: press.resetZoom,
      axes: press.axes,
      exports: exports?.items(),
    });
    if (next.length === 0) {
      return;
    }
    event.preventDefault();
    opener = event.target instanceof Element ? event.target.closest<HTMLElement>("[tabindex]") : null;
    position = { left: event.clientX, top: event.clientY };
    items = next;
    await tick();
    if (menu !== null) {
      // Stays in the viewport.
      const box = menu.getBoundingClientRect();
      position = { left: Math.max(0, Math.min(event.clientX, window.innerWidth - box.width - 4)), top: Math.max(0, Math.min(event.clientY, window.innerHeight - box.height - 4)) };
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
  <div bind:this={menu} class="menu" role="menu" aria-label="Plot actions" style:left="{position.left}px" style:top="{position.top}px" onkeydown={onKeydown} oncontextmenu={(event) => event.preventDefault()}>
    {#each items as item (item.label)}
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
  .menu button:hover,
  .menu button:focus-visible {
    background: var(--surface-2);
  }
  .menu button[aria-disabled="true"] {
    color: var(--text-dim);
    cursor: default;
  }
</style>
