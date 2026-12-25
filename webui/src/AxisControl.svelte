<script lang="ts">
  import { commaNumber } from "./lib/format";
  import Menu from "./Menu.svelte";
  import { tick } from "svelte";
  import { shiftRange, zoomRange, type Range } from "./lib/axis";

  // The handle over one value axis of a plot: a click opens its range, the wheel zooms, a drag moves it; the arrows and
  // + / − do the same from the keyboard. Without a manual range the axis holds its fitted or device range.
  let {
    name,
    side = "left",
    unit,
    read,
    onSet,
    onFit,
    onAuto,
    onReset,
    fromZero = false,
    width = 80,
  }: {
    name: string; // what the axis shows, for the labels
    side?: "left" | "right";
    unit: string;
    read: () => (Range & { top: number; height: number }) | null; // the shown range and the plot area in CSS pixels
    onSet: (range: Range) => void;
    onFit: () => void;
    onAuto?: () => void;
    onReset: () => void;
    fromZero?: boolean; // a radius: the lower end stays 0
    width?: number;
  } = $props();

  let shown = $state(false);
  let low = $state("");
  let high = $state("");
  let invalid = $state(false);
  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);
  let handle = $state<HTMLButtonElement | null>(null);
  let first = $state<HTMLInputElement | null>(null);
  let drag: { y: number; range: Range; height: number; moved: boolean } | null = null;

  /** Opens the range fields with the shown range. */
  export async function open(): Promise<void> {
    const range = read();
    low = range === null ? "" : commaNumber(+range.min.toPrecision(6));
    high = range === null ? "" : commaNumber(+range.max.toPrecision(6));
    invalid = false;
    shown = true;
    await tick();
    first?.focus();
  }

  function close(): void {
    shown = false;
    handle?.focus();
  }

  function apply(event: SubmitEvent): void {
    event.preventDefault();
    const number = (text: string): number => (text.trim() === "" ? NaN : Number(text.trim().replace(",", ".").replace("−", "-")));
    const min = fromZero ? 0 : number(low);
    const max = number(high);
    if (!Number.isFinite(min) || !Number.isFinite(max) || min >= max) {
      invalid = true;
      return;
    }
    onSet({ min, max });
    close();
  }

  /** A right click or the context-menu key on the axis: its range entries. */
  function onContextMenu(event: MouseEvent): void {
    event.preventDefault();
    const word = /^.[a-z]/.test(name) ? name.toLowerCase() : name;
    void menu?.show({ x: event.clientX, y: event.clientY }, [
      { label: `Set ${word} range…`, run: () => void open() },
      { label: `Fit ${word} once`, run: onFit },
      { label: `Reset ${word} range`, run: onReset },
    ], handle);
  }

  const zoom = (range: Range, factor: number, at: number): void => onSet(zoomRange(range, factor, fromZero ? 0 : at));

  function onWheel(event: WheelEvent): void {
    const range = read();
    if (range === null) {
      return;
    }
    event.preventDefault();
    const at = 1 - (event.clientY - (handle as HTMLElement).getBoundingClientRect().top - range.top) / range.height;
    zoom(range, event.deltaY > 0 ? 1.25 : 0.8, Math.min(1, Math.max(0, at)));
  }

  function onPointerDown(event: PointerEvent): void {
    const range = read();
    if (event.button === 0 && range !== null) {
      handle?.setPointerCapture(event.pointerId);
      drag = { y: event.clientY, range, height: range.height, moved: false };
    }
  }

  function onPointerMove(event: PointerEvent): void {
    if (drag === null) {
      return;
    }
    const by = event.clientY - drag.y;
    drag.moved ||= Math.abs(by) > 3;
    if (drag.moved) {
      // The axis follows the pointer: pulling down brings higher values into view.
      if (fromZero) {
        zoom(drag.range, Math.exp(-by / drag.height), 0);
      } else {
        onSet(shiftRange(drag.range, by / drag.height));
      }
    }
  }

  function onClick(event: MouseEvent): void {
    // A drag ends in a click too; only a press that stayed put opens the fields.
    if (event.detail === 0 || drag === null || !drag.moved) {
      void open();
    }
    drag = null;
  }

  function onKeydown(event: KeyboardEvent): void {
    const range = read();
    if (range === null) {
      return;
    }
    if (event.key === "ArrowUp" || event.key === "ArrowDown") {
      const by = event.key === "ArrowUp" ? 0.1 : -0.1;
      if (fromZero) {
        zoom(range, 1 + by, 0);
      } else {
        onSet(shiftRange(range, by));
      }
    } else if (event.key === "+" || event.key === "-") {
      zoom(range, event.key === "+" ? 0.8 : 1.25, 0.5);
    } else {
      return;
    }
    event.preventDefault();
    event.stopPropagation();
  }

  /** Escape closes the fields only: a panel open behind them stays. */
  function onFieldsKeydown(event: KeyboardEvent): void {
    if (event.key === "Escape") {
      event.stopPropagation();
      close();
    }
  }
