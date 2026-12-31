/** A page that says by itself what was measured. */

import { formatQuantity, formatValue, levelCell, levelText, numberText, readoutText } from "./format";
import { chip_order } from "./groups";
import { measureOfFrame, type CornerRow, type LimitEntry, type TraceEntry, trace_modes } from "./measure";
import { headlineOf, measurementOf, rowTexts } from "./measurement";
import { emissionText, stepText, verdictText, type RunStatus } from "./run";
import { aspects, justified, type ExportSettings } from "./export_settings";
import { axisValues, computed, frameStep } from "./plot";
import type { JsonValue, SchemaJson, SchemaStream } from "./panel";
import type { DecodedFrame } from "./protocol";
import { inPicture, isLeftOut, leavingOut } from "./picture_mode";
import { Page, bar_room, gap, margin, pixelsPerUnit, type Cell, type Table } from "./picture_page";
import { inForce } from "./rendered";
import { memoryDash, type DrawnMemory } from "./traces";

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
  square?: boolean; // keeps its shape whatever the picture's aspect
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

function traceText(entry: TraceEntry): { what: string; sweeps: string } {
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
      [cell(step.name, true), cell(""), cell(step.margin === null ? "" : levelCell(step.margin, "dB")), step.passed === null ? cell(stepText(run, step).text) : verdictCell(step.passed)],
      ...run.emissions
        .filter((emission) => emission.step === step.id)
        .map((emission) => {
          const shown = emissionText(emission, run.unit);
          return [cell(`  ${shown.x} ${shown.note}`.trimEnd()), cell(shown.level), cell(shown.margin), cell(emission.stage)];
        }),
    ]),
  };
}

export function resultFacts(frame: DecodedFrame): Fact[] {
  const readout = measurementOf(measureOfFrame(frame));
  const step = frameStep(frame);
  const headline = headlineOf(readout, step, frame.header.x?.unit ?? "");
  if (headline === null) {
    return [];
  }
  const verdict = headline.verdict?.text ?? "";
  return [
    { label: headline.label, value: headline.value === "" ? headline.note || "no result" : [headline.value, headline.unit, verdict].join(" ").trim(), fail: verdict === "FAIL" },
    ...rowTexts(readout, frame.header.x.unit ?? "", step).map((row) => ({ label: row.label, value: [row.x, row.value, row.limit, row.margin, row.verdict].filter((part) => part !== "").join("  "), fail: row.verdict === "FAIL" })),
    ...(headline.value !== "" && headline.note !== "" ? [{ label: "Warning", value: headline.note, warn: true }] : []),
  ];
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


interface PageText {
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
    parts.map((part) => ({ aspect: part.square === true ? 1 : settings.aspect === "screen" ? part.aspect : aspects[settings.aspect], bar: part.bar === undefined ? 0 : bar_room })),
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
