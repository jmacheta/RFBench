/** One row per method of the server's list: what the UI says of the server's own result of it. */

import { readdirSync, readFileSync, statSync } from "node:fs";
import { describe, expect, it } from "vitest";
import methodList from "./fixtures/methods.json";
import results from "./fixtures/results.json";
import type { MeasureHeader } from "./measure";
import {
  artOf,
  averagedTrace,
  fieldShown,
  headlineOf,
  curveRows,
  limitCurve,
  headlineLimit,
  takenParts,
  measurementOf,
  newSetting,
  nextRow,
  rowTexts,
  valueText,
  type Measurement,
  type Field,
  type MeasurementMethod,
  type TableRow,
} from "./measurement";
import { views } from "./views";

const methods = methodList.methods as MeasurementMethod[];
const method = (id: string): MeasurementMethod => methods.find((candidate) => candidate.id === id)!;

interface Row {
  value: string;
  headline: string; // label|value|unit|verdict
  rows: string[]; // label|x|value|limit|margin|verdict, trailing empty ones left out
  limit?: string; // of the headline: limit|margin|verdict
  art?: [bands: number, lines: number, levels: number, limits: number, marks: string];
  x?: string; // the frame's x unit
}

const table: Record<string, Row> = {
  channel_power: { value: "−20.0 dBm", headline: "Channel power|−20.0|dBm|PASS", rows: ["Density||−70.0 dBm/Hz"], limit: "limit −10.0 dBm|10.0 dB|PASS", art: [1, 0, 0, 0, ""] },
  aclr: { value: "−3.0 dBc", headline: "ACLR|−3.0|dBc|", rows: ["Channel power||−20.0 dBm", "A1 lower||−73.8 dBm", "A1 lower rel||−53.8 dBc", "A1 upper||−23.0 dBm", "A1 upper rel||−3.0 dBc"], art: [3, 0, 0, 0, ""] },
  obw: { value: "100.978 kHz", headline: "OBW|100.978|kHz|PASS", rows: ["Lower||99.999507 MHz", "Upper||100.100485 MHz", "Center||100.049996 MHz", "Center offset||49.9963 kHz"], limit: "limit 200 kHz|99.0224 kHz|PASS", art: [0, 2, 0, 0, ""] },
  cnr: { value: "60.00 dB", headline: "C/N|60.00|dB|", rows: ["Carrier||−20.0 dBm", "Noise power||−80.0 dBm", "Noise density||−130.0 dBm/Hz", "C/N0||110.00 dB"], art: [2, 0, 0, 0, ""] },
  harmonics: { value: "−10.0 dBm", headline: "Harmonics|−10.0|dBm|", rows: ["f0|100 MHz|−10.0 dBm", "H2|200 MHz|−30.0 dBc", "H3|300 MHz|−50.0 dBc", "H4|400 MHz|≤ −90.0 dBc", "THD||3.18 %", "THD||−29.96 dB"], art: [0, 0, 0, 0, "f0,H2,H3,H4"] },
  toi: { value: "6.0 dBm", headline: "TOI|6.0|dBm|", rows: ["Tone 1|100 MHz|−20.0 dBm", "Tone 2|100.1 MHz|−23.0 dBm", "IM3 lower|99.9 MHz|−75.0 dBm", "IM3 upper|100.2 MHz|−78.0 dBm", "TOI lower||6.0 dBm", "TOI upper||6.0 dBm"], art: [0, 0, 0, 0, "f1,f2,IM3,IM3"] },
  peak_table: { value: "−20.0 dBm", headline: "Peaks|−20.0|dBm|", rows: ["Threshold||−100.0 dBm", "P1|100 MHz|−20.0 dBm", "P2|100.1 MHz|−23.0 dBm", "P3|99.9 MHz|−75.0 dBm", "P4|100.2 MHz|−78.0 dBm", "P5||—"], art: [0, 0, 0, 0, "P1,P2,P3,P4"] },
  phase_noise: {
    value: "≤ −110.0 dBc/Hz",
    headline: "Phase noise|≤ −110.0|dBc/Hz|PASS",
    rows: ["L(f)|10 kHz|≤ −110.0 dBc/Hz|limit −100.0 dBc/Hz|≥ 10.0 dB|PASS", "L(f)|100 kHz|−49.2 dBc/Hz", "Worst margin|10 kHz|10.0 dB|||PASS", "Carrier|100 MHz|−20.0 dBm", "RMS phase||40.5°", "RMS jitter||1.126 ns", "Integrated from||3 kHz", "Integrated to||1 MHz"],
    art: [0, 5, 0, 0, ""],
  },
  noise_figure: { value: "43.98 dB", headline: "Noise figure|43.98|dB|", rows: ["Noise||−130.0 dBm/Hz"], art: [1, 0, 0, 0, ""] },
  sem: { value: "−27.0 dB", headline: "Mask margin|−27.0|dB|FAIL", rows: ["Reference|100 MHz|−20.0 dBm", "Segment 1|100.1 MHz|−23.0 dBm|limit −50.0 dBm|−27.0 dB|FAIL", "Segment 2|99.1 MHz|−100.0 dBm|limit −90.0 dBm|10.0 dB|PASS"], art: [1, 0, 0, 4, ""] },
  spurious: {
    value: "−17.0 dB",
    headline: "Spur margin|−17.0|dB|FAIL",
    rows: ["Carrier|100 MHz|−20.0 dBm", "Range 1|100.1 MHz|−23.0 dBm|limit −40.0 dBm|−17.0 dB|FAIL", "Found||1", "Spur 1 R1|100.1 MHz|−23.0 dBm|limit −40.0 dBm|−17.0 dB|FAIL", "Spur 2||—", "Spur 3||—", "Spur 4||—"],
    art: [0, 0, 0, 2, "1"],
  },
  filter: { value: "301.538462 MHz", headline: "Bandpass bandwidth|301.538462|MHz|", rows: ["Lower||299.230769 MHz", "Upper||600.769231 MHz", "Center||450 MHz", "Q||1.492", "Insertion loss||1.00 dB"], art: [0, 2, 0, 0, ""] },
  compression: { value: "−5.0 dBm", headline: "Compression|−5.0|dBm|", rows: ["Gain||10.00 dB", "Output||4.0 dBm"] },
  cable_loss: { value: "1.00 dB", headline: "Cable loss|1.00|dB|", rows: ["Loss at start||0.50 dB", "Loss at stop||1.50 dB", "Loss per metre||0.10 dB/m"] },
  burst: { value: "−20.0 dBm", headline: "Burst|−20.0|dBm|", rows: ["Threshold||−23.0 dBm", "Off level||−60.0 dBm", "Rise||800 µs", "Fall||800 µs", "Width||19.9977 ms", "Period||100 ms", "Rep. frequency||10.00 Hz", "Duty cycle||20.0 %"], art: [10, 0, 1, 0, ",,,"], x: "s" },
  gate: { value: "−20.0 dBm", headline: "Gate|−20.0|dBm|", rows: ["Peak||−20.0 dBm", "Min||−20.0 dBm"], art: [1, 2, 0, 0, ""], x: "s" },
  am: { value: "50.0 %", headline: "AM depth|50.0|%|", rows: ["Modulation frequency||10.00 Hz", "Vmax||3.5 dBm", "Vmin||−6.0 dBm"], art: [0, 0, 2, 0, ""], x: "s" },
};

