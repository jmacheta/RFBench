/** A page that says by itself what was measured. */

import { formatQuantity, formatValue, levelNumber, levelText, numberText, readoutText } from "./format";
import { chip_order } from "./groups";
import { measureOfFrame, type CornerRow, type LimitEntry, type TraceEntry, trace_modes } from "./measure";
import { headlineOf, measurementOf, rowTexts } from "./measurement";
import { emissionText, stepText, verdictText, type RunStatus } from "./run";
import { aspects, justified, type ExportSettings } from "./export_settings";
import { axisValues, computed, cssColor, frameStep, inPicture, isLeftOut, leavingOut, plot_font } from "./plot";
import type { JsonValue, SchemaJson, SchemaStream } from "./panel";
import type { DecodedFrame } from "./protocol";
import { inForce } from "./rendered";
import { memoryDash, type DrawnMemory } from "./traces";
import { palettes, palette_size } from "./waterfall";

export interface ColorBar {
  min: number;
  max: number;
  unit: string;
  palette: string;
  log?: boolean; // the colours follow the logarithm of the value over `min`, as `colorHits`
}

export interface PicturePart {
  caption: string; // what the plot shows, where the page has several
  aspect: number; // width over height, without the bar
  /** The size is in units of the page. */
  draw: (width: number, height: number) => HTMLCanvasElement;
  bar?: ColorBar;
}

export interface Fact {
  label: string;
  value: string;
  warn?: boolean;
  fail?: boolean;
}

export interface PictureTrace {
  key: string; // its own in the stream
  name: string;
  color: string; // a CSS colour or the name of a custom property
  dash?: number[];
  what: string;
  sweeps: string;
}

export interface ViewPicture {
  /** "" where the view's own name says it */
  subject: string;
  frame: DecodedFrame;
  stream: SchemaStream;
  parts: PicturePart[];
  traces: PictureTrace[];
  markers: { row: CornerRow; on: string }[];
  run?: RunStatus | null; // of a result's plot
  /** What the frame's provenance does not say. */
  facts: Fact[];
}

export interface TilePicture extends ViewPicture {
  id: string;
  title: string;
  device: string;
  schema: SchemaJson;
  values: Record<string, JsonValue>;
}

/** Said by the trace table, or only scaling the screen. */
const untold = new Set(["spectrum.trace_mode", "spectrum.trace_enabled", "spectrum.average_count", "spectrum.level_unit", "spectrum.display_range", "spectrum.continuous"]);

/** In the order of the panel's sections; a value that is not in force stays out. */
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
    // A run has a part of its own below.
    if (id.startsWith("run.") || untold.has(tag) || (parameter?.auto_of ?? "") !== "" || parameter?.advanced === true || value === null || typeof value === "object" || value === "" || !inForce(parameter, provenance, parameters)) {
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
  const offset = measureOfFrame(frame)?.level_offset;
  if (offset !== undefined) {
    result.push({ label: "Level offset", value: `${numberText(offset)} dB` });
  }
  if (frame.header.uncalibrated && !calibrated) {
    result.push({ label: "Calibration", value: "Uncalibrated", warn: true });
  }
  return result;
}

export function traceText(entry: TraceEntry): { what: string; sweeps: string } {
  const mode = trace_modes.find((candidate) => candidate.id === entry.mode)?.label ?? entry.mode;
  return {
    what: mode,
    sweeps: entry.mode === "average" ? `${Math.min(entry.count, entry.average_count)} of ${entry.average_count}` : entry.mode === "clear_write" ? "1" : String(entry.count),
  };
}

/** By its measured trace, else by the device's own trace mode. */
export function channelText(frame: DecodedFrame, schema: SchemaJson, channel: string, trace?: number): { what: string; sweeps: string } {
  const entry = measureOfFrame(frame)?.traces.find((candidate) => candidate.source === channel && (trace === undefined || candidate.id === trace));
  if (entry !== undefined) {
    return traceText(entry);
  }
  const mode = schema.parameters?.find((parameter) => parameter.tag === "spectrum.trace_mode" && parameter.id === `${channel}.mode`);
  const value = mode === undefined ? undefined : frame.header.provenance?.[mode.id];
  return { what: mode?.choices?.find((choice) => choice.id === value)?.label ?? "Clear/write", sweeps: "" };
}

export const memoryTrace = (name: string, memory: Pick<DrawnMemory, "slot" | "frame">, color: string): PictureTrace => ({ key: name, name, color, dash: memoryDash(memory.slot), what: `Stored ${pictureTime(memory.frame.header.time)}`, sweeps: "" });

