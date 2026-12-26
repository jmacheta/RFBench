/** A second, off-screen uPlot with the options of the one on screen, drawn at the picture's size. */

import uPlot from "uplot";
import { formatQuantity } from "./format";
import { axisScale, axisStyle, axisTitle, cssColor, isLeftOut, pictureScale, pixelRatio, plot_font, tickTexts } from "./plot";
import { plot_axis_size, plot_label_size, plot_padding_right } from "./waterfall";

/** Width over height on screen. */
export const aspectOf = (box: HTMLElement | null, around = { width: 0, height: 0 }): number =>
  box === null || box.clientHeight === 0 ? 2 : (box.clientWidth + around.width) / (box.clientHeight + around.height);

/** The axes of `imagePicture`. */
export const image_axes = { width: plot_axis_size + plot_label_size + plot_padding_right, height: 56 };

export interface EdgeName {
  name: string;
  color: string;
  values: ArrayLike<number | null | undefined>;
  scale?: "y" | "y2";
}

const edge_font = `600 11px ${plot_font}`;

/** For the longest name. */
function edgeRoom(names: EdgeName[]): number {
  const ctx = document.createElement("canvas").getContext("2d")!;
  ctx.font = edge_font;
  return Math.max(...names.map(({ name }) => ctx.measureText(name).width)) + 12;
}

/** Moved apart where they would overlap. */
function drawEdgeNames(u: uPlot, names: EdgeName[]): void {
  const ratio = pixelRatio();
  const xs = u.data[0] as ArrayLike<number>;
  const step = 12 * ratio;
  const top = u.bbox.top;
  const bottom = top + u.bbox.height;
  let last = xs.length - 1;
  while (last > 0 && xs[last] > (u.scales.x.max ?? Infinity)) {
    --last;
  }
  const placed = names
    .flatMap((entry) => {
      const value = entry.values[last];
      return typeof value === "number" && Number.isFinite(value) ? [{ ...entry, y: Math.min(bottom, Math.max(top, u.valToPos(value, entry.scale ?? "y", true))) }] : [];
    })
    .sort((a, b) => a.y - b.y);
  for (let at = 1; at < placed.length; ++at) {
    placed[at].y = Math.max(placed[at].y, placed[at - 1].y + step);
  }
  const over = placed.length === 0 ? 0 : Math.max(0, placed[placed.length - 1].y - bottom);
  const ctx = u.ctx;
  ctx.save();
  ctx.font = edge_font.replace("11", String(11 * ratio));
  ctx.textAlign = "left";
  ctx.textBaseline = "middle";
  for (const entry of placed) {
    ctx.fillStyle = entry.color;
    ctx.fillText(entry.name, u.bbox.left + u.bbox.width + 4 * ratio, entry.y - over);
  }
  ctx.restore();
}

/** To be called inside `inPicture`; takes the scales of `live` (a zoom, a held range). `keys` are those of the series, the first `edge` names too. */
export function plotPicture(make: (width: number, height: number) => uPlot.Options, data: uPlot.AlignedData, live: uPlot | null, size: { width: number; height: number }, edge: EdgeName[], keys: string[]): HTMLCanvasElement {
  const k = pictureScale();
  const names = edge.filter((_name, at) => at >= keys.length || !isLeftOut(keys[at]));
  const options = make(size.width * k, size.height * k);
  const [top, right, bottom, left] = (options.padding ?? [0, 0, 0, 0]).map((side) => (typeof side === "number" ? side * k : 0));
  const plot = new uPlot(
    {
      ...options,
      cursor: { show: false },
      padding: [top, right + (names.length > 0 ? (Math.max(0, edgeRoom(names) - plot_padding_right)) * k : 0), bottom, left],
      series: options.series.map((series, at) => ({ ...series, show: at === 0 || at > keys.length || !isLeftOut(keys[at - 1]), width: (series.width ?? 1) * k, points: { show: false }, ...(series.dash === undefined ? {} : { dash: series.dash.map((part) => part * k) }) })),
      hooks: { drawAxes: options.hooks?.drawAxes ?? [], draw: [...(options.hooks?.draw ?? []), (u: uPlot) => drawEdgeNames(u, names)] },
    },
    data,
  );
  // The batch draws at once: uPlot leaves its first drawing to a later task.
  plot.batch(() => {
    for (const [key, scale] of Object.entries(live?.scales ?? {})) {
      if (typeof scale.min === "number" && typeof scale.max === "number") {
        plot.setScale(key, { min: scale.min, max: scale.max });
      }
    }
  });
  const canvas = plot.ctx.canvas;
  plot.destroy();
  return canvas;
}

/** Round ages in s, each at the first row that old: the rows' times need not be even. */
export function ageTicks(ages: number[], room: number): { row: number; age: number }[] {
  const total = ages.length === 0 ? 0 : ages[ages.length - 1];
  if (!(total > 0)) {
    return ages.length === 0 ? [] : [{ row: 0, age: 0 }];
  }
  const raw = total / 5;
  const decade = 10 ** Math.floor(Math.log10(raw));
  const step = [1, 2, 5, 10].map((factor) => factor * decade).find((candidate) => candidate >= raw) ?? raw;
  const ticks: { row: number; age: number }[] = [];
  for (let count = 0; count * step <= total; ++count) {
    const row = ages.findIndex((age) => age >= count * step);
    if (ticks.length === 0 || row - ticks[ticks.length - 1].row >= room) {
      ticks.push({ row, age: +(count * step).toPrecision(6) });
    }
  }
  return ticks;
}

export interface RowImage {
  image: HTMLCanvasElement; // the newest row on top; only the first `ages.length` rows are drawn
  from: number;
  to: number;
  xUnit: string;
  ages: number[]; // of each row, in s
}

/** To be called inside `inPicture`. */
export function imagePicture(shown: RowImage, size: { width: number; height: number }): HTMLCanvasElement {
  const grid = null;
  const color = cssColor("--uplot-axis", "#5a6068");
  const scale = axisScale(Float64Array.of(shown.from, shown.to), shown.xUnit);
  const rows = shown.ages.length;
  const ticks = ageTicks(shown.ages, rows / 12);
  const unit = axisScale(Float64Array.of(0, shown.ages[rows - 1] ?? 0), "s");
  const make = (width: number, height: number): uPlot.Options => ({
    width,
    height,
    padding: [8, plot_padding_right, 0, 0],
    legend: { show: false },
    scales: { x: { time: false, range: () => [shown.from, shown.to] }, y: { dir: -1, range: () => [0, rows] } },
    series: [{}, {}],
    axes: [
      { ...axisStyle("x", grid, color), label: axisTitle(scale.unit), values: (_u, splits, _axis, _space, step) => tickTexts(splits.map((value) => value / scale.factor), step / scale.factor) },
      { ...axisStyle("y", grid, color), label: axisTitle(unit.unit, "Age"), splits: () => ticks.map((tick) => tick.row), values: () => ticks.map((tick) => formatQuantity(tick.age / unit.factor, "")) },
    ],
    hooks: {
      drawAxes: [
        (u) => {
          u.ctx.imageSmoothingEnabled = false;
          u.ctx.drawImage(shown.image, 0, 0, shown.image.width, rows, u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
          u.ctx.strokeStyle = color;
          u.ctx.lineWidth = pixelRatio();
          u.ctx.strokeRect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
        },
      ],
    },
  });
  return plotPicture(make, [[shown.from, shown.to], [0, 0].map(() => null)], null, size, [], []);
}
