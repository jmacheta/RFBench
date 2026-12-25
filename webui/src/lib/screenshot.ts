/**
 * The tile's PNG screenshot: the tile's plot canvases composed onto one canvas with a header line and the tile's DOM
 * texts — the provenance line, the waterfall's axis ends and colour-bar range, the badges and the readout corner — as
 * text lines under them, in the current theme's colours. DOM code; the e2e covers it.
 */

import { plot_font } from "./plot";

/**
 * The composed screenshot's metrics at a pixel ratio: the padding, the header's band, a text line and the gaps.
 *
 * @param scale the pixel ratio
 *
 * @return the metrics in pixels
 */
export function shotMetrics(scale: number): { pad: number; headerHeight: number; lineHeight: number; gap: number } {
  return { pad: Math.round(8 * scale), headerHeight: Math.round(22 * scale), lineHeight: Math.round(15 * scale), gap: Math.round(6 * scale) };
}

/**
 * The composed screenshot's layout: its size in pixels and where each canvas lands. The canvases stand at the left
 * edge under the header's band, a labelled one under a text line of its own, the text lines under them.
 *
 * @param sizes the canvases' on-screen sizes in pixels (their CSS size × the pixel ratio) and their labels, if any
 * @param scale the pixel ratio
 * @param textLines the number of text lines under the canvases
 *
 * @return the layout
 */
export function composeLayout(sizes: { w: number; h: number; label?: string }[], scale: number, textLines: number): { width: number; height: number; rects: { x: number; y: number; w: number; h: number }[] } {
  const { pad, headerHeight, lineHeight, gap } = shotMetrics(scale);
  // A tile without a canvas (before its first frame) still gets a usable picture: the header text needs room.
  let width = Math.round(320 * scale);
  let height = pad + headerHeight + gap + pad;
  const rects: { x: number; y: number; w: number; h: number }[] = [];
  let y = pad + headerHeight + gap;
  for (const size of sizes) {
    const label = size.label === undefined || size.label === "" ? 0 : lineHeight;
    y += label;
    height += label;
    rects.push({ x: 0, y, w: size.w, h: size.h });
    y += size.h + gap;
    height += size.h + gap;
    width = Math.max(width, size.w);
  }
  return { width, height: height + textLines * lineHeight, rects };
}

/**
 * Composes a tile's screenshot: its plot canvases stacked under a header line of the device, the stream and the UTC
 * time, each drawn at its on-screen size, with the tile's DOM texts — the provenance line, the waterfall's axis ends
 * and colour-bar range, the badges, the readout corner's marker rows and measurement lines — as text under them.
 *
 * @param tile the tile's section element
 * @param header the device's display name, the stream id and the frame's UTC time
 *
 * @return the PNG blob, or null when the canvas cannot be drawn
 */
export async function tilePngBlob(tile: HTMLElement, header: { device: string; stream: string; time: string }): Promise<Blob | null> {
  const canvases = [...tile.querySelectorAll("canvas")].filter((canvas) => canvas.width > 0 && canvas.height > 0);
  const scale = window.devicePixelRatio || 1;
  // A canvas goes in at its on-screen size: a stretched one — the waterfall's fixed-row backing — keeps the
  // proportions the tile shows instead of its backing store's.
  const sizes = canvases.map((canvas) => ({
    w: Math.round(canvas.clientWidth * scale),
    h: Math.round(canvas.clientHeight * scale),
    // A waterfall of several channels names each canvas above it.
    label: canvas.closest(".wf-block")?.querySelector(".wf-label")?.textContent?.trim() ?? "",
  }));
  const lines = shotLines(tile);
  const layout = composeLayout(sizes, scale, lines.length);
  const { pad, headerHeight, lineHeight, gap } = shotMetrics(scale);
  const out = document.createElement("canvas");
  out.width = layout.width;
  out.height = Math.max(1, layout.height);
  const context = out.getContext("2d");
  if (context === null) {
    return null;
  }
  const style = getComputedStyle(document.documentElement);
  const surface = style.getPropertyValue("--surface").trim() || "#ffffff";
  const textColor = style.getPropertyValue("--text").trim() || "#101418";
  context.fillStyle = surface;
  context.fillRect(0, 0, out.width, out.height);
  context.fillStyle = textColor;
  context.textBaseline = "top";
  const heading = `${header.device} · ${header.stream} · ${header.time}`;
  let headerSize = Math.round(14 * scale);
  context.font = `600 ${headerSize}px ${plot_font}`;
  const measured = context.measureText(heading).width;
  if (measured > out.width - 2 * pad) {
    // A long device name shrinks to fit the canvas instead of clipping at its edge.
    headerSize = Math.max(8, Math.floor((headerSize * (out.width - 2 * pad)) / measured));
    context.font = `600 ${headerSize}px ${plot_font}`;
  }
  context.fillText(heading, pad, pad);
  context.font = `${Math.round(12 * scale)}px ${plot_font}`;
  for (let index = 0; index < canvases.length; ++index) {
    const { x, y, w, h } = layout.rects[index];
    if (sizes[index].label !== "") {
      context.fillText(sizes[index].label, pad, y - lineHeight);
    }
    context.drawImage(canvases[index], x, y, w, h);
  }
  let y = layout.height - pad - lines.length * lineHeight;
  for (const line of lines) {
    context.fillText(line, pad, y);
    y += lineHeight;
  }
  return await new Promise<Blob | null>((resolve) => out.toBlob((blob) => resolve(blob), "image/png"));
}

/**
 * The tile's DOM texts as the lines under the plot: the provenance line, the waterfall's frequency-axis end labels and
 * colour-bar range, the badges (the plot's and the tile's uncalibrated one), then the readout corners' lines — every
 * marker row, the measurement headline, the Limits line and the warnings; a split tile's plots share their lines,
 * which stand once.
 *
 * @param tile the tile's section element
 *
 * @return the text lines
 */
function shotLines(tile: HTMLElement): string[] {
  const lines: string[] = [];
  const seen = new Set<string>();
  const add = (text: string): void => {
    const trimmed = text.replace(/\s+/g, " ").trim();
    if (trimmed !== "" && !seen.has(trimmed)) {
      seen.add(trimmed);
      lines.push(trimmed);
    }
  };
  for (const provenance of tile.querySelectorAll(".trace-line")) {
    add(provenance.textContent ?? "");
  }
  const axis = tile.querySelector(".axis");
  if (axis !== null) {
    add([...axis.querySelectorAll("span")].map((span) => span.textContent ?? "").join(" – "));
  }
  const bar = tile.querySelector(".bar");
  if (bar !== null) {
    add([...bar.querySelectorAll("span:not(.ramp)")].map((span) => span.textContent ?? "").join(" – "));
  }
  const badges = [...tile.querySelectorAll(".badges .badge")].map((badge) => (badge.textContent ?? "").trim());
  const uncal = (tile.querySelector(".uncal")?.textContent ?? "").trim();
  if (uncal !== "") {
    badges.push(uncal);
  }
  if (badges.some((text) => text !== "")) {
    add(badges.filter((text) => text !== "").join(", "));
  }
  for (const corner of tile.querySelectorAll(".rocorner")) {
    for (const row of corner.querySelectorAll(":scope > .r, :scope > .warn")) {
      add(row.textContent ?? "");
    }
  }
  return lines;
}