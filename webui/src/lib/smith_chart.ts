import { spreadTags, tag_height } from "./cursor_tags";
import { numberText } from "./format";
import { isLeftOut } from "./picture_mode";
import { cssColor, plot_font, prepareCanvas } from "./plot";
import { memoryDash, type DrawnMemory } from "./traces";
import { gammaOf, reactanceCircle, resistanceCircle, smith_grid } from "./vna";

// CSS pixels, for the labels at the rim
const label_margin = 26;

export function geometry(width: number, height: number): { cx: number; cy: number; radius: number } {
  // the labels at the sides are wider than high
  return { cx: width / 2, cy: height / 2, radius: Math.max(10, Math.min(width / 2 - 2 * label_margin, height / 2 - label_margin)) };
}

export interface PlaneLine {
  id: number;
  name: string;
  values: Float32Array;
  stored: DrawnMemory | null;
}

export interface Plane {
  lines: PlaneLine[];
  dots: { id: string; re: number; im: number }[];
  area: { width: number; height: number };
  smith: boolean;
  /** the point under the cursor, -1 none */
  marked: number;
  /** the radius of the chart */
  top: number;
  z0: number;
}

/** re and im back to back. */
export function tracePath(ctx: Pick<CanvasRenderingContext2D, "moveTo" | "lineTo">, values: ArrayLike<number>, cx: number, cy: number, unit: number): void {
  let open = false;
  for (let index = 0; index + 1 < values.length; index += 2) {
    const [x, y] = [cx + values[index] * unit, cy - values[index + 1] * unit];
    if (!Number.isFinite(x + y)) {
      open = false;
    } else if (open) {
      ctx.lineTo(x, y);
    } else {
      ctx.moveTo(x, y);
      open = true;
    }
  }
}

