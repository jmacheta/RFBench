import { describe, expect, it } from "vitest";
import { activeMarker, addMarker, calibrationText, defaultSettings, deleteMarker, mayWrite, markerPlace, markerRows, measureSegments, nextMarkerId, placeMarker, plotLevel, plotX, provenanceLine, readoutChannelIndex, sameAxis, setMarkerTrace, setMarkerTraceNo, setReference, setTrack, shownTraces, windowCentre, writableParameter, type MeasureHeader, type TraceEntry, type TraceSetting } from "./measure";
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

/** A frame message the way the server encodes one: the header JSON, pad to 4 bytes, then two float32 samples. */
function frameFile(extra: Record<string, unknown> = {}): string {
  const header = {
    device: "d1",
    stream: "spectrum",
    sequence: 7,
    settings_sequence: 1,
    time_start: "2026-12-13T10:00:00.000000Z",
    time: "2026-12-13T10:00:01.000000Z",
    device_sweep_count: null,
    x: { start: 0, stop: 1, count: 2, unit: "Hz" },
    y: null,
    channels: [{ id: "t", unit: "dBm", complex: false }],
    provenance: {},
    info: {},
    complete: true,
    gap: false,
    uncalibrated: false,
    overload: false,
    ...extra,
  };
  const json = new TextEncoder().encode(JSON.stringify(header));
  const pad = (4 - (json.length % 4)) % 4;
  const bytes = new Uint8Array(4 + json.length + pad + 8);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, json.length, true); // the padding is not counted in the header length (doc/protocol.md)
  bytes.set(json, 4);
  view.setFloat32(4 + json.length + pad, -40, true);
  view.setFloat32(4 + json.length + pad + 4, -41, true);
  let text = "";
  for (const byte of bytes) {
    text += String.fromCharCode(byte);
  }
  return btoa(text);
}

/** One entry of the header's `traces`, the defaults under a patch. */
function entry(patch: Partial<TraceEntry>): TraceEntry {
  return { id: 1, source: "t", mode: "average", average_count: 10, count: 1, sweeps: 1, ...patch };
}

