/**
 * Makes everything under an element inert except the elements marked `data-offline` and the ones that hold them: those
 * work without the server.
 *
 * @param element the element whose descendants are frozen
 */
export function freeze(element: Element): void {
  for (const child of element.children) {
    if (child.matches("[data-offline]")) {
      continue;
    }
    if (child.querySelector("[data-offline]") !== null) {
      freeze(child);
    } else {
      (child as HTMLElement).inert = true;
    }
  }
}