/** One canvas pixel per device pixel, drawn in CSS pixels. */
export function drawPlane(el: HTMLCanvasElement, { lines, dots, area, smith, marked, top, z0 }: Plane): void {
  const ctx = prepareCanvas(el, area);
  if (ctx === null) {
    return;
  }
  const { cx, cy, radius } = geometry(area.width, area.height);
  const grid = cssColor("--uplot-grid", "#c9ccd2");
  const axis = cssColor("--uplot-axis", "#5a6068");
  ctx.font = `11px ${plot_font}`;
  ctx.lineWidth = 1;
  const circle = (x: number, y: number, r: number): void => {
    ctx.beginPath();
    ctx.arc(x, y, r, 0, 2 * Math.PI);
    ctx.stroke();
  };
  ctx.save();
  ctx.beginPath();
  ctx.arc(cx, cy, radius, 0, 2 * Math.PI);
  ctx.clip();
  ctx.strokeStyle = grid;
  if (smith) {
    for (const r of smith_grid) {
      const c = resistanceCircle(r);
      circle(cx + c.cx * radius, cy - c.cy * radius, c.radius * radius);
    }
    for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
      const c = reactanceCircle(x);
      circle(cx + c.cx * radius, cy - c.cy * radius, c.radius * radius);
    }
  } else {
    for (const r of [0.2, 0.4, 0.6, 0.8]) {
      circle(cx, cy, r * radius);
    }
    for (let angle = 0; angle < 180; angle += 30) {
      const dx = Math.cos((angle * Math.PI) / 180) * radius;
      const dy = Math.sin((angle * Math.PI) / 180) * radius;
      ctx.beginPath();
      ctx.moveTo(cx - dx, cy + dy);
      ctx.lineTo(cx + dx, cy - dy);
      ctx.stroke();
    }
  }
  ctx.beginPath();
  ctx.moveTo(cx - radius, cy);
  ctx.lineTo(cx + radius, cy);
  ctx.stroke();
  ctx.restore();
  ctx.strokeStyle = axis;
  circle(cx, cy, radius);
  ctx.fillStyle = axis;
  if (smith) {
    ctx.textAlign = "center";
    ctx.textBaseline = "bottom";
    for (const r of [0, ...smith_grid]) {
      const g = gammaOf(r, 0);
      ctx.fillText(numberText(Number((r * z0).toPrecision(4))), cx + g.re * radius + (r === 0 ? 8 : 0), cy - 2);
    }
    ctx.textBaseline = "middle";
    for (const x of smith_grid.flatMap((entry) => [entry, -entry])) {
      const g = gammaOf(0, x);
      ctx.textAlign = g.re > 0.1 ? "left" : g.re < -0.1 ? "right" : "center";
      ctx.fillText(`${x > 0 ? "+" : "−"}j${numberText(Number((Math.abs(x) * z0).toPrecision(4)))}`, cx + g.re * (radius + 6), cy - g.im * (radius + 8));
    }
  } else {
    ctx.textAlign = "center";
    ctx.textBaseline = "bottom";
    for (const r of [0.2, 0.4, 0.6, 0.8]) {
      ctx.fillText(numberText(+(r * top).toPrecision(3)), cx + r * radius - 8, cy - 2);
    }
    ctx.textBaseline = "middle";
    for (let angle = -150; angle <= 180; angle += 30) {
      const a = (angle * Math.PI) / 180;
      ctx.textAlign = Math.abs(Math.cos(a)) < 0.1 ? "center" : Math.cos(a) > 0 ? "left" : "right";
      ctx.fillText(`${angle}°`, cx + Math.cos(a) * (radius + 5), cy - Math.sin(a) * (radius + 8));
    }
  }
  el.dataset.points = "0";
  el.dataset.radius = String(top);
  el.dataset.clip = "";
  const trace = lines.find((line) => line.stored === null)?.values ?? new Float32Array(0);
  const drawn = lines.filter((line) => line.values.length >= 2);
  if (drawn.length === 0) {
    return;
  }
  // What the radius cuts off is marked in the corner.
  const unit = radius / top;
  let beyond = false;
  for (const line of smith ? [] : drawn) {
    for (let index = 0; index + 1 < line.values.length; index += 2) {
      beyond ||= Math.hypot(line.values[index], line.values[index + 1]) > top * (1 + 1e-6);
    }
  }
  ctx.save();
  if (beyond) {
    el.dataset.clip = "above";
    ctx.fillStyle = axis;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("▲ outside the range", 4, 4);
    ctx.beginPath();
    ctx.arc(cx, cy, radius, 0, 2 * Math.PI);
    ctx.clip();
  }
  ctx.lineWidth = 1.5;
  const starts: { name: string; color: string; x: number; y: number }[] = [];
  for (const line of drawn) {
    const [x0, y0] = [cx + line.values[0] * unit, cy - line.values[1] * unit];
    const color = cssColor(`--uplot-trace-${line.id}`, "#0057b8");
    ctx.strokeStyle = ctx.fillStyle = color;
    ctx.setLineDash(line.stored === null ? [] : memoryDash(line.stored.slot));
    ctx.beginPath();
    tracePath(ctx, line.values, cx, cy, unit);
    ctx.stroke();
    ctx.setLineDash([]);
    if (line.stored === null) {
      // The first point shows the direction of the trace.
      ctx.beginPath();
      ctx.arc(x0, y0, 3, 0, 2 * Math.PI);
      ctx.fill();
    }
    if (Number.isFinite(x0 + y0)) {
      starts.push({ name: line.name, color, x: x0 + 4, y: y0 - 4 - tag_height });
    }
  }
  const tops = spreadTags(starts.map(({ y }) => y), area.height);
  ctx.textAlign = "left";
  ctx.textBaseline = "bottom";
  for (const [at, { name, color, x }] of starts.length > 1 ? starts.entries() : []) {
    ctx.fillStyle = color;
    ctx.fillText(name, x, tops[at] + tag_height);
  }
  if (marked >= 0 && marked < trace.length / 2) {
    ctx.strokeStyle = axis;
    circle(cx + trace[2 * marked] * unit, cy - trace[2 * marked + 1] * unit, 5);
  }
  ctx.strokeStyle = cssColor("--accent", "#0057b8");
  ctx.lineWidth = 1.5;
  for (const dot of dots.filter(({ id }) => !isLeftOut(id))) {
    const [x, y] = [cx + dot.re * unit, cy - dot.im * unit];
    circle(x, y, 4);
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.textAlign = "left";
    ctx.textBaseline = "bottom";
    ctx.fillText(dot.id, x + 6, y - 3);
  }
  ctx.restore();
  el.dataset.points = String(trace.length / 2);
}