function header(patch: Partial<MeasureHeader>): MeasureHeader {
  return { traces: [entry({})], trace_mode: "average", average_count: 10, count: 1, sweeps: 1, markers: [], ...patch };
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
  it("adds min, peak left, peak right and noise; the relative ones need a marker", () => {
    expect(addMarker([], "min")).toEqual([{ id: "M1", kind: "min" }]);
    expect(addMarker([], "peak_left")).toEqual([]);
    expect(addMarker([], "peak_right")).toEqual([]);
    expect(addMarker([], "noise", 1e8)).toEqual([{ id: "M1", kind: "noise", x: 1e8 }]);
    const peak = addMarker([], "peak");
    expect(addMarker(peak, "peak_left", undefined, "M1")[1]).toEqual({ id: "M2", kind: "peak_left", of: "M1" });
    expect(addMarker(peak, "peak_right", undefined, "M1")[1]).toEqual({ id: "M2", kind: "peak_right", of: "M1" });
    expect(addMarker(peak, "peak_left", undefined, "M9")).toBe(peak);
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

describe("placing and writing", () => {
  it("places the active marker at an x: a fixed one keeps its kind, a tracking one becomes a fixed x, none adds one", () => {
    expect(placeMarker([], "", 95e6)).toEqual([{ id: "M1", kind: "x", x: 95e6 }]);
    const fixed = [{ id: "M1", kind: "noise" as const, x: 90e6 }];
    expect(placeMarker(fixed, "M1", 95e6)).toEqual([{ id: "M1", kind: "noise", x: 95e6 }]);
    const tracking = [{ id: "M1", kind: "peak" as const }, { id: "M2", kind: "x" as const, x: 90e6, reference: "M1" }];
    expect(placeMarker(tracking, "M2", 95e6)).toEqual([
      { id: "M1", kind: "peak" },
      { id: "M2", kind: "x", x: 95e6, reference: "M1" },
    ]);
    expect(placeMarker(tracking, "M1", 95e6)).toEqual([
      { id: "M1", kind: "x", x: 95e6 },
      { id: "M2", kind: "x", x: 90e6, reference: "M1" },
    ]);
  });
  it("places a VNA tile's marker on the tile's channel and keeps it when no channel is passed", () => {
    const placed = placeMarker([], "", 2.5e9, "s21");
    expect(placed).toEqual([{ id: "M1", kind: "x", channel: "s21", x: 2.5e9 }]);
    expect(placeMarker(placed, "M1", 2.6e9)).toEqual([{ id: "M1", kind: "x", channel: "s21", x: 2.6e9 }]);
    expect(placeMarker(placed, "M1", 2.7e9, "s11")).toEqual([{ id: "M1", kind: "x", channel: "s11", x: 2.7e9 }]);
  });
  it("places a new marker on the trace number a plot is given and keeps it on a placed one", () => {
    const placed = placeMarker([], "", 100e6, undefined, 2);
    expect(placed).toEqual([{ id: "M1", kind: "x", trace_no: 2, x: 100e6 }]);
    expect(placeMarker(placed, "M1", 101e6, undefined, 3)).toEqual([{ id: "M1", kind: "x", trace_no: 2, x: 101e6 }]);
  });
  it("finds the window's centre from the schema's tags, and the centre write's gate", () => {
    const schema = {
      parameters: [
        { id: "centre", tag: "spectrum.center", type: "real" },
        { id: "start", tag: "spectrum.start", type: "real" },
        { id: "stop", tag: "spectrum.stop", type: "real" },
        { id: "ref", tag: "spectrum.ref_level", type: "real", access: "read" },
      ],
    } as SchemaJson;
    expect(windowCentre(schema, { centre: 1e9 })).toBe(1e9);
    expect(windowCentre(schema, { start: 90e6, stop: 110e6 })).toBe(100e6);
    expect(windowCentre(schema, {})).toBe(0);
    expect(writableParameter(schema, "spectrum.center")?.id).toBe("centre");
    expect(writableParameter(schema, "spectrum.ref_level")).toBeUndefined();
    expect(writableParameter(schema, "spectrum.detector")).toBeUndefined();
    const centre = writableParameter(schema, "spectrum.center");
    expect(mayWrite(centre, true)).toBe(true);
    expect(mayWrite(centre, false)).toBe(false);
    expect(mayWrite(undefined, true)).toBe(false);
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
  it("numbers the layer-2 state per trace", () => {
    expect(measureSegments(null)).toEqual([]);
    expect(measureSegments(header({ traces: [entry({ mode: "clear_write" })] }))).toEqual([]);
    expect(measureSegments(header({ traces: [entry({ count: 7, sweeps: 7 })] }))).toEqual(["T1 average 7/10"]);
    expect(measureSegments(header({ traces: [entry({ count: 30, sweeps: 30 })] }))).toEqual(["T1 average 10/10"]);
    expect(measureSegments(header({ traces: [entry({ count: 7, sweeps: 9 })] }))).toEqual(["T1 average 7/10, 2 sweeps missed"]);
    expect(measureSegments(header({ traces: [entry({ mode: "max_hold", count: 12, sweeps: 14 })] }))).toEqual(["T1 max hold 12 of 14 sweeps"]);
    expect(
      measureSegments(
        header({ traces: [entry({ mode: "min_hold", count: 3, sweeps: 3 }), entry({ id: 2, source: "u", mode: "view", count: 5, sweeps: 5 })], device_trace_mode: "max_hold" }),
      ),
    ).toEqual(["T1 min hold 3 sweeps", "T2 view", "on device max hold"]);
  });
  it("builds the provenance line from the device, the sweep, the layer-2 state and the calibration", () => {
    const schema: SchemaJson = { parameters: [{ id: "calibration.active", tag: "vna.calibration", type: "text" }] } as SchemaJson;
    const line = provenanceLine(
      frame({ device_sweep_count: 42, provenance: { "calibration.active": "SOLT" }, measure: header({ traces: [entry({ mode: "max_hold", count: 2, sweeps: 2 })] }) }),
      schema,
      "Sim",
    );
    expect(line).toMatch(/^Sim · \d\d:\d\d:\d\d · sweep 42 · T1 max hold 2 sweeps · calibration SOLT$/);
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
        { id: "M6", channel: "t", found: true, unit: "dBm", x: 100e6, y: -102.3, noise: -163.7, warnings: [] },
      ],
      "Hz",
      [],
    );
    expect(rows[0]).toMatchObject({ x: "100 MHz", y: "-40.04 dBm", delta: "" });
    expect(rows[1].delta).toBe("Δ -2.5 MHz, -71.96 dB");
    expect(rows[1].warnings).toBe("point spacing above RBW / 2");
    expect(rows[2].extra).toBe("99.985 MHz – 100.015 MHz, BW 30 kHz");
    expect(rows[3].y).toBe("-6.02 dB ∠ 90.0°");
    expect(rows[4]).toMatchObject({ x: "not found", y: "" });
    expect(rows[5].extra).toBe("-163.7 dBm/Hz");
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
    await state.updateTrace("spectrum", 1, { mode: "average", count: 20 });
    await state.update("spectrum", { markers: addMarker([], "peak") });
    await state.reset("spectrum");
    const sent = requests.filter((request) => request.method.startsWith("measure."));
    const averaged = defaultSettings().traces.map((trace) => (trace.id === 1 ? { ...trace, mode: "average" as const, count: 20 } : trace));
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", traces: averaged, excursion: 6, markers: [] });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", traces: averaged, excursion: 6, markers: [{ id: "M1", kind: "peak" }] });
    expect(sent[2]).toEqual({ method: "measure.reset", params: { device: "d1", stream: "spectrum" } });
    await state.update("spectrum", { markers: addMarker(state.of("spectrum").markers, "x", 95e6) });
    expect(state.active("spectrum")).toBe("M2");
    state.pick("spectrum", "M1");
    expect(state.active("spectrum")).toBe("M1");
    await state.update("spectrum", { markers: [{ id: "M2", kind: "x", x: 95e6 }] });
    expect(state.active("spectrum")).toBe("M2");
  });
  it("shares the chosen stream and the store's trace per session", () => {
    const client = { on: () => () => undefined, request: () => Promise.resolve({ devices: [] }) } as unknown as ProtocolClient;
    const pool = new SessionPool(client, "me");
    const state = measureOf(pool.acquire("d1"));
    expect(state.chosen).toBe("");
    state.pickStream("spectrum");
    expect(measureOf(pool.acquire("d1")).chosen).toBe("spectrum");
    expect(measureOf(pool.acquire("d2")).chosen).toBe("");
    expect(state.storeTrace("spectrum")).toBe(1);
    state.pickStoreTrace("spectrum", 3);
    expect(state.storeTrace("spectrum")).toBe(3);
  });
  it("shows a refusal", async () => {
    const client = {
      on: () => () => undefined,
      request: (method: string) => (method.startsWith("measure.") ? Promise.reject(new Error("trace 1: count is not within 2-10000")) : Promise.resolve({ devices: [] })),
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client, "me").acquire("d1"));
    await state.updateTrace("spectrum", 1, { count: 1 });
    expect(state.error).toContain("count");
  });
  it("toggles the shown slots per session and stream", () => {
    const client = { on: () => () => undefined, request: () => Promise.resolve({ devices: [] }) } as unknown as ProtocolClient;
    const pool = new SessionPool(client, "me");
    const state = measureOf(pool.acquire("d1"));
    expect(state.shownSlots("spectrum")).toEqual([]);
    state.toggleShow("spectrum", "MEM1");
    state.toggleShow("spectrum", "MEM3");
    expect(state.shownSlots("spectrum")).toEqual(["MEM1", "MEM3"]);
    state.toggleShow("spectrum", "MEM1");
    expect(state.shownSlots("spectrum")).toEqual(["MEM3"]);
    expect(state.shownSlots("zero")).toEqual([]);
    expect(measureOf(pool.acquire("d2")).shownSlots("spectrum")).toEqual([]);
  });
  it("keeps the file of a stored slot per session and stream, and drops it on clear and refusal", async () => {
    const file = frameFile();
    const client = {
      on: () => () => undefined,
      request: (method: string) => (method === "measure.store" || method === "measure.load" ? Promise.resolve({ file: { base64: file } }) : Promise.resolve({ devices: [] })),
    } as unknown as ProtocolClient;
    const pool = new SessionPool(client, "me");
    const state = measureOf(pool.acquire("d1"));
    await state.store("spectrum", "MEM1", 2);
    expect(state.fileOf("spectrum", "MEM1")?.header.time).toBe("2026-12-13T10:00:01.000000Z");
    expect(state.fileOf("spectrum", "MEM2")).toBeUndefined();
    expect(state.fileOf("zero", "MEM1")).toBeUndefined();
    expect(measureOf(pool.acquire("d2")).fileOf("spectrum", "MEM1")).toBeUndefined();
    await state.clear("spectrum", "MEM1");
    expect(state.fileOf("spectrum", "MEM1")).toBeUndefined();
    const failing = { on: () => () => undefined, request: () => Promise.reject(new Error("no frame yet")) } as unknown as ProtocolClient;
    const other = measureOf(new SessionPool(failing, "me").acquire("d1"));
    await other.store("spectrum", "MEM1", 1);
    expect(other.error).toContain("no frame yet");
    expect(other.fileOf("spectrum", "MEM1")).toBeUndefined();
  });
  it("sends the memory math with the whole settings of a stream", async () => {
    const requests: { method: string; params: Record<string, unknown> }[] = [];
    const client = {
      on: () => () => undefined,
      request(method: string, params: Record<string, unknown>) {
        requests.push({ method, params });
        return Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client, "me").acquire("d1"));
    await state.update("spectrum", { memory_math: "MEM1" });
    await state.update("spectrum", { memory_math: undefined });
    const sent = requests.filter((request) => request.method.startsWith("measure."));
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", traces: defaultSettings().traces, excursion: 6, markers: [], memory_math: "MEM1" });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", traces: defaultSettings().traces, excursion: 6, markers: [] });
  });
});

