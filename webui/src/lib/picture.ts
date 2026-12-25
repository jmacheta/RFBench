/**
 * The PNG a tile or a whole tab is exported as: a page of a fixed width in light colours that says by itself what was
 * measured — the device and time, the settings, the plots with named axes, the traces with their colours, the markers,
 * the measurement and the limits. The views draw their plots (`TileTools.picture`); this module lays the page out.
 */

import { formatQuantity, formatValue, levelText, numberText, readoutText } from "./format";
import { chip_order } from "./groups";
import { measureOfFrame, measurementHeadline, measurementRows, type CornerRow, type LimitEntry, type TraceEntry, trace_modes } from "./measure";
import { axisValues, computed, cssColor, frameStep, inPicture, plot_font } from "./plot";
import type { JsonValue, SchemaJson, SchemaStream } from "./panel";
import type { DecodedFrame } from "./protocol";
import { inForce } from "./rendered";
import { palettes, palette_size } from "./waterfall";

/** The colour scale of an image. */
export interface ColorBar {
  min: number;
  max: number;
  unit: string;
  palette: string;
  log?: boolean; // the colours follow the logarithm of the value over `min`, as `colorHits`
}

/** One plot of a page. */
export interface PicturePart {
  caption: string; // what the plot shows, where the page has several
  height: number;
  /** Draws the plot at a size in units of the page. */
  draw: (width: number, height: number) => HTMLCanvasElement;
  /** The colour scale beside an image. */
  bar?: ColorBar;
}

/** One setting or result: what it is called and its value. */
export interface Fact {
  label: string;
  value: string;
  warn?: boolean;
}

/** One drawn line: its name and colour in the plot, what it holds and of how many sweeps. */
export interface PictureTrace {
  name: string;
  color: string; // a CSS colour or the name of a custom property
  dashed?: boolean;
  what: string;
  sweeps: string;
}

/** What a view gives for the picture of its tile. */
export interface ViewPicture {
  /** What the view shows of its stream, "" where the view's own name says it. */
  subject: string;
  /** The frame the settings, markers and results are read from, and its stream. */
  frame: DecodedFrame;
  stream: SchemaStream;
  parts: PicturePart[];
  traces: PictureTrace[];
  /** The markers as the view reads them, each with the trace it is on. */
  markers: { row: CornerRow; on: string }[];
  /** What the frame's provenance does not say. */
  facts: Fact[];
}

/** The picture of one tile. */
export interface TilePicture extends ViewPicture {
  title: string;
  device: string;
  schema: SchemaJson;
  values: Record<string, JsonValue>;
}

/** Settings the trace table says, and those that only scale the screen. */
const untold = new Set(["spectrum.trace_mode", "spectrum.trace_enabled", "spectrum.average_count", "spectrum.level_unit", "spectrum.display_range", "spectrum.continuous"]);

/**
 * The settings of a frame as the page lists them: its provenance with the schema's labels, in the order of the panel's
 * sections; a coupled value says `(auto)`, one that is not in force stays out.
 *
 * @param frame the frame
 * @param schema the device schema
 * @param values the device's values, for the reference level, which no frame carries
 *
 * @return the settings
 */