const nonsense = /[-−]0(\.0+)?(?![\d.])|NaN|undefined|Infinity|null/;
const read = (raw: unknown): Measurement => measurementOf({ measurement: raw as Measurement } as MeasureHeader)!;
const joined = (measurement: Measurement, x: string): string[] => rowTexts(measurement, x).map((row) => [row.label, row.x, row.value, row.limit, row.margin, row.verdict].join("|").replace(/\|+$/, ""));

function said(measurement: Measurement, x: string): string {
  return JSON.stringify([valueText(measurement, x), headlineOf(measurement, 0, x), joined(measurement, x)]);
}

it("has a row for every method the server lists", () => {
  expect(Object.keys(table).sort()).toEqual(methods.map((entry) => entry.id).sort());
});

describe.each(methods)("$id", ({ id }) => {
  const row = table[id] ?? { value: "", headline: "", rows: [] };
  const measurement = read((results as Record<string, unknown>)[id]);
  const x = row.x ?? "Hz";

  it("says the server's result", () => {
    const headline = headlineOf(measurement, 0, x)!;
    const art = artOf(measurement)!;
    expect(valueText(measurement, x)).toBe(row.value);
    expect(`${headline.label}|${headline.value}|${headline.unit}|${headline.verdict?.text ?? ""}`).toBe(row.headline);
    expect(joined(measurement, x)).toEqual(row.rows);
    const limit = headlineLimit(measurement, x);
    expect(limit === null ? undefined : [limit.limit, limit.margin, limit.verdict].join("|")).toBe(row.limit);
    expect([art.bands.length, art.lines.length, art.hlines!.length, art.segments!.length, art.marks.map((mark) => mark.label).join()]).toEqual(row.art ?? [0, 0, 0, 0, ""]);
    expect(said(measurement, x)).not.toMatch(nonsense);
  });

  it("says a refusal once, and keeps the rows", () => {
    const refused: Measurement = {
      ...measurement,
      value: undefined,
      passed: undefined,
      reason: "no signal above the noise",
      warnings: ["no signal above the noise"],
      rows: measurement.rows.map((entry) => ({ id: entry.id, label: entry.label, unit: entry.unit, reason: "no signal above the noise" })),
    };
    expect(rowTexts(refused, x).map((entry) => entry.value)).toEqual(measurement.rows.filter((entry) => entry.id !== "limit").map(() => "—"));
    expect(valueText(refused, x)).toBe("no signal above the noise");
    expect(headlineOf(refused)).toMatchObject({ value: "", unit: "", note: "no signal above the noise" });
    expect(said(refused, x)).not.toMatch(nonsense);
  });

  it("says a result with nothing in it", () => {
    const bare = read({ id, label: "L", unit: "", warnings: [], rows: [], art: {} });
    expect(said(bare, x)).not.toMatch(nonsense);
    expect(headlineOf(bare)).toMatchObject({ value: "" });
  });
});

