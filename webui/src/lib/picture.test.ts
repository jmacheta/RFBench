import { describe, expect, it, vi } from "vitest";

vi.stubGlobal("window", { matchMedia: () => ({ matches: false }), devicePixelRatio: 1 });

import type { SchemaJson } from "./panel";
import type { CornerRow } from "./measure";
import { markerTable, pictureFacts, pictureTime } from "./picture";
import { ageTicks } from "./picture_plot";
import type { DecodedFrame } from "./protocol";

const schema = {
  parameters: [
    { id: "det", label: "Detector", type: "choice", tag: "spectrum.detector", choices: [{ id: "rms", label: "RMS" }], auto_of: "" },
    { id: "rbw", label: "RBW", type: "number", unit: "Hz", tag: "spectrum.rbw", auto_of: "" },
    { id: "rbw_auto", label: "RBW auto", type: "bool", auto_of: "rbw" },
    { id: "ref", label: "Reference level", type: "number", unit: "dBm", tag: "spectrum.ref_level", auto_of: "" },
    { id: "expert", label: "Dither", type: "bool", advanced: true, auto_of: "" },
    { id: "gen", label: "Generator level", type: "number", unit: "dBm", applies_when: { id: "mode", values: ["generator"] }, auto_of: "" },
    { id: "mode", label: "Mode", type: "choice", choices: [{ id: "analyzer", label: "Analyzer" }], auto_of: "" },
  ],
} as unknown as SchemaJson;

const frame = (provenance: Record<string, unknown>, uncalibrated = false): DecodedFrame =>
  ({ header: { x: { start: 0, stop: 10, count: 11, unit: "Hz" }, provenance, uncalibrated }, channels: [] }) as unknown as DecodedFrame;

describe("pictureFacts", () => {
  it("lists what is in force by its label, a coupled value as auto, and the reference level the frame lacks", () => {
    const facts = pictureFacts(frame({ mode: "analyzer", det: "rms", rbw: 30000, rbw_auto: true, expert: true, gen: -20 }), schema, { ref: -20, rbw: 1 });
    expect(Object.fromEntries(facts.map((fact) => [fact.label, fact.value]))).toEqual({ Mode: "Analyzer", Detector: "RMS", RBW: "30 kHz (auto)", "Reference level": "−20 dBm", Points: "11" });
  });

  it("warns of a frame without calibration", () => {
    expect(pictureFacts(frame({}, true), schema, {})).toContainEqual({ label: "Calibration", value: "Uncalibrated", warn: true });
  });
});

describe("markerTable", () => {
  const row = (id: string, y: string, found = true): CornerRow => ({ id, active: false, found, x: "100", xu: "MHz", y, yu: "dB", delta: "", extra: "", warn: "", note: found ? "" : "not found" });
  const text = (table: ReturnType<typeof markerTable>): string[][] => table.rows.map((cells) => cells.map((cell) => cell.text));

  it("gives each tile of a tab its column", () => {
    const table = markerTable([
      { title: "S11", markers: [{ row: row("M1", "−10"), on: "S11" }] },
      { title: "S21", markers: [{ row: row("M1", "−3"), on: "S21" }, { row: row("M2", "", false), on: "S21" }] },
    ]);
    expect(table.head).toEqual(["Marker", "At", "S11", "S21"]);
    expect(text(table)).toEqual([["M1", "100 MHz", "−10 dB", "−3 dB"], ["M2", "not found", "—", "—"]]);
  });

  it("names the trace of a marker in one tile", () => {
    expect(text(markerTable([{ title: "Trace", markers: [{ row: row("M1", "−10"), on: "T2" }] }]))).toEqual([["M1", "T2", "100 MHz", "−10 dB"]]);
  });
});

it("tells a time in UTC", () => {
  expect(pictureTime("2026-12-25T18:35:50.25Z")).toBe("2026-12-25 18:35:50 UTC");
});

describe("ageTicks", () => {
  it("puts round ages at the rows that old", () => {
    const ages = Array.from({ length: 101 }, (_, row) => row * 0.05);
    expect(ageTicks(ages, 5)).toEqual([0, 1, 2, 3, 4, 5].map((age) => ({ row: age * 20, age })));
  });

  it("leaves out ticks a pause in the sweeps would put on one row", () => {
    expect(ageTicks([0, 0.1, 0.2, 10, 10.1], 1)).toEqual([{ row: 0, age: 0 }, { row: 3, age: 5 }]);
  });
});

it("leaves a run's provenance to the run's own part", () => {
  const frame = { header: { x: { unit: "Hz", points: [1, 2] }, provenance: { "run.title": "Custom", "run.state": "done", points: 3 } }, channels: [] } as unknown as Parameters<typeof pictureFacts>[0];
  expect(pictureFacts(frame, {}, {}).map((fact) => fact.value)).toContain("3");
  expect(JSON.stringify(pictureFacts(frame, {}, {}))).not.toContain("Custom");
});