export function pictureFacts(frame: DecodedFrame, schema: SchemaJson, values: Record<string, JsonValue>): Fact[] {
  const parameters = schema.parameters ?? [];
  const provenance = { ...frame.header.provenance } as Record<string, JsonValue>;
  for (const parameter of parameters) {
    if (parameter.tag === "spectrum.ref_level" && values[parameter.id] !== undefined) {
      provenance[parameter.id] ??= values[parameter.id];
    }
  }
  const order = chip_order.flatMap((chip) => chip.tags);
  const facts: (Fact & { rank: number })[] = [];
  let calibrated = false;
  for (const [id, value] of Object.entries(provenance)) {
    const parameter = parameters.find((candidate) => candidate.id === id);
    const tag = parameter?.tag ?? "";
    const known = parameter ?? computed[id];
    if (untold.has(tag) || (parameter?.auto_of ?? "") !== "" || parameter?.advanced === true || value === null || typeof value === "object" || value === "" || !inForce(parameter, provenance, parameters)) {
      continue;
    }
    const auto = parameters.some((candidate) => candidate.auto_of === id && provenance[candidate.id] === true);
    const unit = known?.unit ?? "";
    const text =
      typeof value === "number"
        ? formatQuantity(value, unit)
        : typeof value === "boolean"
          ? value ? "On" : "Off"
          : (parameter?.choices?.find((choice) => choice.id === value)?.label ?? formatValue(value));
    const isCalibration = tag === "vna.calibration";
    calibrated ||= isCalibration;
    const at = order.indexOf(tag);
    facts.push({
      label: known?.label || id,
      value: isCalibration && frame.header.uncalibrated ? "Uncalibrated" : auto ? `${text} (auto)` : text,
      ...(isCalibration && frame.header.uncalibrated ? { warn: true } : {}),
      rank: at < 0 ? order.length : at,
    });
  }
  facts.sort((a, b) => a.rank - b.rank);
  const result: Fact[] = facts.map(({ rank: _rank, ...fact }) => fact);
  if (!parameters.some((parameter) => parameter.tag === "spectrum.points" && provenance[parameter.id] !== undefined)) {
    result.push({ label: "Points", value: String(axisValues(frame.header.x).length) });
  }
  const factors = measureOfFrame(frame)?.transducers?.factors ?? [];
  if (factors.length > 0) {
    result.push({ label: "Corrections", value: factors.map((factor) => factor.name).join(", ") });
  }
  if (frame.header.uncalibrated && !calibrated) {
    result.push({ label: "Calibration", value: "Uncalibrated", warn: true });
  }
  return result;
}

/** What a server trace holds and of how many sweeps, for the trace table. */
export function traceText(entry: TraceEntry): { what: string; sweeps: string } {
  const mode = trace_modes.find((candidate) => candidate.id === entry.mode)?.label ?? entry.mode;
  return {
    what: mode,
    sweeps: entry.mode === "average" ? `${Math.min(entry.count, entry.average_count)} of ${entry.average_count}` : entry.mode === "clear_write" ? "1" : String(entry.count),
  };
}

/** What a drawn channel holds: by its measured trace, else by the device's own trace mode. */
export function channelText(frame: DecodedFrame, schema: SchemaJson, channel: string, trace?: number): { what: string; sweeps: string } {
  const entry = measureOfFrame(frame)?.traces.find((candidate) => candidate.source === channel && (trace === undefined || candidate.id === trace));
  if (entry !== undefined) {
    return traceText(entry);
  }
  const mode = schema.parameters?.find((parameter) => parameter.tag === "spectrum.trace_mode" && parameter.id === `${channel}.mode`);
  const value = mode === undefined ? undefined : frame.header.provenance?.[mode.id];
  return { what: mode?.choices?.find((choice) => choice.id === value)?.label ?? "Clear/write", sweeps: "" };
}

/** A stored trace beside the live ones. */
export const memoryTrace = (name: string, stored: DecodedFrame, color: string): PictureTrace => ({ name, color, dashed: true, what: `Stored ${pictureTimes(stored.header.time).local}`, sweeps: "" });

/** A time as the page's head shows it: the local one with its offset, and UTC. */
export function pictureTimes(iso: string): { local: string; utc: string } {
  const time = new Date(iso);
  if (Number.isNaN(time.getTime())) {
    return { local: iso, utc: "" };
  }
  const offset = -time.getTimezoneOffset();
  const two = (value: number): string => String(value).padStart(2, "0");
  const text = (date: Date): string => date.toISOString().slice(0, 19).replace("T", " ");
  const sign = offset < 0 ? "−" : "+";
  return {
    local: `${text(new Date(time.getTime() + offset * 60_000))} ${sign}${two(Math.floor(Math.abs(offset) / 60))}:${two(Math.abs(offset) % 60)}`,
    utc: `UTC ${text(time)}`,
  };
}

/** A cell of a table; `swatch` draws the line's sample before the text. */
interface Cell {
  text: string;
  bold?: boolean;
  color?: string;
  swatch?: { color: string; dashed: boolean };
}
interface Table {
  head: string[];
  right: boolean[]; // the columns of numbers
  rows: Cell[][];
}

const cell = (text: string, bold = false): Cell => ({ text, bold });

function verdictCell(passed: boolean | undefined): Cell {
  return passed === undefined ? cell("—") : { text: passed ? "Pass" : "Fail", bold: true, color: passed ? "--ok" : "--danger" };
}

