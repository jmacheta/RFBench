import { drawingPicture, pixelRatio } from "./picture_mode";
import type uPlot from "uplot";


export interface CursorTexts {
  x: string;
  y: string;
  y2?: string;
}

export interface TraceValues {
  /** null: this series shows no value */
  text: (u: uPlot, series: number, value: number) => string | null;
  /** Where several points share a pixel, the highest counts: a peak is never missed. */
  highest?: boolean;
}

export const tag_height = 17;

/** Tops that keep the order and do not overlap, as close to the wanted ones as the height allows. */
export function spreadTags(wanted: number[], height: number): number[] {
  const order = wanted.map((_, index) => index).sort((a, b) => wanted[a] - wanted[b]);
  const tops = [...wanted];
  let free = 0;
  for (const index of order) {
    tops[index] = Math.max(wanted[index], free);
    free = tops[index] + tag_height;
  }
  let limit = height - tag_height;
  for (const index of order.reverse()) {
    tops[index] = Math.min(tops[index], limit);
    limit = tops[index] - tag_height;
  }
  return tops;
}

/** At the end of their lines, one under the other where they would overlap. A picture names its lines at the edge. */
export function drawLineNames(u: uPlot, names: { name: string; x: number; y: number }[]): void {
  if (drawingPicture()) {
    return;
  }
  const ratio = pixelRatio();
  const seen = names
    .map(({ name, x, y }) => ({ name, x: u.valToPos(x, "x", true), y: u.valToPos(y, "y", true) }))
    .filter(({ x, y }) => Number.isFinite(x) && Number.isFinite(y));
  const tops = spreadTags(seen.map(({ y }) => (y - u.bbox.top) / ratio - tag_height), u.bbox.height / ratio);
  u.ctx.save();
  u.ctx.textAlign = "right";
  u.ctx.textBaseline = "top";
  seen.forEach(({ name, x }, at) => u.ctx.fillText(name, x, u.bbox.top + (tops[at] + 3) * ratio));
  u.ctx.restore();
}

/** The values under the cursor: on the axes at the ends of its lines, and each trace's beside the vertical one. */
export function cursorTags(texts: (u: uPlot, left: number, top: number) => CursorTexts, values: TraceValues): uPlot.Plugin {
  const tags = {} as Record<keyof CursorTexts, HTMLElement>;
  let points: HTMLElement[] = [];
  const add = (u: uPlot, name: string): HTMLElement => {
    const tag = document.createElement("div");
    tag.className = `cursor-tag ${name}`;
    tag.hidden = true;
    u.over.append(tag);
    return tag;
  };

  function pointAt(u: uPlot, series: number, left: number): number {
    const data = u.data[series];
    let best = u.posToIdx(left);
    if (values.highest === true) {
      const last = u.posToIdx(left + 1);
      for (let index = u.posToIdx(left - 1); index <= last; ++index) {
        if (Number(data[index] ?? NaN) > Number(data[best] ?? -Infinity)) {
          best = index;
        }
      }
    }
    return best;
  }

  return {
    hooks: {
      init: (u) => {
        for (const side of ["x", "y", "y2"] as const) {
          tags[side] = add(u, side);
        }
        points = u.series.slice(1).map(() => add(u, "point"));
      },
      setCursor: (u) => {
        const { left = -1, top = -1 } = u.cursor;
        const over = left >= 0 && top >= 0;
        const shown: Partial<CursorTexts> = over ? texts(u, left, top) : {};
        for (const side of ["x", "y", "y2"] as const) {
          tags[side].hidden = shown[side] === undefined;
          tags[side].textContent = shown[side] ?? "";
        }
        tags.x.style.left = `${left}px`;
        tags.y.style.top = tags.y2.style.top = `${top}px`;

        const width = u.over.clientWidth;
        const drawn: { tag: HTMLElement; top: number }[] = [];
        for (const [index, tag] of points.entries()) {
          const series = index + 1;
          const value = over ? u.data[series]?.[pointAt(u, series, left)] : undefined;
          const text = typeof value === "number" && Number.isFinite(value) ? values.text(u, series, value) : null;
          tag.hidden = text === null;
          if (text !== null && typeof value === "number") {
            tag.textContent = text;
            const stroke = u.series[series].stroke;
            tag.style.borderColor = String(typeof stroke === "function" ? stroke(u, series) : stroke);
            drawn.push({ tag, top: u.valToPos(value, u.series[series].scale ?? "y") - tag_height / 2 });
          }
        }
        const tops = spreadTags(drawn.map((one) => one.top), u.over.clientHeight);
        for (const [place, { tag }] of drawn.entries()) {
          tag.style.top = `${tops[place]}px`;
          const flip = left + 10 + tag.offsetWidth > width;
          tag.style.left = flip ? "" : `${left + 10}px`;
          tag.style.right = flip ? `${width - left + 10}px` : "";
        }
      },
    },
  };
}