describe("memory traces", () => {
  it("starts with trace 1 clear/write and traces 2–6 blank", () => {
    expect(defaultSettings().traces).toEqual([
      { id: 1, source: "", mode: "clear_write", count: 10 },
      { id: 2, source: "", mode: "blank", count: 10 },
      { id: 3, source: "", mode: "blank", count: 10 },
      { id: 4, source: "", mode: "blank", count: 10 },
      { id: 5, source: "", mode: "blank", count: 10 },
      { id: 6, source: "", mode: "blank", count: 10 },
    ]);
  });
  it("draws the non-blank traces minus the hidden", () => {
    const traces: TraceSetting[] = defaultSettings().traces.map((trace) => (trace.id === 2 ? { ...trace, mode: "max_hold" } : trace));
    expect(shownTraces(traces, [])).toEqual([1, 2]);
    expect(shownTraces(traces, [2])).toEqual([1]);
    expect(shownTraces(traces, [1, 2])).toEqual([]);
  });
  it("sets the trace a marker sits on: the live trace or a memory slot", () => {
    const markers = [{ id: "M1", kind: "peak" as const }];
    expect(setMarkerTrace(markers, "M1", "MEM1")[0]).toEqual({ id: "M1", kind: "peak", trace: "MEM1" });
    expect(setMarkerTrace(markers, "M1", "")[0]).toEqual({ id: "M1", kind: "peak", trace: undefined });
    expect(setMarkerTraceNo(markers, "M1", 4)[0]).toEqual({ id: "M1", kind: "peak", trace: undefined, trace_no: 4 });
    expect(markerPlace({ id: "M1", kind: "peak", trace_no: 4 })).toBe("T4");
    expect(markerPlace({ id: "M1", kind: "peak", trace: "MEM2" })).toBe("MEM2");
  });
  it("inherits the active marker's trace number and channel in a relative addition", () => {
    const markers = [{ id: "M1", kind: "peak" as const, trace_no: 3, channel: "trace[2]" }];
    expect(addMarker(markers, "next_peak", undefined, "M1")[1]).toEqual({ id: "M2", kind: "next_peak", trace_no: 3, channel: "trace[2]", of: "M1" });
    expect(addMarker(markers, "ndb", 6, "M1")[1]).toEqual({ id: "M2", kind: "ndb", trace_no: 3, channel: "trace[2]", of: "M1", db: 6 });
    // An absolute addition sits on the stream's default trace.
    expect(addMarker(markers, "peak")[1]).toEqual({ id: "M2", kind: "peak" });
  });
  it("resolves a readout to its frame channel: the setting's channel, its trace's, or its source's first", () => {
    const traces: TraceSetting[] = [
      { id: 1, source: "", mode: "max_hold", count: 10 },
      { id: 2, source: "t2", mode: "average", count: 10 },
      { id: 3, source: "u", mode: "blank", count: 10 },
    ];
    const headerWith = (ids: number[]) => header({ traces: ids.map((id) => entry({ id, source: `t${id}` })) });
    const channelIds = ["t1", "t2", "u"];
    // Trace 1 sits on the entry's position, trace 2 on its own; a blank trace reads the first channel with its source.
    expect(readoutChannelIndex({ id: "M1", channel: "t1", found: true, unit: "dBm", warnings: [] }, { id: "M1", kind: "peak", trace_no: 1 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(0);
    expect(readoutChannelIndex({ id: "M2", channel: "t2", found: true, unit: "dBm", warnings: [] }, { id: "M2", kind: "peak", trace_no: 2 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(1);
    expect(readoutChannelIndex({ id: "M3", channel: "u", found: true, unit: "dBm", warnings: [] }, { id: "M3", kind: "peak", trace_no: 3 }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(2);
    // A channel setting wins over the trace, and a memory marker resolves to none.
    expect(readoutChannelIndex({ id: "M4", channel: "u", found: true, unit: "dBm", warnings: [] }, { id: "M4", kind: "peak", trace_no: 1, channel: "u" }, channelIds, headerWith([1, 2]), traces, "t1")).toBe(2);
    expect(readoutChannelIndex({ id: "M5", channel: "t1", found: true, unit: "dBm", warnings: [] }, { id: "M5", kind: "peak", trace: "MEM1" }, channelIds, headerWith([1, 2]), traces, "t1")).toBeNull();
  });
  it("matches x axes the way the trace math does: the unit and the points form", () => {
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 1, count: 2, unit: "Hz" })).toBe(true);
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 2, count: 2, unit: "Hz" })).toBe(false);
    expect(sameAxis({ start: 0, stop: 1, count: 2, unit: "Hz" }, { start: 0, stop: 1, count: 2, unit: "s" })).toBe(false);
    expect(sameAxis({ points: [1, 2], unit: "Hz" }, { points: [1, 2], unit: "Hz" })).toBe(true);
    expect(sameAxis({ points: [1, 2], unit: "Hz" }, { points: [1, 3], unit: "Hz" })).toBe(false);
    expect(sameAxis({ points: [], unit: "Hz" }, { start: 0, stop: 1, count: 0, unit: "Hz" })).toBe(false); // a grid never equals a points axis
  });
  it("lists the trace a marker is on: its layer-2 trace or the slot, joined from the setting", () => {
    const rows = markerRows(
      [
        { id: "M1", channel: "t", found: true, unit: "dBm", x: 100e6, y: -40, warnings: [] },
        { id: "M2", channel: "t", found: true, unit: "dBm", x: 100e6, y: 0.2, warnings: [] },
      ],
      "Hz",
      [{ id: "M1", kind: "peak", trace_no: 3 }, { id: "M2", kind: "peak", trace: "MEM1" }],
    );
    expect(rows[0].trace).toBe("T3");
    expect(rows[1].trace).toBe("MEM1");
    // A marker without a setting sits on the stream's default trace.
    expect(markerRows([{ id: "M1", channel: "t", found: true, unit: "dBm", x: 100e6, y: -40, warnings: [] }], "Hz", [])[0].trace).toBe("T1");
  });
  it("names each shown memory with its time in the provenance line", () => {
    const line = provenanceLine(frame(), {} as SchemaJson, "Sim", [{ slot: "MEM1", frame: frame({ time: "2026-12-13T12:03:44.000000Z" }) }]);
    expect(line).toMatch(/· MEM1 · \d\d:\d\d:\d\d/); // the clock is the local time of the stored frame's UTC
    expect(provenanceLine(frame(), {} as SchemaJson, "Sim")).not.toContain("MEM1");
  });
});