function traceTable(tiles: TilePicture[]): Table {
  const seen = new Map<string, PictureTrace>();
  for (const trace of tiles.flatMap((tile) => tile.traces)) {
    seen.set(`${trace.name}:${trace.color}`, seen.get(`${trace.name}:${trace.color}`) ?? trace);
  }
  return {
    head: ["Trace", "Holds", "Sweeps"],
    right: [false, false, true],
    rows: [...seen.values()].map((trace) => [{ text: trace.name, bold: true, swatch: { color: trace.color, dashed: trace.dashed === true } }, cell(trace.what), cell(trace.sweeps)]),
  };
}

/** The markers of one stream: of one tile with their traces and differences, of several with a column for each. */
export function markerTable(tiles: Pick<TilePicture, "title" | "markers">[]): Table {
  const held = tiles.filter((tile) => tile.markers.length > 0);
  const quantity = (value: string, unit: string): string => (unit === "" ? value : `${value} ${unit}`);
  if (held.length > 1) {
    const ids = [...new Set(held.flatMap((tile) => tile.markers.map((marker) => marker.row.id)))];
    return {
      head: ["Marker", "At", ...held.map((tile) => tile.title)],
      right: [false, true, ...held.map(() => true)],
      rows: ids.map((id) => {
        const rows = held.map((tile) => tile.markers.find((marker) => marker.row.id === id)?.row);
        const first = rows.find((row) => row?.found);
        return [cell(id, true), cell(first === undefined ? "not found" : quantity(first.x, first.xu)), ...rows.map((row) => cell(row?.found ? quantity(row.y, row.yu) : "—"))];
      }),
    };
  }
  const markers = held[0]?.markers ?? [];
  const wants = { delta: markers.some(({ row }) => row.delta !== ""), extra: markers.some(({ row }) => row.extra !== "" || row.warn !== "") };
  return {
    head: ["Marker", "On", "At", "Reads", ...(wants.delta ? ["Difference"] : []), ...(wants.extra ? [""] : [])],
    right: [false, false, true, true, ...(wants.delta ? [true] : []), ...(wants.extra ? [false] : [])],
    rows: markers.map(({ row, on }) => [
      cell(row.id, true),
      cell(on),
      cell(row.found ? quantity(row.x, row.xu) : row.note),
      cell(row.found ? quantity(row.y, row.yu) : ""),
      ...(wants.delta ? [cell(row.delta.replace("Δ ", ""))] : []),
      ...(wants.extra ? [cell([row.extra, row.warn].filter((part) => part !== "").join("; "))] : []),
    ]),
  };
}

/** The limit lines and ripple bands with their verdicts. */
function limitTable(frame: DecodedFrame): Table {
  const header = measureOfFrame(frame);
  const xUnit = frame.header.x.unit ?? "";
  const step = frameStep(frame);
  const margin = (line: LimitEntry): string => (typeof line.worst_margin === "number" ? levelText(line.worst_margin, (line.unit ?? "").startsWith("dB") ? "dB" : (line.unit ?? "")) : (line.worst_margin ?? "").replace("inf", "∞"));
  return {
    head: ["Limit", "Worst margin", "At", "Verdict"],
    right: [false, true, true, true],
    rows: [
      ...(header?.limits?.lines ?? []).map((line) => [
        cell(line.name === "" ? line.id : `${line.id} ${line.name}`, true),
        cell(line.reason === "" ? margin(line) : line.reason),
        cell(line.worst_x === undefined ? "" : readoutText(line.worst_x, xUnit, step)),
        verdictCell(line.passed),
      ]),
      ...(header?.ripple?.tables ?? []).flatMap((table) =>
        (table.bands ?? []).map((band) => [
          cell(`${table.name === "" ? table.id : table.name}, ripple up to ${levelText(band.max, table.unit ?? "dB")}`, true),
          cell(typeof band.measured === "number" ? levelText(band.measured, table.unit ?? "dB") : (band.measured ?? band.reason)),
          cell(`${readoutText(band.f1, xUnit, step)} – ${readoutText(band.f2, xUnit, step)}`),
          verdictCell(band.passed),
        ]),
      ),
    ],
  };
}

