<script lang="ts">
  import { resizeSizes } from "./lib/layout";

  // The divider between two neighbours of a flex row or column: it drags with the pointer, moves with the arrow keys
  // and a double click or Enter sets the parts equal. The sizes are the weights of all the parent's parts.
  let {
    row,
    sizes,
    index,
    mins,
    label = "Resize",
    total = undefined,
    onSizes,
    onReset = () => onSizes(sizes.map(() => sizes.reduce((sum, size) => sum + size, 0) / sizes.length)),
  }: {
    row: boolean; // the parts lie side by side
    sizes: number[];
    index: number; // the part before the divider
    mins: [number, number]; // the smallest size of the part before and after it, in CSS pixels
    label?: string;
    total?: () => number; // the length the parts share; the parent's without its dividers by default
    onSizes: (sizes: number[]) => void;
    onReset?: () => void;
  } = $props();

  /** The share of a step of the keyboard, of the whole; Shift takes the larger one. */
  const key_step = 0.02;
  const key_step_large = 0.1;

  function sharedLength(handle: HTMLElement): number {
    if (total !== undefined) {
      return Math.max(1, total());
    }
    const parent = handle.parentElement as HTMLElement;
    let length = row ? parent.clientWidth : parent.clientHeight;
    for (const other of parent.querySelectorAll<HTMLElement>(":scope > .divider")) {
      length -= row ? other.offsetWidth : other.offsetHeight;
    }
    return Math.max(1, length);
  }

  const moved = (from: number[], delta: number, length: number): number[] => resizeSizes(from, index, delta, mins[0] / length, mins[1] / length);

  function startDrag(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    event.preventDefault();
    const handle = event.currentTarget as HTMLElement;
    const length = sharedLength(handle);
    const start = row ? event.clientX : event.clientY;
    const from = [...sizes];
    handle.setPointerCapture(event.pointerId);
    handle.classList.add("dragging");
    const move = (to: PointerEvent): void => {
      const by = (row ? to.clientX : to.clientY) - start;
      if (by !== 0) {
        onSizes(moved(from, by / length, length));
      }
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

  function onKeydown(event: KeyboardEvent): void {
    if (event.key === "Enter") {
      event.preventDefault();
      onReset();
      return;
    }
    const direction = event.key === (row ? "ArrowLeft" : "ArrowUp") ? -1 : event.key === (row ? "ArrowRight" : "ArrowDown") ? 1 : 0;
    if (direction === 0) {
      return;
    }
    event.preventDefault();
    onSizes(moved(sizes, direction * (event.shiftKey ? key_step_large : key_step), sharedLength(event.currentTarget as HTMLElement)));
  }
</script>

<!-- A focusable separator is the WAI-ARIA window splitter: it takes the arrow keys. -->
<!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
<div
  class="divider"
  class:row
  role="separator"
  tabindex="0"
  aria-orientation={row ? "vertical" : "horizontal"}
  aria-label={label}
  title="Drag to resize, double click for equal parts"
  onpointerdown={startDrag}
  ondblclick={() => onReset()}
  onkeydown={onKeydown}
></div>

<style>
  .divider {
    position: relative;
    flex: none;
    height: 6px;
    background: var(--bg);
    cursor: row-resize;
    touch-action: none;
  }
  .divider.row {
    height: auto;
    width: 6px;
    cursor: col-resize;
  }
  /* A finger needs more than the 6 px that show. */
  @media (pointer: coarse) {
    .divider::after {
      content: "";
      position: absolute;
      inset: -7px 0;
      z-index: 3;
    }
    .divider.row::after {
      inset: 0 -7px;
    }
  }
  .divider:hover,
  .divider:focus-visible,
  .divider:global(.dragging) {
    background: var(--accent);
    outline: none;
  }
</style>
