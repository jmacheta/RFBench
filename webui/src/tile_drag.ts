/** How far the pointer goes before a press on a title bar or a tab becomes a drag, in CSS pixels. */
const drag_start = 5;

export interface DragHandlers {
  move: (x: number, y: number) => void;
  drop: (x: number, y: number) => void;
  end: () => void; // after a drop, and when the drag is given up
}

/**
 * Follows a press that may become a drag. A press on a control of the bar, other than one marked `data-drag`, stays that
 * control's. Escape, a lost pointer and a window that loses the focus give the drag up; a drag that happened swallows the
 * click its release makes.
 *
 * @param event the pointerdown
 * @param handlers what the drag does
 */
export function followDrag(event: PointerEvent, handlers: DragHandlers): void {
  const control = event.target instanceof Element ? event.target.closest("button, select, input, label, [popover], [role=listbox]") : null;
  if (event.button !== 0 || (control !== null && !control.hasAttribute("data-drag"))) {
    return;
  }
  const { pointerId, clientX, clientY } = event;
  let dragging = false;
  const swallow = (click: Event): void => click.stopImmediatePropagation();
  const stop = (): void => {
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", up);
    window.removeEventListener("pointercancel", cancel);
    window.removeEventListener("blur", cancel);
    window.removeEventListener("keydown", key, true);
    if (dragging) {
      window.addEventListener("click", swallow, { capture: true, once: true });
      // A release outside the pressed element makes no click: the swallower must not take the next one.
      setTimeout(() => window.removeEventListener("click", swallow, true));
      handlers.end();
    }
  };
  const move = (to: PointerEvent): void => {
    if (to.pointerId !== pointerId) {
      return;
    }
    dragging ||= Math.hypot(to.clientX - clientX, to.clientY - clientY) >= drag_start;
    if (dragging) {
      handlers.move(to.clientX, to.clientY);
    }
  };
  const up = (to: PointerEvent): void => {
    if (to.pointerId !== pointerId) {
      return;
    }
    if (dragging) {
      handlers.drop(to.clientX, to.clientY);
    }
    stop();
  };
  const cancel = (): void => stop();
  const key = (press: KeyboardEvent): void => {
    if (press.key === "Escape" && dragging) {
      press.preventDefault();
      press.stopImmediatePropagation(); // the panel over the plots stays
      stop();
    }
  };
  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", up);
  window.addEventListener("pointercancel", cancel);
  window.addEventListener("blur", cancel);
  window.addEventListener("keydown", key, true);
}