/** The measurement's results, the headline first; none while no measurement is on. */
function resultFacts(frame: DecodedFrame): Fact[] {
  const readout = measureOfFrame(frame)?.measurement ?? null;
  const step = frameStep(frame);
  const headline = measurementHeadline(readout, step);
  if (headline === null) {
    return [];
  }
  return [
    { label: headline.label, value: headline.value === "" ? headline.warnings || "no result" : `${headline.value} ${headline.unit}`.trim() },
    ...measurementRows(readout, frame.header.x.unit ?? "", frame.channels[0]?.unit ?? "", step).map((row) => ({ ...row, warn: row.label === "Verdict" && row.value.startsWith("FAIL") })),
    ...(headline.value !== "" && headline.warnings !== "" ? [{ label: "Warning", value: headline.warnings, warn: true }] : []),
  ];
}

// The page: its width, what one of its units is in the file (2160 px, 180 mm at 300 dpi) and its margin.
const page = { width: 900, scale: 2.4, margin: 24 };
const inner = page.width - 2 * page.margin;
const bar_room = 78;

/** What is drawn so far and the height it takes; the canvas is made when that is known. */
class Page {
  y = page.margin;
  readonly #ops: ((ctx: CanvasRenderingContext2D) => void)[] = [];
  readonly #ruler = document.createElement("canvas").getContext("2d") as CanvasRenderingContext2D;

