import type uPlot from "uplot";
import { drawLineNames } from "./cursor_tags";
import { levelText } from "./format";
import type { MeasurementArt } from "./measurement";
import { isLeftOut, pixelRatio } from "./picture_mode";
import { cssColor, drawFailing, failingPoints, limitColor, plot_font, type PlotMarker, type PlotPoint, type PlotSeries } from "./plot";

/** The failing runs of the limit lines, over their traces. */
export function drawLimits(u: uPlot, xs: Float64Array, failed: PlotSeries[]): void {
  const ctx = u.ctx;
  ctx.save();
  ctx.beginPath();
  ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
  ctx.clip();
  for (const series of failed) {
    const at = (index: number): [number, number] => [u.valToPos(xs[index], "x", true), u.valToPos(series.values[index], "y", true)];
    drawFailing(ctx, at, failingPoints(xs, series.values, series.failing!), pixelRatio());
  }
  ctx.restore();
}

export function drawArt(u: uPlot, art: MeasurementArt | null | undefined): void {
  if (art === undefined || art === null) {
    return;
  }
  const ctx = u.ctx;
  const ratio = pixelRatio();
  ctx.save();
  ctx.beginPath();
  ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
  ctx.clip();
  const trace = cssColor("--uplot-trace-1", "#0057b8");
  ctx.globalAlpha = 0.12;
  ctx.fillStyle = trace;
  for (const band of art.bands) {
    const from = u.valToPos(band.from, "x", true);
    const to = u.valToPos(band.to, "x", true);
    if (!Number.isFinite(from) || !Number.isFinite(to)) {
      continue;
    }
    ctx.fillRect(Math.min(from, to), u.bbox.top, Math.abs(to - from), u.bbox.height);
  }
  ctx.globalAlpha = 1;
  ctx.strokeStyle = cssColor("--uplot-axis", "#5a6068");
  ctx.lineWidth = ratio;
  for (const line of art.lines) {
    const x = u.valToPos(line.x, "x", true);
    if (!Number.isFinite(x)) {
      continue;
    }
    ctx.beginPath();
    ctx.moveTo(x, u.bbox.top);
    ctx.lineTo(x, u.bbox.top + u.bbox.height);
    ctx.stroke();
  }
  for (const hline of art.hlines ?? []) {
    const y = u.valToPos(hline.y, "y", true);
    if (!Number.isFinite(y)) {
      continue;
    }
    ctx.beginPath();
    if (hline.dashed === true) {
      ctx.setLineDash([4 * ratio, 4 * ratio]);
    }
    ctx.moveTo(u.bbox.left, y);
    ctx.lineTo(u.bbox.left + u.bbox.width, y);
    ctx.stroke();
    ctx.setLineDash([]);
  }
  for (const segment of art.segments ?? []) {
    const from = u.valToPos(segment.from, "x", true);
    const to = u.valToPos(segment.to, "x", true);
    const y = u.valToPos(segment.y, "y", true);
    const end = u.valToPos(segment.y2 ?? segment.y, "y", true);
    if (![from, to, y, end].every(Number.isFinite)) {
      continue;
    }
    ctx.strokeStyle = limitColor(segment.state);
    // thicker where over: not by colour alone
    ctx.lineWidth = (segment.state === "fail" ? 3.5 : 2) * ratio;
    ctx.beginPath();
    ctx.setLineDash(segment.dashed === true ? [6 * ratio, 4 * ratio] : []);
    ctx.moveTo(from, y);
    ctx.lineTo(to, end);
    ctx.stroke();
    if (segment.label !== undefined) {
      ctx.font = `${11 * ratio}px ${plot_font}`;
      ctx.textAlign = "right";
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillText(segment.label, Math.min(to, u.bbox.left + u.bbox.width) - 2 * ratio, end + 13 * ratio);
    }
  }
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "center";
  ctx.lineJoin = "round";
  ctx.lineWidth = 3 * ratio;
  for (const mark of art.marks) {
    const x = u.valToPos(mark.x, "x", true);
    const y = u.valToPos(mark.y, "y", true);
    if (!Number.isFinite(x) || !Number.isFinite(y)) {
      continue;
    }
    const size = 3.5 * ratio;
    ctx.beginPath();
    ctx.moveTo(x, y - size);
    ctx.lineTo(x + size, y);
    ctx.lineTo(x, y + size);
    ctx.lineTo(x - size, y);
    ctx.closePath();
    ctx.fillStyle = trace;
    ctx.fill();
    // A halo of the background keeps the trace line from crossing the name.
    ctx.strokeStyle = cssColor("--bg", "#ffffff");
    ctx.strokeText(mark.label, x, y - 6 * ratio - size);
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.fillText(mark.label, x, y - 6 * ratio - size);
  }
  ctx.restore();
}

