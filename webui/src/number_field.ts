/**
 * What every number field of the page does, whichever component draws it (`input[inputmode=decimal]`): a click into it
 * selects the whole value, the arrow keys and the wheel step it (Shift: ten times), and a text that is no number gives
 * way to the value before when the field is left.
 */

import { isQuantityText, stepText } from "./lib/format";

/** A burst of steps is one write. */
const step_settle_ms = 300;

const fieldOf = (event: Event): HTMLInputElement | null => (event.target instanceof HTMLInputElement && event.target.inputMode === "decimal" ? event.target : null);

/**
 * Adds the behaviour to a document.
 *
 * @param root the document
 */
export function numberFields(root: Document): void {
  let before = ""; // the focused field's text when it was entered
  let entered = false; // the press that is under way gave the field its focus
  let settle: ReturnType<typeof setTimeout> | undefined;
  let stepped: HTMLInputElement | null = null;

  const commit = (): void => {
    clearTimeout(settle);
    const field = stepped;
    stepped = null;
    field?.dispatchEvent(new Event("change", { bubbles: true }));
  };

  /** Steps a field; one that knows its values steps itself on the `step` event and prevents the default. */
  const step = (event: Event, up: boolean, coarse: boolean): void => {
    const field = fieldOf(event);
    if (field === null || field.readOnly || field.disabled) {
      return;
    }
    event.preventDefault();
    if (!field.dispatchEvent(new CustomEvent("step", { cancelable: true, detail: up ? 1 : -1 }))) {
      return;
    }
    const next = stepText(field.value, up, coarse, Number(field.dataset.step ?? 0));
    if (next === null) {
      return;
    }
    field.value = next;
    field.dispatchEvent(new Event("input", { bubbles: true }));
    stepped = field;
    clearTimeout(settle);
    settle = setTimeout(commit, step_settle_ms);
  };

  root.addEventListener("pointerdown", (event) => (entered = fieldOf(event) !== null && event.target !== root.activeElement), true);
  root.addEventListener("click", (event) => {
    const field = fieldOf(event);
    if (entered && field !== null && field.selectionStart === field.selectionEnd) {
      field.select();
    }
    entered = false;
  });
  root.addEventListener("focusin", (event) => (before = fieldOf(event)?.value ?? ""));
  root.addEventListener("focusout", (event) => {
    commit();
    const field = fieldOf(event);
    if (field !== null && field.dataset.revert === undefined && field.value.trim() !== "" && !isQuantityText(field.value)) {
      field.value = before;
      field.dispatchEvent(new Event("input", { bubbles: true }));
    }
  });
  root.addEventListener("keydown", (event) => {
    if ((event.key === "ArrowUp" || event.key === "ArrowDown") && !event.altKey && !event.ctrlKey && !event.metaKey && !event.defaultPrevented) {
      step(event, event.key === "ArrowUp", event.shiftKey);
    }
  });
  root.addEventListener(
    "wheel",
    (event) => {
      if (event.target === root.activeElement && !event.ctrlKey && event.deltaX + event.deltaY !== 0) {
        step(event, event.deltaX + event.deltaY < 0, event.shiftKey); // with Shift the wheel scrolls sideways
      }
    },
    { passive: false },
  );
}
