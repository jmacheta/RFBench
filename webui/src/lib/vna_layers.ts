import type uPlot from "uplot";
import { drawLineNames } from "./cursor_tags";
import { drawingPicture, isLeftOut, pixelRatio } from "./picture_mode";
import { cssColor, drawFailing, failingPoints, limitColor, limitStroke, plot_font } from "./plot";
import type { VnaScene } from "./vna_scene";

export function drawLimitArt(u: uPlot, { limitArt, rippleArt, xValues }: VnaScene): void {
  const ctx = u.ctx;
  const ratio = pixelRatio();
  const colorOf = (passed: boolean | null): string => limitColor(passed === null ? null : passed ? "pass" : "fail");
  ctx.save();
  ctx.beginPath();
  ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
  ctx.clip();
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "center";
  ctx.textBaseline = "top";
  ctx.lineWidth = ratio;
  for (const table of rippleArt) {
    for (const band of table.bands) {
      const x1 = u.valToPos(band.from, "x", true);
      const x2 = u.valToPos(band.to, "x", true);
      if (!Number.isFinite(x1) || !Number.isFinite(x2)) {
        continue;
      }
      ctx.fillStyle = `${colorOf(band.passed)}24`; // ~14 %
      ctx.fillRect(x1, u.bbox.top, x2 - x1, u.bbox.height);
      ctx.strokeStyle = colorOf(band.passed);
      ctx.setLineDash([4 * ratio, 4 * ratio]);
      ctx.beginPath();
      ctx.moveTo(x1, u.bbox.top);
      ctx.lineTo(x1, u.bbox.top + u.bbox.height);
      ctx.moveTo(x2, u.bbox.top);
      ctx.lineTo(x2, u.bbox.top + u.bbox.height);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillText(table.label, (x1 + x2) / 2, u.bbox.top + 2 * ratio);
    }
  }
  ctx.setLineDash([4 * ratio, 4 * ratio]);
  ctx.lineWidth = 2 * ratio;
  for (const line of limitArt) {
    ctx.strokeStyle = limitStroke(u, line.pieces);
    ctx.beginPath();
    let open = false;
    for (let index = 0; index < line.values.length && index < xValues.length; ++index) {
      const value = line.values[index];
      if (!Number.isFinite(value)) {
        open = false;
        continue;
      }
      const cx = u.valToPos(xValues[index], "x", true);
      const cy = u.valToPos(value, "y", true);
      if (open) {
        ctx.lineTo(cx, cy);
      } else {
        ctx.moveTo(cx, cy);
        open = true;
      }
    }
    ctx.stroke();
    if (line.failing !== undefined) {
      const at = (index: number): [number, number] => [u.valToPos(xValues[index], "x", true), u.valToPos(line.values[index], "y", true)];
      drawFailing(ctx, at, failingPoints(xValues, line.values, line.failing), ratio);
    }
  }
  ctx.restore();
}

