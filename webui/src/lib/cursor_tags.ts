import type uPlot from "uplot";

export interface CursorTexts {
  x: string;
  y: string;
  y2?: string;
}

/** The values under the cursor, on the axes at the ends of its lines. */
export function cursorTags(texts: (u: uPlot, left: number, top: number) => CursorTexts): uPlot.Plugin {
  const tags = {} as Record<keyof CursorTexts, HTMLElement>;
  return {
    hooks: {
      init: (u) => {
        for (const side of ["x", "y", "y2"] as const) {
          tags[side] = document.createElement("div");
          tags[side].className = `cursor-tag ${side}`;
          tags[side].hidden = true;
          u.over.append(tags[side]);
        }
      },
      setCursor: (u) => {
        const { left = -1, top = -1 } = u.cursor;
        const shown: Partial<CursorTexts> = left < 0 || top < 0 ? {} : texts(u, left, top);
        for (const side of ["x", "y", "y2"] as const) {
          tags[side].hidden = shown[side] === undefined;
          tags[side].textContent = shown[side] ?? "";
        }
        tags.x.style.left = `${left}px`;
        tags.y.style.top = tags.y2.style.top = `${top}px`;
      },
    },
  };
}