/** `2026-12-25 18:35:50 UTC` */
export function pictureTime(iso: string): string {
  const time = new Date(iso);
  return Number.isNaN(time.getTime()) ? iso : `${time.toISOString().slice(0, 19).replace("T", " ")} UTC`;
}

/** `swatch` draws the line's sample before the text. */
interface Cell {
  text: string;
  bold?: boolean;
  color?: string;
  swatch?: { color: string; dash?: number[] };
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
  for (const trace of tiles.flatMap((tile) => tile.traces).filter(({ key }) => !isLeftOut(key))) {
    seen.set(`${trace.name}:${trace.color}`, seen.get(`${trace.name}:${trace.color}`) ?? trace);
  }
  return {
    head: ["Trace", "Holds", "Sweeps"],
    right: [false, false, true],
    rows: [...seen.values()].map((trace) => [{ text: trace.name, bold: true, swatch: { color: trace.color, dash: trace.dash } }, cell(trace.what), cell(trace.sweeps)]),
  };
}

/** Several tiles get a column each in place of the traces and differences. */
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

function runTable(run: RunStatus): Table {
  return {
    head: ["Step / frequency", run.unit, "Margin dB", "State"],
    right: [false, true, true, false],
    rows: run.steps.flatMap((step) => [
      [cell(step.name, true), cell(""), cell(step.margin === null ? "" : levelNumber(step.margin, "dB")), step.passed === null ? cell(stepText(run, step).text) : verdictCell(step.passed)],
      ...run.emissions
        .filter((emission) => emission.step === step.id)
        .map((emission) => {
          const shown = emissionText(emission, run.unit);
          return [cell(`  ${shown.x} ${shown.note}`.trimEnd()), cell(shown.level), cell(shown.margin), cell(emission.stage)];
        }),
    ]),
  };
}

function resultFacts(frame: DecodedFrame): Fact[] {
  const readout = measurementOf(measureOfFrame(frame));
  const step = frameStep(frame);
  const headline = headlineOf(readout, step);
  if (headline === null) {
    return [];
  }
  const verdict = headline.verdict?.text ?? "";
  return [
    { label: headline.label, value: headline.value === "" ? headline.note || "no result" : [headline.value, headline.unit, verdict].join(" ").trim(), warn: verdict === "FAIL" },
    ...rowTexts(readout, frame.header.x.unit ?? "", step).map((row) => ({ label: row.label, value: [row.x, row.value, row.limit, row.margin, row.verdict].filter((part) => part !== "").join("  "), warn: row.verdict === "FAIL" })),
    ...(headline.value !== "" && headline.note !== "" ? [{ label: "Warning", value: headline.note, warn: true }] : []),
  ];
}

// A unit of the page is 0.2 mm, so the text has the same size at every width and resolution.
export const units_per_mm = 5;
const margin = 24;
const gap = 24;
const bar_room = 78;

/** The canvas is made when the height is known. */
class Page {
  y = margin;
  readonly width: number;
  readonly inner: number;
  readonly scale: number;
  readonly #ops: ((ctx: CanvasRenderingContext2D) => void)[] = [];
  readonly #ruler = document.createElement("canvas").getContext("2d") as CanvasRenderingContext2D;

  constructor(settings: ExportSettings) {
    this.width = settings.width * units_per_mm;
    this.inner = this.width - 2 * margin;
    this.scale = pixelsPerUnit(settings);
  }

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

  /** One wider than `room` is drawn smaller, never cut. */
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

  /** Broken at spaces to fit the page. */
  lines(text: string, size: number): string[] {
    return text.trim() === "" ? [] : text.trim().split("\n").flatMap((paragraph) => {
      const lines = [""];
      for (const word of paragraph.split(" ")) {
        const longer = `${lines[lines.length - 1]} ${word}`.trim();
        if (this.measure(longer, size) <= this.inner) {
          lines[lines.length - 1] = longer;
        } else {
          lines.push(word);
        }
      }
      return lines;
    });
  }

  rule(y: number, x: number, width: number, height: number, color: string): void {
    this.op((ctx) => {
      ctx.fillStyle = cssColor(color, "#c3c8d0");
      ctx.fillRect(x, y, width, height);
    });
  }