it("says bounds, a failing limit and a refused window", () => {
  expect(joined(read(results.bound), "Hz").slice(3, 5)).toEqual(["H4|400 MHz|≤ −90.0 dBc", "H5|500 MHz|≤ −90.0 dBc"]);
  expect(joined(read(results.failing), "Hz").at(-1)).toBe("A1 upper rel||−3.0 dBc|limit −30.0 dBc|−27.0 dB|FAIL");
  expect(headlineOf(read(results.failing))!.verdict).toEqual({ text: "FAIL", fail: true });
  expect([valueText(read(results.refusal), "Hz"), ...joined(read(results.refusal), "Hz")]).toEqual(["no points in the window", "Density||—"]);
});

it("says why a judged row has no verdict", () => {
  const measurement = read({ id: "sem", label: "Mask margin", unit: "dB", value: 12.34, warnings: [], art: {}, rows: [{ id: "segment1", label: "Segment 1", unit: "dBm", reason: "partly outside span", x: 1e6, value: -80, limit: -67.66, margin: 12.34 }] });
  expect(joined(measurement, "Hz")).toEqual(["Segment 1|1 MHz|−80.0 dBm|partly outside span, limit −67.7 dBm|12.3 dB"]);
  expect(valueText(measurement, "Hz")).toBe("12.3 dB");
});

it("keeps a row's own reason, and reads the server's null as absent", () => {
  const measurement = read({ id: "x", label: "L", unit: "dBm", value: null, warnings: [], art: {}, rows: [{ id: "a", label: "A", unit: "dBm", reason: "outside span", value: null }] });
  expect(measurement.value).toBeUndefined();
  expect(rowTexts(measurement, "Hz")[0].value).toBe("outside span");
  expect(measurementOf({ measurement: null } as MeasureHeader)).toBeNull();
});