export function drawDisplayLine(u: uPlot, level: number | undefined, text: (level: number) => string): void {
  const y = level === undefined ? NaN : u.valToPos(level, "y", true);
  const { left, top, width, height } = u.bbox;
  if (level === undefined || !(y >= top && y <= top + height)) {
    return;
  }
  const ctx = u.ctx;
  const ratio = pixelRatio();
  ctx.save();
  ctx.strokeStyle = ctx.fillStyle = cssColor("--accent", "#0057b8");
  ctx.lineWidth = ratio;
  ctx.beginPath();
  ctx.moveTo(left, y);
  ctx.lineTo(left + width, y);
  ctx.stroke();
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "left";
  const below = y - top < 16 * ratio;
  ctx.textBaseline = below ? "top" : "bottom";
  ctx.fillText(text(level), left + 4 * ratio, y + (below ? 3 : -2) * ratio);
  ctx.restore();
}

export function drawPoints(u: uPlot, points: PlotPoint[]): void {
  const ctx = u.ctx;
  const ratio = pixelRatio();
  const size = 5 * ratio;
  ctx.save();
  ctx.lineWidth = 2 * ratio;
  for (const point of points) {
    const x = u.valToPos(point.x, "x", true);
    const y = u.valToPos(point.y, "y", true);
    if (x < u.bbox.left || x > u.bbox.left + u.bbox.width || y < u.bbox.top || y > u.bbox.top + u.bbox.height) {
      continue;
    }
    const fail = point.fail === true ? cssColor("--danger", "#b3261e") : null;
    ctx.beginPath();
    if (point.final || point.shape === "diamond") {
      ctx.moveTo(x, y - size);
      ctx.lineTo(x + size, y);
      ctx.lineTo(x, y + size);
      ctx.lineTo(x - size, y);
      ctx.closePath();
      if (point.final) {
        ctx.fillStyle = fail ?? cssColor(`--uplot-trace-${point.color}`, "#0057b8");
        ctx.fill();
        ctx.lineWidth = ratio;
      } else {
        ctx.lineWidth = 2 * ratio;
      }
    } else {
      ctx.moveTo(x - size, y - size);
      ctx.lineTo(x + size, y + size);
      ctx.moveTo(x - size, y + size);
      ctx.lineTo(x + size, y - size);
      ctx.lineWidth = 2 * ratio;
    }
    ctx.strokeStyle = fail ?? cssColor("--text", "#1b1f24");
    ctx.stroke();
  }
  ctx.restore();
}

/** false for a position beside the plot area, and for none. */
const inside = (u: uPlot, cx: number): boolean => cx >= u.bbox.left && cx <= u.bbox.left + u.bbox.width;

export function drawMarkers(u: uPlot, markers: PlotMarker[], memoryNames: { name: string; x: number; y: number }[]): void {
  const ctx = u.ctx;
  const ratio = pixelRatio();
  ctx.save();
  ctx.fillStyle = cssColor("--text", "#1b1f24");
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "center";
  ctx.textBaseline = "alphabetic";
  drawLineNames(u, memoryNames);
  for (const marker of markers) {
    if (isLeftOut(marker.id)) {
      continue;
    }
    const cx = u.valToPos(marker.x, "x", true);
    const cy = u.valToPos(marker.y, "y", true);
    if (!inside(u, cx) || !Number.isFinite(cy)) {
      continue;
    }
    const size = 5 * ratio;
    if (marker.left !== undefined && marker.right !== undefined) {
      const left = u.valToPos(marker.left, "x", true);
      const right = u.valToPos(marker.right, "x", true);
      ctx.fillRect(left, cy - ratio, Math.max(right - left, ratio), 2 * ratio);
      ctx.fillRect(left - ratio, cy - size, 2 * ratio, 2 * size);
      ctx.fillRect(right - ratio, cy - size, 2 * ratio, 2 * size);
      ctx.textAlign = "left";
      ctx.fillText(marker.id, right + 2 * size, cy + 4 * ratio);
      ctx.textAlign = "center";
      continue;
    }
    ctx.beginPath();
    ctx.moveTo(cx, cy - 2 * ratio);
    ctx.lineTo(cx - size, cy - 2 * ratio - 1.6 * size);
    ctx.lineTo(cx + size, cy - 2 * ratio - 1.6 * size);
    ctx.closePath();
    ctx.fill();
    ctx.fillText(marker.id, cx, cy - 7 * ratio - 1.6 * size);
    if (marker.noise !== undefined) {
      ctx.fillText(levelText(marker.noise, marker.noise_unit ?? ""), cx, cy + 12 * ratio);
    }
  }
  ctx.restore();
}