</script>

<button
  bind:this={handle}
  type="button"
  class="axis-handle {side}"
  style:width="{width}px"
  aria-label="{name} axis range"
    aria-expanded={shown}
  title="{name}: click to set the range, wheel to zoom, drag to move"
  onwheel={onWheel}
  onpointerdown={onPointerDown}
  onpointermove={onPointerMove}
  onpointercancel={() => (drag = null)}
  onclick={onClick}
  onkeydown={onKeydown}
  oncontextmenu={onContextMenu}
></button>
<Menu bind:this={menu} label="{name} axis actions" />
{#if shown}
  <!-- svelte-ignore a11y_no_noninteractive_element_interactions -->
  <form class="axis-fields {side}" style:--offset="{width}px" aria-label="{name} range" onsubmit={apply} onkeydown={onFieldsKeydown}>
    {#if !fromZero}
      <label>Min <input bind:this={first} bind:value={low} inputmode="decimal" aria-invalid={invalid} /> <span>{unit}</span></label>
      <label>Max <input bind:value={high} inputmode="decimal" aria-invalid={invalid} /> <span>{unit}</span></label>
    {:else}
      <label>Max <input bind:this={first} bind:value={high} inputmode="decimal" aria-invalid={invalid} /> <span>{unit}</span></label>
    {/if}
    {#if invalid}
      <small role="alert">{fromZero ? "A number above 0." : "Two numbers, the minimum below the maximum."}</small>
    {/if}
    <span class="row">
      <button type="submit">Set</button>
      <button type="button" title="Fit the range to the sweep on screen and keep it" onclick={() => { onFit(); close(); }}>Fit once</button>
      {#if onAuto !== undefined}
        <button type="button" title="Fit every sweep" onclick={() => { onAuto(); close(); }}>Auto</button>
      {/if}
      <button type="button" title="Back to the default range" onclick={() => { onReset(); close(); }}>Reset</button>
      <button type="button" aria-label="Close the range fields" onclick={close}>×</button>
    </span>
  </form>
{/if}

<style>
  .axis-handle {
    position: absolute;
    top: 0;
    bottom: 0;
    z-index: 2;
    padding: 0;
    border: none;
    border-radius: 0;
    background: transparent;
    box-shadow: none;
    cursor: ns-resize;
    touch-action: none;
  }
  .axis-handle:hover,
  .axis-handle:focus-visible {
    background: color-mix(in srgb, var(--accent) 12%, transparent);
  }
  .axis-handle.left {
    left: 0;
  }
  .axis-handle.right {
    right: 0;
  }
  .axis-fields {
    position: absolute;
    top: 0;
    z-index: 15;
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
    padding: 0.4rem;
    background: var(--surface);
    color: var(--text);
    border: var(--border-w) solid var(--accent);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    font-size: 0.85rem;
  }
  .axis-fields.left {
    left: var(--offset);
  }
  .axis-fields.right {
    right: var(--offset);
  }
  .axis-fields label {
    display: flex;
    align-items: center;
    gap: 0.4rem;
  }
  .axis-fields label input {
    width: 7rem;
    margin-left: auto;
  }
  .axis-fields label span {
    min-width: 2.5rem;
  }
  .row {
    display: flex;
    gap: 0.25rem;
  }
  .row button {
    padding: 0.1rem 0.4rem;
  }
</style>
