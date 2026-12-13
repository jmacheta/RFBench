import { describe, expect, it } from "vitest";
import { activeMarker, addMarker, calibrationText, deleteMarker, markerRows, measureLabel, nextMarkerId, plotLevel, plotX, provenanceLine, setReference, setTrack, type MeasureHeader } from "./measure";
import { measureOf } from "./measure.svelte";
import type { SchemaJson } from "./panel";
import type { DecodedFrame, ProtocolClient } from "./protocol";
import { SessionPool } from "./session.svelte";

/** A frame header with the given extra fields. */
function frame(extra: Record<string, unknown> = {}): DecodedFrame {
  return {
    header: {
      device: "d1",
      stream: "spectrum",
      sequence: 7,
      settings_sequence: 1,
      time_start: "2026-12-13T10:00:00.000000Z",
      time: "2026-12-13T10:00:01.000000Z",
      device_sweep_count: null,
      x: { start: 0, stop: 1, count: 2, unit: "Hz" },
      y: null,
      channels: [],
      provenance: {},
      info: {},
      complete: true,
      gap: false,
      uncalibrated: false,
      overload: false,
      ...extra,
    },
    channels: [],
  } as DecodedFrame;
}

function header(patch: Partial<MeasureHeader>): MeasureHeader {
  return { trace_mode: "average", average_count: 10, count: 1, sweeps: 1, markers: [], ...patch };
}

describe("marker list", () => {
  it("names markers M1, M2, … after the highest number in use", () => {
    expect(nextMarkerId([])).toBe("M1");
    expect(nextMarkerId([{ id: "M1", kind: "peak" }, { id: "M4", kind: "peak" }])).toBe("M5");
  });
  it("adds next peak and N dB down relative to the newest marker, and nothing without one", () => {
    expect(addMarker([], "next_peak")).toEqual([]);
    expect(addMarker([], "ndb")).toEqual([]);
    const peak = addMarker([], "peak");
    expect(peak).toEqual([{ id: "M1", kind: "peak" }]);
    const next = addMarker(peak, "next_peak");
    expect(next[1]).toEqual({ id: "M2", kind: "next_peak", of: "M1" });
    expect(addMarker(next, "ndb", 6)[2]).toEqual({ id: "M3", kind: "ndb", of: "M2", db: 6 });
    expect(addMarker([], "x", 1e8)).toEqual([{ id: "M1", kind: "x", x: 1e8 }]);
  });
  it("deletes the markers placed relative to a deleted one and clears deltas to them", () => {
    const markers = setReference(
      [
        { id: "M1", kind: "peak" },
        { id: "M2", kind: "next_peak", of: "M1" },
        { id: "M3", kind: "next_peak", of: "M2" },
        { id: "M4", kind: "x", x: 5 },
      ],
      "M4",
      "M2",
    );
    expect(deleteMarker(markers, "M2")).toEqual([
      { id: "M1", kind: "peak" },
      { id: "M4", kind: "x", x: 5, reference: undefined },
    ]);
  });
});

describe("active marker and tracking", () => {
  const markers = [
    { id: "M1", kind: "peak" as const },
    { id: "M2", kind: "x" as const, x: 95e6 },
  ];
  it("is the picked marker while it exists, otherwise the newest", () => {
    expect(activeMarker([], "")).toBe("");
    expect(activeMarker(markers, "")).toBe("M2");
    expect(activeMarker(markers, "M1")).toBe("M1");
    expect(activeMarker(markers, "M7")).toBe("M2");
  });
  it("places next peak and N dB down relative to the active marker", () => {
    expect(addMarker(markers, "next_peak", undefined, "M1")[2]).toEqual({ id: "M3", kind: "next_peak", of: "M1" });
    expect(addMarker(markers, "ndb", 6, "M1")[2]).toEqual({ id: "M3", kind: "ndb", of: "M1", db: 6 });
    expect(addMarker(markers, "next_peak", undefined, "M9")).toBe(markers);
  });
  it("switches tracking off and on again", () => {
    const fixed = setTrack(markers, "M1", false);
    expect(fixed[0]).toEqual({ id: "M1", kind: "peak", track: false });
    expect(setTrack(fixed, "M1", true)[0]).toEqual({ id: "M1", kind: "peak", track: undefined });
  });
});