/** The gate and the faults of a time domain view; `low` keeps the labels below the badges. */
export function drawTimeArt(u: uPlot, { gateArt, faultArt }: VnaScene, low: boolean): void {
  const ctx = u.ctx;
  const ratio = pixelRatio();
  ctx.save();
  ctx.beginPath();
  ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
  ctx.clip();
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "center";
  ctx.textBaseline = "top";
  ctx.lineWidth = ratio;
  const warn = cssColor("--warn", "#8a5a00");
  if (gateArt !== null) {
    const x1 = u.valToPos(gateArt.start, "x", true);
    const x2 = u.valToPos(gateArt.stop, "x", true);
    if (Number.isFinite(x1) && Number.isFinite(x2)) {
      const color = gateArt.notch ? warn : cssColor("--accent", "#0b5cd6");
      ctx.fillStyle = `${color}24`; // ~14 %
      ctx.fillRect(Math.min(x1, x2), u.bbox.top, Math.abs(x2 - x1), u.bbox.height);
      ctx.strokeStyle = color;
      ctx.beginPath();
      ctx.moveTo(x1, u.bbox.top);
      ctx.lineTo(x1, u.bbox.top + u.bbox.height);
      ctx.moveTo(x2, u.bbox.top);
      ctx.lineTo(x2, u.bbox.top + u.bbox.height);
      ctx.stroke();
    }
  }
  ctx.strokeStyle = warn;
  ctx.setLineDash([3 * ratio, 3 * ratio]);
  // Labels of close faults would overlap: each takes the first row where it fits, below the badges.
  const placed: { row: number; x1: number; x2: number }[] = [];
  const rowStep = 13 * ratio;
  const rowTop = u.bbox.top + (low ? 26 : 14) * ratio;
  for (const fault of faultArt) {
    const cx = u.valToPos(fault.x, "x", true);
    if (!Number.isFinite(cx)) {
      continue;
    }
    ctx.beginPath();
    ctx.moveTo(cx, u.bbox.top);
    ctx.lineTo(cx, u.bbox.top + u.bbox.height);
    ctx.stroke();
    const half = ctx.measureText(fault.label).width / 2;
    const right = u.bbox.left + u.bbox.width;
    const lx = Math.min(Math.max(cx, u.bbox.left + half + 2 * ratio), right - half - 2 * ratio);
    const x1 = lx - half;
    const x2 = lx + half;
    let row = 0;
    while (placed.some((mark) => mark.row === row && x1 < mark.x2 && x2 > mark.x1)) {
      ++row;
    }
    placed.push({ row, x1, x2 });
    const ty = rowTop + row * rowStep;
    ctx.fillStyle = cssColor("--surface", "#ffffff");
    ctx.globalAlpha = 0.85;
    ctx.fillRect(x1 - 2 * ratio, ty - 1 * ratio, x2 - x1 + 4 * ratio, 12 * ratio);
    ctx.globalAlpha = 1;
    ctx.fillStyle = cssColor("--text", "#1b1f24");
    ctx.fillText(fault.label, lx, ty);
  }
  ctx.setLineDash([]);
  ctx.restore();
}

/** `corner` is the readout box: a name under it moves below. */
export function drawMarkerLines(u: uPlot, { markerPoints, memoryNames }: VnaScene, corner: Element | null | undefined): void {
  const ctx = u.ctx;
  const ratio = pixelRatio();
  ctx.save();
  ctx.strokeStyle = cssColor("--uplot-axis", "#5a6068");
  ctx.fillStyle = cssColor("--text", "#1b1f24");
  ctx.font = `${11 * ratio}px ${plot_font}`;
  ctx.textAlign = "center";
  ctx.textBaseline = "top";
  drawLineNames(u, memoryNames);
  const canvas = ctx.canvas.getBoundingClientRect();
  const box = drawingPicture() ? undefined : corner?.getBoundingClientRect();
  for (const marker of markerPoints) {
    const cx = u.valToPos(marker.x, "x", true);
    if (isLeftOut(marker.id) || !Number.isFinite(cx) || cx < u.bbox.left || cx > u.bbox.left + u.bbox.width) {
      continue;
    }
    ctx.beginPath();
    ctx.moveTo(cx, u.bbox.top);
    ctx.lineTo(cx, u.bbox.top + u.bbox.height);
    ctx.stroke();
    const half = ctx.measureText(marker.id).width / 2;
    const beside = half + 3 * ratio;
    const nx = cx + (cx + beside + half > u.bbox.left + u.bbox.width ? -beside : beside);
    const under = box !== undefined && nx + half > (box.left - canvas.left) * ratio && nx - half < (box.right - canvas.left) * ratio;
    ctx.fillText(marker.id, nx, under ? (box.bottom - canvas.top + 2) * ratio : u.bbox.top + 2 * ratio);
  }
  ctx.restore();
}