  facts(facts: Fact[]): void {
    const between = 18;
    const widths = facts.map((fact) => Math.max(this.measure(fact.label, 10.5), this.measure(fact.value, 12.5, true)));
    const columnsOf = (count: number): number[] => Array.from({ length: count }, (_, column) => Math.max(0, ...widths.filter((_width, at) => at % count === column)));
    let count = Math.min(8, facts.length);
    while (count > 1 && columnsOf(count).reduce((sum, width) => sum + width, 0) + between * (count - 1) > this.inner) {
      --count;
    }
    if (count === 0) {
      return;
    }
    const columns = columnsOf(count);
    const spare = count < 2 ? 0 : Math.min(60, (this.inner - columns.reduce((sum, width) => sum + width, 0)) / (count - 1));
    facts.forEach((fact, at) => {
      const x = margin + columns.slice(0, at % count).reduce((sum, width) => sum + width + spare, 0);
      const y = this.y + Math.floor(at / count) * 38;
      this.text(fact.label, x, y + 11, 10.5, { color: "--text-dim" });
      this.text(fact.value, x, y + 27, 12.5, { bold: true, color: fact.fail === true ? "--danger" : fact.warn === true ? "--warn" : "--text", room: this.inner });
    });
    this.y += Math.ceil(facts.length / count) * 38;
  }

  naturalWidth(table: Table): number {
    return this.#columns(table).reduce((sum, width) => sum + width, 0) + 14 * (table.head.length - 1);
  }

  #columns(table: Table): number[] {
    return table.head.map((head, at) => Math.max(this.measure(head, 10.5), ...table.rows.map((row) => this.measure(row[at].text, 12, row[at].bold) + (row[at].swatch === undefined ? 0 : 25))));
  }

  /** Returns its height; one wider than the box is drawn smaller. */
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
            ctx.setLineDash(swatch.dash ?? []);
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

  tables(tables: Table[]): void {
    const held = tables.filter((table) => table.rows.length > 0);
    const widths = held.map((table) => this.naturalWidth(table));
    if (held.length === 2 && widths[0] + widths[1] + 34 <= this.inner) {
      const first = Math.min(widths[0] + 30, this.inner - 34 - widths[1]);
      this.y += Math.max(this.table(held[0], margin, first), this.table(held[1], margin + first + 34, this.inner - first - 34)) + 12;
      return;
    }
    for (const table of held) {
      this.y += this.table(table, margin, this.inner) + 12;
    }
  }

  part(part: PicturePart, x: number, y: number, width: number, height: number): void {
    const plot = part.draw(width - (part.bar === undefined ? 0 : bar_room), height);
    this.op((ctx) => ctx.drawImage(plot, x, y, plot.width / this.scale, plot.height / this.scale));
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
    out.width = Math.round(this.width * this.scale);
    out.height = Math.ceil(this.y * this.scale);
    const ctx = out.getContext("2d") as CanvasRenderingContext2D;
    ctx.scale(this.scale, this.scale);
    ctx.fillStyle = cssColor("--surface", "#ffffff");
    ctx.fillRect(0, 0, this.width + 1, this.y + 1);
    for (const draw of this.#ops) {
      draw(ctx);
    }
    return out;
  }
}

export const streamKey = (tile: Pick<TilePicture, "device" | "stream">): string => `${tile.device}\n${tile.stream.id}`;

/** The tiles that show one stream of one device share its settings, traces and markers. */
export function byStream<T extends Pick<TilePicture, "device" | "stream">>(tiles: T[]): T[][] {
  const groups = new Map<string, T[]>();
  for (const tile of tiles) {
    groups.set(streamKey(tile), [...(groups.get(streamKey(tile)) ?? []), tile]);
  }
  return [...groups.values()];
}

export const streamTitle = (tile: Pick<TilePicture, "device" | "stream">): string => `${tile.device} · ${tile.stream.label || tile.stream.id}`;

const pixelsPerUnit = (settings: ExportSettings): number => settings.dpi / 25.4 / units_per_mm;

export interface PageText {
  title: string;
  note: string;
  server: string;
}

/** `read` is called in the picture's colours and gives at least one tile, in reading order; `leftOut` holds trace keys by `streamKey`. */
export const drawPicture = (read: () => TilePicture[], settings: ExportSettings, text: PageText, leftOut: ReadonlyMap<string, ReadonlySet<string>>): HTMLCanvasElement =>
  inPicture(pixelsPerUnit(settings), settings.colors, () => drawPage(read(), settings, text, leftOut));