it("writes a value of the frame's x unit with the decimals of its point spacing", () => {
  const measurement = read({ id: "x", label: "L", unit: "Hz", value: 100e6, warnings: [], art: {}, rows: [{ id: "a", label: "A", unit: "Hz", reason: "", x: 100e6, x_unit: "Hz", value: 100e6 }] });
  expect(valueText(measurement, "Hz", 1000)).toBe("100.000 MHz");
  expect(rowTexts(measurement, "Hz", 1000)[0]).toMatchObject({ x: "100.000 MHz", value: "100.000 MHz" });
  expect(headlineOf(measurement, 1000, "Hz")).toMatchObject({ value: "100.000", unit: "MHz" });
});

it("keeps the digits of a result that changes with every sweep, the same in the corner", () => {
  const of = (value: number, unit: string): Measurement => read({ id: "x", label: "L", unit, value, warnings: [], art: {}, rows: [] });
  expect([5000, 5001.2, 4998.7].map((value) => valueText(of(value, "Hz"), "s"))).toEqual(["5.000 kHz", "5.001 kHz", "4.999 kHz"]);
  expect([valueText(of(0.04, "%"), "Hz"), headlineOf(of(0.04, "%"))!.value]).toEqual(["0.0400 %", "0.0400"]);
  expect([valueText(of(2e-9, "W"), "Hz"), headlineOf(of(2e-9, "W"))]).toMatchObject(["2.000 nW", { value: "2.000", unit: "nW" }]);
});

it("joins the limits of rows with an x", () => {
  const rows = read(results.phase_noise).rows;
  expect(limitCurve(rows)).toEqual([{ from: 8000, to: 12500, y: -100, y2: -100, state: "pass", dashed: true, label: "Limit" }]);
  expect(limitCurve([])).toEqual([]);
  const failing = rows.map((row) => (row.id === "offset1" ? { ...row, passed: false, state: "fail" as const } : row));
  expect(limitCurve(failing)[0].state).toBe("fail");
  const open = rows.map((row) => (row.id === "offset1" ? { ...row, passed: undefined, state: undefined } : row));
  expect(limitCurve(open)[0].state).toBeNull();
  const close = rows.map((row) => (row.id === "offset1" ? { ...row, state: "close" as const } : row));
  expect(limitCurve(close)[0].state).toBe("close");
  // The worst margin and the carrier have an x too, in other units.
  expect(curveRows(read(results.phase_noise)).map((row) => row.id)).toEqual(["offset1", "offset2"]);
});

it("shows what the server took only in the field's own unit", () => {
  const rows = read(results.phase_noise).rows;
  const field = (id: string): Field => method("phase_noise").fields.find((candidate) => candidate.id === id)!;
  // The carrier row's value is a level; its x is the frequency.
  expect(takenParts(field("carrier"), rows, "Hz", "dBm")).toEqual({ text: "100", unit: "MHz" });
  expect(takenParts(field("int_start"), rows, "Hz", "dBm")).toEqual({ text: "3", unit: "kHz" });
  expect(takenParts({ ...field("carrier"), unit: "x" }, [{ id: "carrier", x: 1500, x_unit: "m" } as never], "m", "dBm")).toEqual({ text: "1.5", unit: "km" });
  expect(takenParts(field("carrier"), [], "Hz", "dBm")).toBeNull();
});

const span = { start: 90e6, stop: 110e6 };

describe.each(methods)("the settings of $id", (entry) => {
  it("start with every field the server cannot do without", () => {
    const { fields } = newSetting(entry, span);
    for (const field of entry.fields) {
      expect(fields[field.id] === undefined, field.id).toBe(field.kind !== "table" && field.default === undefined && field.default_at === undefined && field.default_width === undefined);
    }
    for (const field of entry.fields.filter((candidate) => candidate.kind === "table")) {
      const rows = fields[field.id] as TableRow[];
      for (const row of [...rows, nextRow(field, rows, span)]) {
        for (const column of field.columns!.filter((candidate) => !candidate.optional && candidate.kind !== "choice")) {
          expect(Number.isFinite(row[column.id]), `${field.id} ${column.id}`).toBe(true);
        }
      }
    }
  });
});

it("lays the defaults over the span", () => {
  expect(newSetting(method("aclr"), span).fields).toEqual({ start: 98e6, stop: 102e6, adjacent: [{ offset: 4e6, bandwidth: 4e6, unit: "dBc" }] });
  expect(newSetting(method("obw"), span).fields).toEqual({ mode: "percent", percent: 99, db_down: 3 });
  expect(newSetting(method("spurious"), span).fields.ranges).toEqual([{ start: 90e6, stop: 110e6, level: -40, from: "zero", side: "both", unit: "abs" }]);
});