describe("measure header texts", () => {
  it("labels the layer-2 state", () => {
    expect(measureLabel(null)).toBe("");
    expect(measureLabel(header({ trace_mode: "clear_write" }))).toBe("");
    expect(measureLabel(header({ count: 7, sweeps: 7 }))).toBe("average 7/10");
    expect(measureLabel(header({ count: 30, sweeps: 30 }))).toBe("average 10/10");
    expect(measureLabel(header({ count: 7, sweeps: 9 }))).toBe("average 7/10, 2 sweeps missed");
    expect(measureLabel(header({ trace_mode: "max_hold", count: 12, sweeps: 14 }))).toBe("max hold 12 of 14 sweeps");
    expect(measureLabel(header({ trace_mode: "min_hold", count: 3, sweeps: 3, device_trace_mode: "max_hold" }))).toBe("min hold 3 sweeps on device max hold");
  });
  it("builds the provenance line from the device, the sweep, the layer-2 state and the calibration", () => {
    const schema: SchemaJson = { parameters: [{ id: "calibration.active", tag: "vna.calibration", type: "text" }] } as SchemaJson;
    const line = provenanceLine(
      frame({ device_sweep_count: 42, provenance: { "calibration.active": "SOLT" }, measure: header({ trace_mode: "max_hold", count: 2, sweeps: 2 }) }),
      schema,
      "Sim",
    );
    expect(line).toMatch(/^Sim · \d\d:\d\d:\d\d · sweep 42 · max hold 2 sweeps · calibration SOLT$/);
    expect(provenanceLine(frame({ uncalibrated: true }), {} as SchemaJson, "VNA")).toMatch(/· sweep 7 · uncalibrated$/);
  });
  it("names a transducer that is on by its selected factor", () => {
    const schema = {
      parameters: [
        { id: "correction.transducer[1].state", tag: "correction.transducer", type: "boolean" },
        { id: "correction.transducer[1].select", tag: "correction.transducer", type: "choice", choices: [{ id: "a", label: "HL223" }] },
      ],
    } as SchemaJson;
    expect(calibrationText(frame({ provenance: { "correction.transducer[1].state": true, "correction.transducer[1].select": "a" } }), schema)).toEqual(["transducer HL223"]);
    expect(calibrationText(frame({ provenance: { "correction.transducer[1].state": false } }), schema)).toEqual([]);
  });
  it("puts markers on the plot's scaled axis, complex values at their magnitude in dB", () => {
    expect(plotX(100e6, "MHz")).toBe(100);
    expect(plotX(5, "s")).toBe(5);
    expect(plotLevel(-40)).toBe(-40);
    expect(plotLevel({ re: 0.1, im: 0 })).toBeCloseTo(-20);
    expect(plotLevel(undefined)).toBeNull();
  });
  it("formats the marker table: level, complex value, delta, N dB down and not found", () => {
    const rows = markerRows(
      [
        { id: "M1", channel: "t", found: true, unit: "dBm", x: 100e6, y: -40.04, warnings: [] },
        { id: "M2", channel: "t", found: true, unit: "dBm", x: 97.5e6, y: -112, dx: -2.5e6, dy: -71.96, warnings: ["point spacing above RBW / 2"] },
        { id: "M3", channel: "t", found: true, unit: "dBm", x: 100e6, y: -43, left: 99.985e6, right: 100.015e6, bandwidth: 30e3, warnings: [] },
        { id: "M4", channel: "s21", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, warnings: [] },
        { id: "M5", channel: "t", found: false, unit: "dBm", warnings: [] },
      ],
      "Hz",
    );
    expect(rows[0]).toMatchObject({ x: "100 MHz", y: "-40.04 dBm", delta: "" });
    expect(rows[1].delta).toBe("Δ -2.5 MHz, -71.96 dB");
    expect(rows[1].warnings).toBe("point spacing above RBW / 2");
    expect(rows[2].extra).toBe("99.985 MHz – 100.015 MHz, BW 30 kHz");
    expect(rows[3].y).toBe("-6.02 dB ∠ 90.0°");
    expect(rows[4]).toMatchObject({ x: "not found", y: "" });
  });
});

describe("MeasureState", () => {
  it("sends the whole settings of a stream on every change and keeps one state per session", async () => {
    const requests: { method: string; params: Record<string, unknown> }[] = [];
    const client = {
      on: () => () => undefined,
      request(method: string, params: Record<string, unknown>) {
        requests.push({ method, params });
        return Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    const session = new SessionPool(client, "me").acquire("d1");
    const state = measureOf(session);
    expect(measureOf(session)).toBe(state);
    await state.update("spectrum", { trace_mode: "average", average_count: 20 });
    await state.update("spectrum", { markers: addMarker([], "peak") });
    await state.reset("spectrum");
    const sent = requests.filter((request) => request.method.startsWith("measure."));
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", trace_mode: "average", average_count: 20, excursion: 6, markers: [] });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", trace_mode: "average", average_count: 20, excursion: 6, markers: [{ id: "M1", kind: "peak" }] });
    expect(sent[2]).toEqual({ method: "measure.reset", params: { device: "d1", stream: "spectrum" } });
    await state.update("spectrum", { markers: addMarker(state.of("spectrum").markers, "x", 95e6) });
    expect(state.active("spectrum")).toBe("M2");
    state.pick("spectrum", "M1");
    expect(state.active("spectrum")).toBe("M1");
    await state.update("spectrum", { markers: [{ id: "M2", kind: "x", x: 95e6 }] });
    expect(state.active("spectrum")).toBe("M2");
  });
  it("shows a refusal", async () => {
    const client = {
      on: () => () => undefined,
      request: (method: string) => (method.startsWith("measure.") ? Promise.reject(new Error("average_count is not within 2-10000")) : Promise.resolve({ devices: [] })),
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client, "me").acquire("d1"));
    await state.update("spectrum", { average_count: 1 });
    expect(state.error).toContain("average_count");
  });
});