  #font(size: number, bold: boolean): string {
    return `${bold ? 600 : 400} ${size}px ${plot_font}`;
  }

  measure(text: string, size: number, bold = false): number {
    this.#ruler.font = this.#font(size, bold);
    return this.#ruler.measureText(text).width;
  }

  op(draw: (ctx: CanvasRenderingContext2D) => void): void {
    this.#ops.push(draw);
  }

  /** A text on a baseline; one wider than `room` is drawn smaller, never cut. */
  text(text: string, x: number, y: number, size: number, look: { bold?: boolean; color?: string; align?: CanvasTextAlign; room?: number } = {}): void {
    const width = this.measure(text, size, look.bold);
    const fitted = look.room !== undefined && width > look.room ? (size * look.room) / width : size;
    this.op((ctx) => {
      ctx.font = this.#font(fitted, look.bold === true);
      ctx.fillStyle = cssColor(look.color ?? "--text", "#14171c");
      ctx.textAlign = look.align ?? "left";
      ctx.fillText(text, x, y);
    });
  }

  rule(y: number, x: number, width: number, height: number, color: string): void {
    this.op((ctx) => {
      ctx.fillStyle = cssColor(color, "#c3c8d0");
      ctx.fillRect(x, y, width, height);
    });
  }

  /** The settings: a name over its value, in as many aligned columns as fit. */
  facts(facts: Fact[]): void {
    const gap = 18;
    const widths = facts.map((fact) => Math.max(this.measure(fact.label, 10.5), this.measure(fact.value, 12.5, true)));
    const columnsOf = (count: number): number[] => Array.from({ length: count }, (_, column) => Math.max(0, ...widths.filter((_width, at) => at % count === column)));
    let count = Math.min(8, facts.length);
    while (count > 1 && columnsOf(count).reduce((sum, width) => sum + width, 0) + gap * (count - 1) > inner) {
      --count;
    }
    if (count === 0) {
      return;
    }
    const columns = columnsOf(count);
    const spare = count < 2 ? 0 : Math.min(60, (inner - columns.reduce((sum, width) => sum + width, 0)) / (count - 1));
    facts.forEach((fact, at) => {
      const x = page.margin + columns.slice(0, at % count).reduce((sum, width) => sum + width + spare, 0);
      const y = this.y + Math.floor(at / count) * 38;
      this.text(fact.label, x, y + 11, 10.5, { color: "--text-dim" });
      this.text(fact.value, x, y + 27, 12.5, { bold: true, color: fact.warn === true ? "--warn" : "--text", room: inner });
    });
    this.y += Math.ceil(facts.length / count) * 38;
  }

  /** The width a table asks for. */
  naturalWidth(table: Table): number {
    return this.#columns(table).reduce((sum, width) => sum + width, 0) + 14 * (table.head.length - 1);
  }

  #columns(table: Table): number[] {
    return table.head.map((head, at) => Math.max(this.measure(head, 10.5), ...table.rows.map((row) => this.measure(row[at].text, 12, row[at].bold) + (row[at].swatch === undefined ? 0 : 25))));
  }

  /** A table in a box; returns its height. One wider than the box is drawn smaller. */
  table(table: Table, x: number, width: number): number {
    const natural = this.#columns(table);
    const total = this.naturalWidth(table);
    const shrink = Math.min(1, width / total);
    const spare = Math.max(0, width - total) / table.head.length;
    let left = x;
    const top = this.y;
    table.head.forEach((head, at) => {
      const room = natural[at] * shrink + spare;
      const right = table.right[at];
      this.text(head, right ? left + room : left, top + 11, 10.5 * shrink, { color: "--text-dim", align: right ? "right" : "left" });
      table.rows.forEach((row, line) => {
        const y = top + 33 + line * 19;
        const { text, bold, color, swatch } = row[at];
        if (swatch !== undefined) {
          this.op((ctx) => {
            ctx.strokeStyle = cssColor(swatch.color, swatch.color);
            ctx.lineWidth = 2.5;
            ctx.setLineDash(swatch.dashed ? [4, 3] : []);
            ctx.beginPath();
            ctx.moveTo(left_of, y - 4);
            ctx.lineTo(left_of + 18, y - 4);
            ctx.stroke();
            ctx.setLineDash([]);
          });
        }
        const left_of = left;
        this.text(text, right ? left + room : left + (swatch === undefined ? 0 : 25), y, 12 * shrink, { bold, color, align: right ? "right" : "left" });
      });
      left += room + 14 * shrink;
    });
    this.rule(top + 17, x, width, 1, "--border-control");
    return 40 + (table.rows.length - 1) * 19;
  }

  /** The tables beside each other when they fit, else one under the other. */
  tables(tables: Table[]): void {
    const held = tables.filter((table) => table.rows.length > 0);
    const widths = held.map((table) => this.naturalWidth(table));
    if (held.length === 2 && widths[0] + widths[1] + 34 <= inner) {
      const first = Math.min(widths[0] + 30, inner - 34 - widths[1]);
      this.y += Math.max(this.table(held[0], page.margin, first), this.table(held[1], page.margin + first + 34, inner - first - 34)) + 12;
      return;
    }
    for (const table of held) {
      this.y += this.table(table, page.margin, inner) + 12;
    }
  }

  /** A plot with its colour scale. */
  part(part: PicturePart, x: number, y: number, width: number, height: number): void {
    const plot = part.draw(width - (part.bar === undefined ? 0 : bar_room), height);
    this.op((ctx) => ctx.drawImage(plot, x, y, plot.width / page.scale, plot.height / page.scale));
    const bar = part.bar;
    if (bar === undefined) {
      return;
    }
    const at = x + width - bar_room + 12;
    const top = y + 8;
    const room = height - 56;
    this.op((ctx) => {
      const colors = palettes[bar.palette];
      for (let line = 0; line < room; ++line) {
        const color = colors[Math.round((1 - line / room) * (palette_size - 1))];
        ctx.fillStyle = `rgb(${color & 255} ${(color >> 8) & 255} ${(color >> 16) & 255})`;
        ctx.fillRect(at, top + line, 12, 1.5);
      }
    });
    for (let tick = 0; tick <= 5; ++tick) {
      const span = bar.max - bar.min;
      const value = bar.log === true ? bar.min + Math.expm1((1 - tick / 5) * Math.log1p(span)) : bar.max - (tick / 5) * span;
      this.text(numberText(+value.toPrecision(3)), at + 17, top + 4 + (tick / 5) * room, 11, { color: "--text-dim" });
    }
    this.op((ctx) => {
      ctx.save();
      ctx.translate(x + width - 3, top + room / 2);
      ctx.rotate(-Math.PI / 2);
      ctx.font = this.#font(11.5, true);
      ctx.fillStyle = cssColor("--text", "#14171c");
      ctx.textAlign = "center";
      ctx.fillText(bar.unit, 0, 0);
      ctx.restore();
    });
  }

  finish(): HTMLCanvasElement {
    const out = document.createElement("canvas");
    out.width = page.width * page.scale;
    out.height = Math.ceil(this.y * page.scale);
    const ctx = out.getContext("2d") as CanvasRenderingContext2D;
    ctx.scale(page.scale, page.scale);
    ctx.fillStyle = "#ffffff";
    ctx.fillRect(0, 0, page.width, this.y);
    for (const draw of this.#ops) {
      draw(ctx);
    }
    return out;
  }
}