it("keeps the channel window and the carrier from one measurement to the next", () => {
  const power = { id: "channel_power", fields: { start: 99e6, stop: 101e6 } };
  expect(newSetting(method("aclr"), span, power, method("channel_power")).fields).toMatchObject({ start: 99e6, stop: 101e6 });
  // The adjacent bands of a wide window would leave the span; a method without bands keeps it.
  const wide = { id: "channel_power", fields: { start: 91e6, stop: 109e6 } };
  expect(newSetting(method("aclr"), span, wide, method("channel_power")).fields).toMatchObject({ start: 98e6, stop: 102e6 });
  expect(newSetting(method("noise_figure"), span, wide, method("channel_power")).fields).toMatchObject({ start: 91e6, stop: 109e6 });
  const outside = { id: "channel_power", fields: { start: 1, stop: 2 } };
  expect(newSetting(method("channel_power"), span, outside, method("channel_power")).fields).toMatchObject({ start: 98e6, stop: 102e6 });
  const harmonics = { id: "harmonics", fields: { fundamental: 95e6 } };
  expect(newSetting(method("spurious"), span, harmonics, method("harmonics")).fields.carrier).toBe(95e6);
  expect(newSetting(method("spurious"), { start: 1, stop: 2 }, harmonics, method("harmonics")).fields.carrier).toBeUndefined();
});

it("goes on with a table: a range outwards, an offset a decade", () => {
  const segments = method("sem").fields.find((field) => field.id === "segments")!;
  expect(nextRow(segments, [{ start: 1, stop: 3, level: -30 }], span)).toEqual({ start: 3, stop: 5, level: -30 });
  const offsets = method("phase_noise").fields.find((field) => field.id === "offsets")!;
  expect(nextRow(offsets, [{ offset: 2000, limit: -80 }], span)).toEqual({ offset: 20000, limit: -80 });
  expect(nextRow(offsets, [], span)).toEqual({ offset: 1000 });
});

it("shows a field only when the one it hangs on says so", () => {
  const obw = method("obw");
  const shown = (values: Record<string, string>): string[] => obw.fields.filter((field) => fieldShown(obw, field, values)).map((field) => field.id);
  expect(shown({})).toEqual(["mode", "percent", "limit"]);
  expect(shown({ mode: "db_down" })).toEqual(["mode", "db_down", "limit"]);
});

it("averages for the methods that say so", () => {
  const settings = { traces: [{ id: 1, source: "t", mode: "clear_write" as const }], excursion: 6, markers: [] };
  const averaged = methods.filter((entry) => "traces" in averagedTrace(methods, settings, entry.id)).map((entry) => entry.id);
  expect(averaged).toEqual(methods.filter((entry) => entry.average).map((entry) => entry.id));
  expect(averaged.length).toBeGreaterThan(0);
});

/** The server describes the measurements; the web UI knows none by name. */
it("names no measurement outside the tests", () => {
  const root = new URL("..", import.meta.url);
  const sources = (readdirSync(root, { recursive: true }) as string[]).map((file) => file.replaceAll("\\", "/")).filter((file) => !file.includes("fixtures") && !file.endsWith(".test.ts") && statSync(new URL(file, root)).isFile() && /\.(ts|svelte)$/.test(file));
  expect(sources.length).toBeGreaterThan(50);
  const names = new RegExp(`["'\`](${methods.map((entry) => entry.id).filter((id) => !views.some((view) => view.id === id)).join("|")})["'\`]`, "g");
  // The demodulation of the same name.
  // lib/run.ts: the action of a profile step of the same name.
  const other = ["lib/iq.ts: am", "lib/measure.ts: am", "lib/run.ts: obw"];
  const found = sources.flatMap((file) => [...readFileSync(new URL(file, root), "utf8").matchAll(names)].map((match) => `${file}: ${match[1]}`).filter((hit) => !other.includes(hit)));
  expect(found).toEqual([]);
});
