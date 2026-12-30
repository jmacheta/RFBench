<script lang="ts">
  import { resizeSizes } from "./lib/layout";

  let {
    row,
    sizes,
    index,
    mins,
    label = "Resize",
    resetText = "equal parts",
    total = undefined,
    onSizes,
    onReset = () => onSizes(sizes.map(() => sizes.reduce((sum, size) => sum + size, 0) / sizes.length)),
  }: {
    row: boolean;
    sizes: number[];
    index: number;
    mins: [number, number]; // of the part before and after, in CSS pixels
    label?: string;
    resetText?: string; // what a double click sets
    total?: () => number; // the parent's without its dividers by default
    onSizes: (sizes: number[]) => void;
    onReset?: () => void;
  } = $props();

  /** of the whole */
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
  aria-valuenow={Math.round((100 * sizes[index]) / (sizes[index] + sizes[index + 1]))}
  aria-valuemin={0}
  aria-valuemax={100}
  title="Drag to resize, double click for {resetText}"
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