function drawPage(tiles: TilePicture[], settings: ExportSettings, text: PageText, leftOut: ReadonlyMap<string, ReadonlySet<string>>): HTMLCanvasElement {
  const groups = byStream(tiles);
  const sheet = new Page(settings);
  const right = sheet.width - margin;
  const several = groups.length > 1;
  const timeOf = ({ frame }: TilePicture): string => `${pictureTime(frame.header.time)} · Sweep ${frame.header.device_sweep_count ?? frame.header.sequence}`;
  const newest = (group: TilePicture[]): TilePicture => group.reduce((best, tile) => (tile.frame.header.time > best.frame.header.time ? tile : best));

  const title = text.title.trim() || (tiles.length === 1 ? tiles[0].title : [...new Set(groups.map(([{ stream }]) => stream.label || stream.id))].join(", "));
  sheet.text(title, margin, sheet.y + 16, 18, { bold: true, room: sheet.inner });
  sheet.y += 24;
  for (const line of sheet.lines(text.note, 12)) {
    sheet.text(line, margin, sheet.y + 13, 12);
    sheet.y += 17;
  }
  if (several) {
    sheet.y += 6;
  }

  for (const group of groups) {
    const hidden = leftOut.get(streamKey(group[0])) ?? new Set<string>();
    const hiddenNames = new Set(group.flatMap((tile) => tile.traces.filter(({ key }) => hidden.has(key)).map(({ name }) => name)));
    const kept = group.map((tile) => ({ ...tile, markers: settings.markers ? tile.markers.filter(({ on }) => !hiddenNames.has(on)) : [] }));
    const markers = new Set(kept.flatMap((tile) => tile.markers.map(({ row }) => row.id)));
    const leaving = new Set([...hidden, ...group.flatMap((tile) => tile.markers.map(({ row }) => row.id)).filter((id) => !markers.has(id))]);
    leavingOut(leaving, () => drawSection(sheet, kept, timeOf(newest(group)), several, settings));
  }

  sheet.rule(sheet.y, margin, sheet.inner, 1, "--border");
  sheet.text(text.server, right, sheet.y + 17, 10.5, { color: "--text-dim", align: "right", room: sheet.inner });
  sheet.y += 31;
  return sheet.finish();
}

function drawSection(sheet: Page, group: TilePicture[], time: string, several: boolean, settings: ExportSettings): void {
  const right = sheet.width - margin;
  const size = several ? 14 : 12;
  const name = several ? streamTitle(group[0]) : group[0].device;
  const beside = sheet.measure(name, size, several) + 20 + sheet.measure(time, 11) <= sheet.inner;
  sheet.text(name, margin, sheet.y + 14, size, { bold: several, color: several ? "--text" : "--text-dim", room: sheet.inner });
  sheet.y += beside ? 0 : 17;
  sheet.text(time, beside ? right : margin, sheet.y + 14, 11, { color: "--text-dim", align: beside ? "right" : "left", room: sheet.inner });
  sheet.rule(sheet.y + 22, margin, sheet.inner, 1.5, "--text");
  sheet.y += 33;

  if (settings.settings) {
    const facts = [...pictureFacts(group[0].frame, group[0].schema, group[0].values), ...group.flatMap((tile) => tile.facts)];
    sheet.facts(facts.filter((fact, at) => facts.findIndex((other) => other.label === fact.label) === at));
    sheet.y += 6;
  }

  // A plot of several tiles is named by its tile, one of several in a tile by itself too.
  const parts = group.flatMap((tile) => tile.parts.map((part) => (group.length === 1 ? part : { ...part, caption: tile.parts.length === 1 ? tile.title : `${tile.title}, ${part.caption}` })));
  const rows = justified(
    parts.map((part) => ({ aspect: part.aspect === 1 ? 1 : settings.aspect === "screen" ? part.aspect : aspects[settings.aspect], bar: part.bar === undefined ? 0 : bar_room })),
    sheet.inner,
    gap,
    settings.columns,
  );
  let at = 0;
  for (const row of rows) {
    let x = margin + (sheet.inner - row.widths.reduce((sum, width) => sum + width, 0) - gap * (row.widths.length - 1)) / 2;
    const top = sheet.y + (parts.length > 1 ? 20 : 0);
    for (const width of row.widths) {
      const part = parts[at++];
      if (parts.length > 1) {
        sheet.text(part.caption, x + 2, sheet.y + 14, 12, { bold: true, room: width });
      }
      sheet.part(part, x, top, width, row.height);
      x += width + gap;
    }
    sheet.y = top + row.height + 12;
  }

  sheet.tables([...(settings.traces ? [traceTable(group)] : []), markerTable(group)]);
  if (settings.results) {
    const frame = group[0].frame;
    const results = resultFacts(frame);
    if (results.length > 0) {
      sheet.rule(sheet.y, margin, sheet.inner, 1, "--border-control");
      sheet.y += 8;
      sheet.facts(results);
      sheet.y += 6;
    }
    sheet.tables([limitTable(frame)]);
    const run = group.find((tile) => tile.run != null)?.run;
    if (run != null) {
      sheet.facts([{ label: run.title, value: [verdictText(run), run.state === "done" ? "" : run.state].filter((part) => part !== "").join(", ") || run.state, fail: run.passed === false }]);
      sheet.y += 6;
      sheet.tables([runTable(run)]);
    }
  }
  sheet.y += several ? 10 : 0;
}