/** The tiles that show one stream of one device share its settings, traces and markers. */
function byStream(tiles: TilePicture[]): TilePicture[][] {
  const groups = new Map<string, TilePicture[]>();
  for (const tile of tiles) {
    const key = `${tile.device}\n${tile.stream.id}`;
    groups.set(key, [...(groups.get(key) ?? []), tile]);
  }
  return [...groups.values()];
}

/**
 * The page of one tile or of all tiles of a tab.
 *
 * @param read gives the tiles' pictures, in reading order and at least one; called in the picture's colours
 * @param server the server's name and version, for the foot
 *
 * @return the PNG, or null when the browser cannot make one
 */
export async function pictureBlob(read: () => TilePicture[], server: string): Promise<Blob | null> {
  const out = inPicture(page.scale, () => drawPage(read(), server));
  return await new Promise<Blob | null>((resolve) => out.toBlob(resolve, "image/png"));
}

function drawPage(tiles: TilePicture[], server: string): HTMLCanvasElement {
  const groups = byStream(tiles);
  const sheet = new Page();
  const right = page.width - page.margin;
  const latest = tiles.map((tile) => tile.frame.header.time).sort().at(-1) ?? "";
  const { local, utc } = pictureTimes(latest);
  const devices = [...new Set(tiles.map((tile) => tile.device))];
  sheet.text(tiles.length === 1 ? tiles[0].title : [...new Set(groups.map((group) => group[0].stream.label || group[0].stream.id))].join(", "), page.margin, sheet.y + 16, 18, { bold: true, room: 600 });
  sheet.text(local, right, sheet.y + 16, 12, { align: "right" });
  sheet.text(devices.join(", "), page.margin, sheet.y + 37, 12, { color: "--text-dim", room: 640 });
  sheet.text(utc, right, sheet.y + 37, 12, { color: "--text-dim", align: "right" });
  sheet.rule(sheet.y + 47, page.margin, inner, 1.5, "--text");
  sheet.y += 58;

  for (const group of groups) {
    if (groups.length > 1) {
      sheet.text(`${group[0].device} · ${group[0].stream.label || group[0].stream.id}`, page.margin, sheet.y + 12, 12, { bold: true });
      sheet.y += 20;
    }
    const facts = [...pictureFacts(group[0].frame, group[0].schema, group[0].values), ...group.flatMap((tile) => tile.facts)];
    sheet.facts(facts.filter((fact, at) => facts.findIndex((other) => other.label === fact.label) === at));
    sheet.y += 6;
  }

  // A plot of a tab is named by its tile, one of several in a tile by itself too.
  const parts = tiles.flatMap((tile) => tile.parts.map((part) => (tiles.length === 1 ? part : { ...part, caption: tile.parts.length === 1 ? tile.title : `${tile.title}, ${part.caption}` })));
  const columns = tiles.length > 1 ? 2 : 1;
  const width = (inner - 28 * (columns - 1)) / columns;
  for (let at = 0; at < parts.length; at += columns) {
    const row = parts.slice(at, at + columns);
    const height = columns > 1 ? 280 : row[0].height;
    if (parts.length > 1) {
      row.forEach((part, column) => sheet.text(part.caption, page.margin + column * (width + 28) + 2, sheet.y + 14, 12, { bold: true, room: width }));
      sheet.y += 20;
    }
    row.forEach((part, column) => sheet.part(part, page.margin + column * (width + 28), sheet.y, width, height));
    sheet.y += height + 12;
  }

  for (const group of groups) {
    const frame = group[0].frame;
    sheet.tables([traceTable(group), markerTable(group)]);
    const results = resultFacts(frame);
    if (results.length > 0) {
      sheet.rule(sheet.y, page.margin, inner, 1, "--border-control");
      sheet.y += 8;
      sheet.facts(results);
      sheet.y += 6;
    }
    sheet.tables([limitTable(frame)]);
  }

  sheet.rule(sheet.y, page.margin, inner, 1, "--border");
  sheet.text(groups.map((group) => `Sweep ${group[0].frame.header.device_sweep_count ?? group[0].frame.header.sequence}`).join(", "), page.margin, sheet.y + 17, 10.5, { color: "--text-dim" });
  sheet.text(server, right, sheet.y + 17, 10.5, { color: "--text-dim", align: "right" });
  sheet.y += 31;
  return sheet.finish();
}
