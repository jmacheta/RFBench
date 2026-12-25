import { describe, expect, it, vi } from "vitest";
import { activeMarker, addMarker, addServerTraceAt, adoptMarkers, calibrationText, channelWindow, cornerRows, failingOf, limitLevel, addLimitPoint, defaultMeasurement, deleteMarker, detectorParameter, devTraces, offTraceSwitches, distanceOfSeconds, limitSummary, limitTooltip, markerKindLabel, markerPlace, markerSummary, mathLabel, measurementArt, measurementHeadline, measurementRows, measurements, measurementsFor, measurementValue, measureOfFrame, measureSegments, memorySummary, newLimit, newTransducer, noiseDetector, sFormatUnit, frameX, nextLimitId, nextMarkerId, nextRippleId, placeMarker, plotLevel, plotX, provenanceLine, readoutChannelIndex, rippleSummary, rippleTooltip, sameAxis, sampleLimitLine, moveFixtureUp, secondsOfDistance, setMarkerTrace, setMarkerTraceNo, setReference, setTrack, shownTraces, speed_of_light, timeDomainNotice, traceSummary, windowCentre, worstLimit, writableParameter, type FixtureSetting, type LimitSetting, type MeasureHeader, type MeasurementReadout, type PointFormats, type RippleBandSetting, type RippleTableSetting, type TimeDomainReadout, type TraceEntry, type TraceSetting } from "./measure";
import { measureOf } from "./measure.svelte";
import type { SchemaJson } from "./panel";
import type { DecodedFrame, ProtocolClient } from "./protocol";
import { SessionPool } from "./session.svelte";
import { timeBoxRule } from "./vna";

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
  view.setUint32(0, json.length, true); // the padding is not counted in the header length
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
    expect(writableParameter(schema, "spectrum.center")).toBeDefined();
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
  it("names the transducer chain and its warnings after the traces", () => {
    expect(
      measureSegments(header({ traces: [], transducers: { factors: [{ name: "cable", kind: "loss" }, { name: "horn", kind: "antenna" }], warnings: ["points outside the transducer tables have no value"] } })),
    ).toEqual(["transducers cable, horn", "points outside the transducer tables have no value"]);
  });
  it("adds a factor as a 0 dB loss across the window under the lowest free name, above 0 Hz", () => {
    expect(newTransducer([{ name: "T1", kind: "loss", points: [] }], 0, 3e9)).toEqual({ name: "T2", enabled: true, kind: "loss", points: [[1, 0], [3e9, 0]] });
  });
  it("builds the provenance line from the sweep, the layer-2 state and the calibration", () => {
    const schema: SchemaJson = { parameters: [{ id: "calibration.active", tag: "vna.calibration", type: "text" }] } as SchemaJson;
    const line = provenanceLine(
      frame({ device_sweep_count: 42, provenance: { "calibration.active": "SOLT" }, measure: header({ traces: [entry({ mode: "max_hold", count: 2, sweeps: 2 })] }) }),
      schema,
    );
    expect(line).toMatch(/^\d\d:\d\d:\d\d · sweep 42 · T1 max hold 2 sweeps · calibration SOLT$/);
    expect(provenanceLine(frame({ uncalibrated: true }), {} as SchemaJson)).toMatch(/· sweep 7 · uncalibrated$/);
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
  it("formats the readout corner lines: level, complex value, delta, active and not found", () => {
    const rows = cornerRows(
      [
        { id: "M1", channel: "t", found: true, unit: "dBm", x: 870.2e6, y: -24.04, warnings: [] },
        { id: "M2", channel: "t", found: true, unit: "dBm", x: 97.5e6, y: -112, dx: -2.5e6, dy: -71.96, warnings: ["point spacing above RBW / 2"] },
        { id: "M3", channel: "s21", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats: server_formats, warnings: [] },
        { id: "M4", channel: "t", found: false, unit: "dBm", warnings: ["out of window"] },
        { id: "M5", channel: "t", found: false, unit: "dBm", warnings: [] },
      ],
      "Hz",
      "M2",
      1e5,
    );
    expect(rows[0]).toMatchObject({ id: "M1", active: false, found: true, x: "870.2", xu: "MHz", y: "−24.0", yu: "dBm", delta: "", note: "" });
    expect(rows[1]).toMatchObject({ id: "M2", active: true, x: "97.5", xu: "MHz", y: "−112.0" });
    expect(rows[1].delta).toBe("Δ −2.5 MHz / −71.96 dB");
    expect(rows[2]).toMatchObject({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(rows[3]).toMatchObject({ found: false, note: "not found — out of window" });
    expect(rows[4]).toMatchObject({ found: false, note: "not found" });
  });
  it("shows interpolated marker positions in the prefix unit, not raw Hz", () => {
    const rows = cornerRows([{ id: "M2", channel: "t", found: true, unit: "dBm", x: 100678300, y: -50, dx: -3260650, dy: -1, warnings: [] }],
      "Hz",
      "",
      1e4,
    );
    expect(rows[0]).toMatchObject({ x: "100.68", xu: "MHz" });
    expect(rows[0].delta).toBe("Δ −3.26 MHz / −1.00 dB");
  });
  it("formats the corner's x in the frame's unit: seconds keep their SI form", () => {
    const rows = cornerRows([{ id: "M1", channel: "t", found: true, unit: "dBm", x: 0.012, y: -30, warnings: [] }], "s", "", 1e-3);
    expect(rows[0]).toMatchObject({ x: "12", xu: "ms" });
  });
  it("carries a noise marker's density and a found marker's warnings", () => {
    const rows = cornerRows([{ id: "M1", channel: "t", found: true, unit: "dBm", x: 100e6, y: -163.7, noise: -163.7, warnings: ["ENBW correction"] }],
      "Hz",
      "M1",
      1e4,
    );
    expect(rows[0]).toMatchObject({ extra: "−163.7 dBm/Hz", warn: "ENBW correction", note: "" });
  });
});

describe("noiseDetector", () => {
  const schema = {
    parameters: [{ id: "detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "peak", label: "Peak", tag_value: "peak" }, { id: "avg", label: "Average", tag_value: "rms" }] }],
  } as unknown as SchemaJson;
  it("names the write that lets a noise density be read, and nothing where it can be or never will", () => {
    expect(noiseDetector(schema, "trace[1]", { detector: "peak" })).toEqual({ id: "detector", value: "avg", label: "Average" });
    expect(noiseDetector(schema, "trace[1]", { detector: "avg" })).toBeNull();
    expect(noiseDetector({ parameters: [] } as unknown as SchemaJson, "trace[1]", {})).toBeNull();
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
    const session = new SessionPool(client).acquire("d1");
    const state = measureOf(session);
    expect(measureOf(session)).toBe(state);
    await state.updateTrace("spectrum", 1, { mode: "average", count: 20 });
    await state.update("spectrum", { markers: addMarker([], "peak") });
    await state.reset("spectrum");
    const sent = requests.filter((request) => request.method.startsWith("measure."));
    const six = [{ id: 1, mode: "average" as const, count: 20 }, ...[2, 3, 4, 5, 6].map((id) => ({ id, mode: "blank" as const, count: 10 }))];
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", traces: six, excursion: 6, markers: [] });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", traces: six, excursion: 6, markers: [{ id: "M1", kind: "peak" }] });
    expect(sent[2]).toEqual({ method: "measure.reset", params: { device: "d1", stream: "spectrum" } });
    await state.update("spectrum", { markers: addMarker(state.of("spectrum").markers, "x", 95e6) });
    expect(state.active("spectrum")).toBe("M2");
    state.pick("spectrum", "M1");
    expect(state.active("spectrum")).toBe("M1");
    await state.update("spectrum", { markers: [{ id: "M2", kind: "x", x: 95e6 }] });
    expect(state.active("spectrum")).toBe("M2");
  });
  it("normalises on the stream's memory math and takes it away again", async () => {
    const sent: [string, Record<string, unknown>][] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string, params: Record<string, unknown>) => {
        if (method.startsWith("measure.")) {
          sent.push([method, params]);
        }
        return Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.normalise("trace");
    expect(sent.map(([method]) => method)).toEqual(["measure.store", "measure.set"]);
    expect(sent[0][1]).toMatchObject({ slot: "MEM1", trace: 1 });
    expect(sent[1][1]).toMatchObject({ memory_math: "MEM1" });
    await state.normalise("trace");
    expect(sent[2]).toEqual(["measure.set", expect.objectContaining({ memory_math: undefined })]);
    expect(sent).toHaveLength(3);
  });
  it("takes a refused value back, so later changes are not refused for it", async () => {
    const sent: Record<string, unknown>[] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string, params: Record<string, unknown>) => {
        if (method !== "measure.set") {
          return Promise.resolve({ devices: [] });
        }
        sent.push(params);
        return params.excursion === -1 ? Promise.reject(new Error("excursion is negative")) : Promise.resolve({});
      },
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.update("spectrum", { excursion: 9 });
    await state.update("spectrum", { excursion: -1 });
    expect(state.error).toBe("excursion is negative");
    await state.update("spectrum", { markers: addMarker([], "peak") });
    expect(sent[2].excursion).toBe(9);
  });
  it("keeps a marker set while the answer to an earlier change is under way", async () => {
    const answers: ((answer: unknown) => void)[] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string) => (method === "measure.set" ? new Promise((resolve) => answers.push(resolve)) : Promise.resolve({ devices: [] })),
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    const first = state.update("spectrum", { markers: addMarker([], "peak") });
    const second = state.update("spectrum", { markers: addMarker(state.of("spectrum").markers, "x", 95e6) });
    answers[0]({ markers: [{ id: "M1", kind: "peak" }] });
    await first;
    expect(state.of("spectrum").markers.map((marker) => marker.id)).toEqual(["M1", "M2"]);
    answers[1]({ markers: [{ id: "M1", kind: "peak" }] });
    await second;
    expect(state.of("spectrum").markers.map((marker) => marker.id)).toEqual(["M1"]); // the last answer is the server's list
  });
  it("imports again when a change was sent while the import was under way", async () => {
    const answers: ((answer: unknown) => void)[] = [];
    const methods: string[] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string) => {
        methods.push(method);
        return method === "measure.limit.import" ? new Promise((resolve) => answers.push(resolve)) : Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    const done = state.importLimits("spectrum", new File(["{}"], "l.json"));
    await vi.waitFor(() => expect(answers).toHaveLength(1));
    await state.update("spectrum", { excursion: 9 }); // replaces the server's list without the file's line
    answers[0]({ limits: [newLimit([], 0, 1, "dBm")] });
    await vi.waitFor(() => expect(answers).toHaveLength(2));
    answers[1]({ limits: [newLimit([], 0, 2, "dBm")] });
    await done;
    expect(methods.filter((method) => method === "measure.limit.import")).toHaveLength(2);
    expect(state.of("spectrum").limits).toEqual([newLimit([], 0, 2, "dBm")]);
  });
  it("forgets settings and memory slots when its device closed and opened again, as the server did", async () => {
    let closed: (params: unknown) => void = () => undefined;
    const client = {
      on: (name: string, handler: (params: unknown) => void) => {
        if (name === "device.closed") {
          closed = handler;
        }
        return () => undefined;
      },
      request: (method: string) => Promise.resolve(method === "measure.store" ? { file: { base64: frameFile() } } : { devices: [{ device: "d1" }] }),
    } as unknown as ProtocolClient;
    const session = new SessionPool(client).acquire("d1");
    const state = measureOf(session);
    await state.update("spectrum", { markers: addMarker([], "peak") });
    await state.storeFrom("spectrum", 1);
    session.noteWrite(40);
    closed({ device: "d1" });
    await vi.waitFor(() => expect(session.isClosed).toBe(false));
    expect(state.of("spectrum").markers).toEqual([]);
    expect(state.fileOf("spectrum", "MEM1")).toBeUndefined();
    expect(state.shownSlots("spectrum")).toEqual([]);
    expect(session.lastWriteSequence).toBe(0); // the new run's frames are not greyed
  });
  it("watches again when a device whose first watch was refused opens", async () => {
    let open = false;
    const watches: string[] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string) => {
        if (method === "device.watch") {
          watches.push(open ? "taken" : "refused");
          return open ? Promise.resolve({}) : Promise.reject(new Error("no such device"));
        }
        return Promise.resolve({ devices: open ? [{ device: "d1", address: "file:a", label: "Recording a" }] : [] });
      },
    } as unknown as ProtocolClient;
    const pool = new SessionPool(client);
    const session = pool.acquire("d1");
    await vi.waitFor(() => expect(session.error).toBe("no such device"));
    open = true;
    pool.acquire("d1");
    await vi.waitFor(() => expect(session.deviceName).toContain("Recording a"));
    expect(watches).toEqual(["refused", "taken"]);
    expect(session.error).toBeNull();
  });
  it("brings an earlier page's markers and traces back, without the memories the server dropped", async () => {
    const storage = new Map<string, string>();
    vi.stubGlobal("sessionStorage", { getItem: (key: string) => storage.get(key) ?? null, setItem: (key: string, value: string) => storage.set(key, value) });
    const page = async () => {
      const sent: Record<string, unknown>[] = [];
      const handlers: Record<string, (params: unknown) => void> = {};
      const client = {
        on: (name: string, handler: (params: unknown) => void) => {
          handlers[name] = handler;
          return () => undefined;
        },
        request: (method: string, params: Record<string, unknown>) => {
          if (method === "measure.set") {
            sent.push(params);
          }
          return Promise.resolve({ devices: [{ device: "d1", address: "sim:analyzer" }] });
        },
      } as unknown as ProtocolClient;
      const session = new SessionPool(client).acquire("d1");
      const schema = (streams: string[]) => handlers["device.schema"]({ device: "d1", schema: { parameters: [], streams: streams.map((id) => ({ id, channels: ["trace[1]"] })) } });
      schema(["spectrum"]);
      await vi.waitFor(() => expect(session.listed).not.toBeNull());
      return { sent, schema, state: measureOf(session) };
    };
    const first = await page();
    await first.state.restore();
    expect(first.sent).toEqual([]);
    await first.state.update("spectrum", { markers: addMarker([], "peak"), memory_math: "MEM1" });
    first.state.addServerTrace("spectrum");
    await vi.waitFor(() => expect(first.sent).toHaveLength(2));
    await Promise.resolve();
    await first.state.update("iq", { excursion: 9 });

    const second = await page();
    await second.state.restore();
    await second.state.restore();
    expect(second.sent).toHaveLength(1); // once, and only the stream the device has now
    expect(second.sent[0]).toMatchObject({ stream: "spectrum", markers: [{ id: "M1" }] });
    expect(second.sent[0].memory_math).toBeUndefined();
    expect((second.sent[0].traces as TraceSetting[]).filter((trace) => trace.mode !== "blank").map((trace) => trace.source)).toEqual(["trace[1]", ""]);
    second.schema(["iq"]);
    await second.state.restore();
    expect(second.sent[1]).toMatchObject({ stream: "iq", excursion: 9 });

    // What the user has done before the settings came back stays.
    const third = await page();
    await third.state.update("spectrum", { markers: [] });
    await third.state.restore();
    expect(third.sent).toHaveLength(1);
    vi.unstubAllGlobals();
  });
  it("does not switch a slot's display on when the store is refused", async () => {
    const client = { on: () => () => undefined, request: (method: string) => (method === "measure.store" ? Promise.reject(new Error("no frame yet")) : Promise.resolve({ devices: [] })) } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.storeFrom("spectrum", 1);
    expect(state.shownSlots("spectrum")).toEqual([]);
  });
  it("shares the chosen stream per session", () => {
    const client = { on: () => () => undefined, request: () => Promise.resolve({ devices: [] }) } as unknown as ProtocolClient;
    const pool = new SessionPool(client);
    const state = measureOf(pool.acquire("d1"));
    expect(state.chosen).toBe("");
    state.pickStream("spectrum");
    expect(measureOf(pool.acquire("d1")).chosen).toBe("spectrum");
    expect(measureOf(pool.acquire("d2")).chosen).toBe("");
  });
  it("shows a refusal", async () => {
    const client = {
      on: () => () => undefined,
      request: (method: string) => (method.startsWith("measure.") ? Promise.reject(new Error("trace 1: count is not within 2-10000")) : Promise.resolve({ devices: [] })),
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.updateTrace("spectrum", 1, { count: 1 });
    expect(state.error).toContain("count");
  });
  it("toggles the shown slots per session and stream", () => {
    const client = { on: () => () => undefined, request: () => Promise.resolve({ devices: [] }) } as unknown as ProtocolClient;
    const pool = new SessionPool(client);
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
    const pool = new SessionPool(client);
    const state = measureOf(pool.acquire("d1"));
    await state.store("spectrum", "MEM1", 2);
    expect(state.fileOf("spectrum", "MEM1")?.header.time).toBe("2026-12-13T10:00:01.000000Z");
    expect(state.fileOf("spectrum", "MEM2")).toBeUndefined();
    expect(state.fileOf("zero", "MEM1")).toBeUndefined();
    expect(measureOf(pool.acquire("d2")).fileOf("spectrum", "MEM1")).toBeUndefined();
    await state.clear("spectrum", "MEM1");
    expect(state.fileOf("spectrum", "MEM1")).toBeUndefined();
    const failing = { on: () => () => undefined, request: () => Promise.reject(new Error("no frame yet")) } as unknown as ProtocolClient;
    const other = measureOf(new SessionPool(failing).acquire("d1"));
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
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.update("spectrum", { memory_math: "MEM1" });
    await state.update("spectrum", { memory_math: undefined });
    const sent = requests.filter((request) => request.method.startsWith("measure."));
    const six = [1, 2, 3, 4, 5, 6].map((id) => ({ id, mode: "blank" as const, count: 10 }));
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", traces: six, excursion: 6, markers: [], memory_math: "MEM1" });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", traces: six, excursion: 6, markers: [] });
  });
  it("adds a server trace with one id, never the placeholder twice", async () => {
    const requests: { method: string; params: Record<string, unknown> }[] = [];
    const client = {
      on: () => () => undefined,
      request(method: string, params: Record<string, unknown>) {
        requests.push({ method, params });
        return Promise.resolve({ devices: [] });
      },
    } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    expect(state.addServerTrace("spectrum")).toBe(1);
    expect(state.addServerTrace("spectrum")).toBe(2);
    const sent = requests.filter((request) => request.method === "measure.set");
    const pairs = (sent[1].params as { traces: TraceSetting[] }).traces.map((trace) => [trace.id, trace.mode]);
    expect(pairs).toEqual([
      [1, "clear_write"],
      [2, "clear_write"],
      [3, "blank"],
      [4, "blank"],
      [5, "blank"],
      [6, "blank"],
    ]);
  });
});

describe("memory traces", () => {
  const blanks: TraceSetting[] = [1, 2, 3, 4, 5, 6].map((id) => ({ id, mode: "blank" as const, count: 10 }));
  it("draws the non-blank traces minus the hidden", () => {
    const traces: TraceSetting[] = blanks.map((trace) => (trace.id === 1 ? { ...trace, mode: "clear_write" } : trace.id === 2 ? { ...trace, mode: "max_hold" } : trace));
    expect(shownTraces(traces, [])).toEqual([1, 2]);
    expect(shownTraces(traces, [2])).toEqual([1]);
    expect(shownTraces(traces, [1, 2])).toEqual([]);
  });
  it("adds a server trace at the lowest free number, replacing its placeholder", () => {
    expect(addServerTraceAt(blanks)).toEqual({ id: 1, traces: [{ id: 1, source: "", mode: "clear_write", count: 10, math: "" }, ...blanks.slice(1)] });
    const held = [{ id: 1, source: "trace[1]", mode: "clear_write" as const, count: 10, math: "" }, ...blanks.slice(1)];
    expect(addServerTraceAt(held)).toEqual({ id: 2, traces: [held[0], { id: 2, source: "", mode: "clear_write", count: 10, math: "" }, ...blanks.slice(2)] });
    const full = [1, 2, 3, 4, 5, 6].map((id) => ({ id, source: "", mode: "max_hold" as const, count: 10, math: "" }));
    expect(addServerTraceAt(full)).toBeNull();
    // T2 is the device's own trace while that is off: the server's takes the next number, and T2 only as the last one.
    expect(addServerTraceAt(held, [2, 3])?.id).toBe(4);
    expect(addServerTraceAt(full.map((trace) => (trace.id === 2 ? blanks[1] : trace)), [2])?.id).toBe(2);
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
  it("names each shown memory with its time in the provenance line", () => {
    const line = provenanceLine(frame(), {} as SchemaJson, [{ slot: "MEM1", frame: frame({ time: "2026-12-13T12:03:44.000000Z" }) }]);
    expect(line).toMatch(/· MEM1 · \d\d:\d\d:\d\d/); // the clock is the local time of the stored frame's UTC
    expect(provenanceLine(frame(), {} as SchemaJson)).not.toContain("MEM1");
  });
});

describe("device and server trace sections", () => {
  // A device whose schema gives its traces readable settings: trace[1] through the stream's detector and mode,
  // trace[2] through its own detector.
  const analyzer = {
    parameters: [
      { id: "detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "pos", label: "Positive peak" }] },
      { id: "trace[1].mode", tag: "spectrum.trace_mode", type: "choice", choices: [{ id: "average", label: "Average" }] },
      { id: "trace[1].average_count", tag: "spectrum.average_count", type: "integer" },
      { id: "trace[2].detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "neg", label: "Negative peak" }] },
    ],
    streams: [{ id: "spectrum", channels: ["trace[1]", "trace[2]", "i"] }],
  } as SchemaJson;
  it("lists every trace channel of the stream, with or without a parameter of its own, in channel order", () => {
    expect(devTraces(["trace[1]", "trace[2]", "trace[10]", "xTrace[1]", "trace[1]x", "i"])).toEqual([
      { number: 1, channel: "trace[1]" },
      { number: 2, channel: "trace[2]" },
      { number: 10, channel: "trace[10]" },
    ]);
    expect(devTraces(["i", "q"])).toEqual([]);
  });
  it("offers the switch of a device trace that is off, and none where no channel is a trace", () => {
    const off = { parameters: [{ id: "trace[2].enabled", type: "boolean" }] } as SchemaJson;
    expect(offTraceSwitches(off, ["trace[1]"]).map((parameter) => parameter.id)).toEqual(["trace[2].enabled"]);
    expect(offTraceSwitches(off, ["trace[1]", "trace[2]"])).toEqual([]);
    expect(offTraceSwitches(off, ["i"])).toEqual([]);
  });
  it("takes the detector of trace[1] from the stream and of trace[n] from its own parameter", () => {
    expect(detectorParameter(analyzer, "trace[1]")?.id).toBe("detector");
    expect(detectorParameter(analyzer, "trace[2]")?.id).toBe("trace[2].detector");
    expect(detectorParameter(analyzer, "i")).toBeUndefined();
    expect(detectorParameter(null, "trace[1]")).toBeUndefined();
  });
  it("summarises a device trace by its readable labels, never a raw id", () => {
    const trace: TraceSetting = { id: 1, source: "trace[1]", mode: "clear_write", count: 10 };
    expect(traceSummary(trace, "dev", analyzer, { detector: "pos", "trace[1].mode": "average", "trace[1].average_count": 5 })).toBe("Average · Positive peak · avg 5");
    expect(traceSummary(trace, "dev", analyzer, { detector: "pos" })).toBe("Positive peak");
    expect(traceSummary(trace, "dev", null, {})).toBe("");
  });
  it("summarises a server trace by its mode, average count and math", () => {
    expect(traceSummary({ id: 2, source: "trace[1]", mode: "max_hold", count: 10 }, "srv", null, {})).toBe("Max hold");
    expect(traceSummary({ id: 2, source: "trace[1]", mode: "average", count: 20 }, "srv", null, {})).toBe("Average · avg 20");
  });
  it("labels the math: Ta − Tb, Ta + Tb and Ta − MEMn", () => {
    expect(mathLabel("T2")).toBe("Ta − T2");
    expect(mathLabel("+T2")).toBe("Ta + T2");
    expect(mathLabel("MEM1")).toBe("Ta − MEM1");
  });
});

describe("marker and memory summaries", () => {
  it("labels every marker kind", () => {
    expect(markerKindLabel("x")).toBe("Fixed");
    expect(markerKindLabel("peak")).toBe("Peak");
    expect(markerKindLabel("min")).toBe("Min");
    expect(markerKindLabel("next_peak")).toBe("Next peak");
    expect(markerKindLabel("peak_left")).toBe("Peak left");
    expect(markerKindLabel("peak_right")).toBe("Peak right");
    expect(markerKindLabel("ndb")).toBe("N dB down");
    expect(markerKindLabel("noise")).toBe("Noise");
  });
  it("summarises a marker by kind, trace, delta reference and off", () => {
    expect(markerSummary({ id: "M2", kind: "next_peak", of: "M1", trace_no: 1, reference: "M1" })).toBe("Next peak · Δ M1");
    expect(markerSummary({ id: "M3", kind: "peak", enabled: false })).toBe("Peak · off");
    expect(markerSummary({ id: "M4", kind: "x", x: 95e6, trace: "MEM1" })).toBe("Fixed · MEM1");
  });
  it("adopts the server's effective marker list, keeping what it sent", () => {
    expect(
      adoptMarkers([
        { id: "M1", kind: "peak" },
        { id: "M2", kind: "next_peak", of: "M1", reference: "M1", trace_no: 1, track: false, enabled: true },
      ]),
    ).toEqual([
      { id: "M1", kind: "peak" },
      { id: "M2", kind: "next_peak", of: "M1", reference: "M1", trace_no: 1, track: false, enabled: true },
    ]);
    expect(adoptMarkers(undefined)).toEqual([]);
  });
  it("summarises a memory slot with its time and its stored trace, and none when it holds no frame", () => {
    expect(memorySummary(frame({ time: "2026-12-13T12:07:10.000000Z", measure: { trace: 2 } }))).toMatch(/^T2 · \d\d:\d\d:\d\d$/); // the clock is the local time of the stored frame's UTC
    expect(memorySummary(frame())).toMatch(/^T1 · \d\d:\d\d:\d\d$/);
    expect(memorySummary(undefined)).toBe("empty");
  });
});

describe("measure header", () => {
  it("carries a frame's measurement and per-trace math reasons", () => {
    const measure = header({ measurement: { id: "channel_power", value: -20, unit: "dBm", warnings: [] }, traces: [entry({ math_reason: "the math names its own trace" })] });
    const parsed = measureOfFrame(frame({ measure }));
    expect(parsed?.measurement).toEqual({ id: "channel_power", value: -20, unit: "dBm", warnings: [] });
    expect(parsed?.traces[0].math_reason).toBe("the math names its own trace");
  });
  it("reads the server's null levels as absent", () => {
    const measure = header({
      measurement: { id: "burst", unit: "dBm", value: null as unknown as number, warnings: [] }, // nlohmann writes null for −inf
    });
    const parsed = measureOfFrame(frame({ measure }));
    expect(parsed?.measurement?.value).toBeUndefined();
  });
  it("lists the measurements layer 2 computes, with their settings fields", () => {
    expect(measurements.map((descriptor) => descriptor.id)).toEqual([
      "channel_power",
      "aclr",
      "obw",
      "cnr",
      "harmonics",
      "toi",
      "peak_table",
      "phase_noise",
      "sem",
      "spurious",
      "cable_loss",
    ]);
    expect(measurements[0].fields.map((field) => field.id)).toEqual(["start", "stop"]);
    expect(measurements.find((descriptor) => descriptor.id === "cnr")?.fields.map((field) => field.id)).toEqual([
      "start",
      "stop",
      "noise_offset",
      "noise_bandwidth",
    ]);
    expect(measurements.find((descriptor) => descriptor.id === "harmonics")?.fields.map((field) => field.id)).toEqual([
      "fundamental",
      "count",
      "window",
    ]);
    // The cable loss reads a complex reflection channel, so only an S-parameter stream lists it.
    expect(measurements.find((descriptor) => descriptor.id === "cable_loss")?.fields.map((field) => field.id)).toEqual([
      "start",
      "stop",
      "length",
    ]);
    expect(measurementsFor("spectrum").map((descriptor) => descriptor.id)).not.toContain("cable_loss");
    expect(measurementsFor("sparam").map((descriptor) => descriptor.id)).toEqual(["cable_loss"]);
  });
});

// The measurement results: one readout of each kind, with the fields the tests read.
function readout(over: Partial<MeasurementReadout>): MeasurementReadout {
  return { id: "channel_power", unit: "dBm", warnings: [], ...over };
}

describe("measurement settings, table, corner and plot geometry", () => {
  it("starts a picked measurement with its kind's defaults around the schema's window", () => {
    expect(defaultMeasurement("channel_power", 88e6, 108e6)).toEqual({ id: "channel_power", start: 88e6, stop: 108e6 });
    expect(defaultMeasurement("aclr", 88e6, 108e6)).toEqual({ id: "aclr", start: 88e6, stop: 108e6, adjacent: [{ offset: 20e6, bandwidth: 20e6 }] });
    expect(defaultMeasurement("cnr", 88e6, 108e6)).toEqual({ id: "cnr", start: 88e6, stop: 108e6, noise_offset: 20e6, noise_bandwidth: 20e6 });
    expect(defaultMeasurement("obw", 88e6, 108e6)).toEqual({ id: "obw", mode: "percent", percent: 99 });
    expect(defaultMeasurement("harmonics", 88e6, 108e6)).toEqual({ id: "harmonics", count: 5, window: 0 });
    expect(defaultMeasurement("toi", 88e6, 108e6)).toEqual({ id: "toi", window: 0 });
    expect(defaultMeasurement("peak_table", 88e6, 108e6)).toEqual({ id: "peak_table", peaks: 10 });
  });
  it("shows the channel power's density in the result table", () => {
    expect(measurementRows(readout({ value: -40, density: -110.2 }), "Hz", "dBm")).toEqual([{ label: "Density", value: "−110.2 dBm/Hz" }]);
    expect(measurementRows(null, "Hz", "dBm")).toEqual([]);
  });
  it("shows every ACLR side's power and ratio in the result table", () => {
    const rows = measurementRows(
      readout({ id: "aclr", value: -13, adjacent: [{ offset: 4, bandwidth: 2, lower_power: -34.8, lower_ratio: -20, upper_power: -34.8, upper_ratio: -20 }] }),
      "Hz",
      "dBm",
    );
    expect(rows).toEqual([
      { label: "Channel power", value: "−13.0 dBm" },
      { label: "A1 lower", value: "−34.8 dBm" },
      { label: "A1 lower rel", value: "−20.0 dBc" },
      { label: "A1 upper", value: "−34.8 dBm" },
      { label: "A1 upper rel", value: "−20.0 dBc" },
    ]);
    expect(measurementRows(readout({ id: "aclr", adjacent: [{ offset: 4, bandwidth: 2 }] }), "Hz", "dBm")[0].value).toBe("outside the span");
  });
  it("says that a spurious search found nothing", () => {
    expect(measurementHeadline(readout({ id: "spurious", value: undefined, passed: true }))?.value).toBe("no spurs");
    expect(measurementHeadline(readout({ id: "spurious", value: undefined }))?.value).toBe("");
  });
  it("heads the ACLR with its worst side", () => {
    const adjacent = [{ offset: 4, bandwidth: 2, lower_ratio: -50, upper_ratio: -42.5 }, { offset: 8, bandwidth: 2, lower_ratio: -61 }];
    expect(measurementHeadline(readout({ id: "aclr", value: -13, adjacent }))).toMatchObject({ value: "−42.5", unit: "dBc" });
    expect(measurementHeadline(readout({ id: "aclr", value: -13, adjacent: [{ offset: 4, bandwidth: 2 }] }))).toMatchObject({ value: "" });
  });
  it("starts an ACLR where the bands beside the channel are in the sweep", () => {
    const span = { start: 0, stop: 100 };
    expect(channelWindow({ start: 40, stop: 50 }, span)).toEqual({ start: 40, stop: 50 });
    expect(channelWindow({ start: 0, stop: 100 }, span)).toEqual({ start: 40, stop: 60 });
    expect(channelWindow({ start: 85, stop: 95 }, span)).toEqual({ start: 40, stop: 60 });
    expect(channelWindow(null, span)).toEqual({ start: 40, stop: 60 });
  });
  it("shows the OBW's edges, centre and offset in the result table", () => {
    expect(measurementRows(readout({ id: "obw", value: 2, unit: "Hz", lower: 99.9e6, upper: 100.1e6, centre: 100e6, offset: 0 }), "Hz", "dBm")).toEqual([
      { label: "Lower", value: "99.9 MHz" },
      { label: "Upper", value: "100.1 MHz" },
      { label: "Center", value: "100 MHz" },
      { label: "Center offset", value: "0 Hz" },
    ]);
  });
  it("shows the CNR's carrier, noise, density and C/N0 in the result table", () => {
    const rows = measurementRows(readout({ id: "cnr", value: 31, unit: "dB", carrier: -43, noise: -43, density: -80, cn0: 37 }), "Hz", "dBm");
    expect(rows).toEqual([
      { label: "Carrier", value: "−43.0 dBm" },
      { label: "Noise power", value: "−43.0 dBm" },
      { label: "Noise density", value: "−80.0 dBm/Hz" },
      { label: "C/N0", value: "37.00 dB" },
    ]);
  });
  it("shows the fundamental, the harmonics and the THD in the result table", () => {
    const rows = measurementRows(
      readout({
        id: "harmonics",
        value: -20,
        fundamental_x: 100e6,
        harmonics: [
          { n: 2, x: 200e6, level: -10, reason: "" },
          { n: 3, reason: "outside span" },
        ],
        thd_percent: 31.6,
        thd_db: -10,
      }),
      "Hz",
      "dBm",
    );
    expect(rows).toEqual([
      { label: "f0", value: "100 MHz" },
      { label: "H2", value: "200 MHz" },
      { label: "H2 level", value: "−10.0 dBc" },
      { label: "H3", value: "outside span" },
      { label: "THD", value: "31.6 %" },
      { label: "THD", value: "−10.00 dB" },
    ]);
  });
  it("shows the tones, the IM3 products and the per-side TOI in the result table", () => {
    const rows = measurementRows(
      readout({
        id: "toi",
        value: -10,
        tone1_x: 20,
        tone1_power: -20,
        tone2_x: 40,
        tone2_power: -25,
        im3_lower: { x: 0, power: -50, toi: -5, reason: "" },
        im3_upper: { reason: "outside span" },
      }),
      "Hz",
      "dBm",
    );
    expect(rows).toEqual([
      { label: "Tone 1", value: "20 Hz" },
      { label: "Tone 1 level", value: "−20.0 dBm" },
      { label: "Tone 2", value: "40 Hz" },
      { label: "Tone 2 level", value: "−25.0 dBm" },
      { label: "IM3 lower", value: "0 Hz" },
      { label: "IM3 lower lvl", value: "−50.0 dBm" },
      { label: "TOI lower", value: "−5.0 dBm" },
      { label: "IM3 upper", value: "outside span" },
    ]);
  });
  it("lists the peak table's peaks in the result table", () => {
    expect(measurementRows(readout({ id: "peak_table", value: -10, peaks: [{ x: 1, y: -10 }, { x: 4, y: -20 }] }), "Hz", "dBm")).toEqual([
      { label: "P1", value: "1 Hz" },
      { label: "P1 level", value: "−10.0 dBm" },
      { label: "P2", value: "4 Hz" },
      { label: "P2 level", value: "−20.0 dBm" },
    ]);
    expect(measurementRows(readout({ id: "harmonics", thd_percent: 0.0740806 }), "Hz", "dBm")).toEqual([{ label: "THD", value: "0.0741 %" }]);
  });
  it("shows the headline value of the result table in the rows' forms", () => {
    expect(measurementValue(readout({ id: "aclr", value: -37.96, adjacent: [{ offset: 1, bandwidth: 1, lower_ratio: -61, upper_ratio: -52.04 }] }))).toBe("−52.0 dBc");
    expect(measurementValue(readout({ id: "obw", value: 40e3, unit: "Hz" }))).toBe("40 kHz");
    // A measured value is no exact decimal of any unit; it still takes the prefix that keeps the mantissa in 1..999.
    expect(measurementValue(readout({ id: "burst", value: 0.0016406712345678, unit: "s" }))).toBe("1.64067 ms");
    expect(measurementValue(null)).toBe("—");
  });
  it("headlines the measurement in the readout corner and shows the warnings without a value", () => {
    expect(measurementHeadline(readout({ value: -40.14, density: -110 }))).toEqual({ label: "Channel power", value: "−40.1", unit: "dBm", warnings: "" });
    expect(measurementHeadline(readout({ warnings: ["no RBW in the provenance"] }))).toEqual({
      label: "Channel power",
      value: "",
      unit: "",
      warnings: "no RBW in the provenance",
    });
    expect(measurementHeadline(readout({ id: "obw", value: 40000, unit: "Hz" }))).toEqual({ label: "OBW", value: "40", unit: "kHz", warnings: "" });
    expect(measurementHeadline(readout({ id: "obw", value: 40012.345678, unit: "Hz" }))).toEqual({ label: "OBW", value: "40.0123", unit: "kHz", warnings: "" });
    expect(measurementHeadline(readout({ id: "cnr", value: 31, unit: "dB" }))?.label).toBe("C/N");
    expect(measurementHeadline(null)).toBe(null);
  });
  it("draws the channel and adjacent bands of channel power, ACLR and CNR", () => {
    expect(measurementArt(readout({ value: -40 }), { id: "channel_power", start: 9e6, stop: 11e6 })).toEqual({
      bands: [{ from: 9e6, to: 11e6 }],
      lines: [],
      marks: [],
    });
    expect(
      measurementArt(readout({ id: "aclr", value: -40 }), { id: "aclr", start: 9e6, stop: 11e6, adjacent: [{ offset: 2e6, bandwidth: 1e6 }] }),
    ).toEqual({
      bands: [{ from: 9e6, to: 11e6 }, { from: 7.5e6, to: 8.5e6 }, { from: 11.5e6, to: 12.5e6 }],
      lines: [],
      marks: [],
    });
    expect(
      measurementArt(readout({ id: "cnr", value: 31, unit: "dB" }), { id: "cnr", start: 9e6, stop: 11e6, noise_offset: 4e6, noise_bandwidth: 1e6 }),
    ).toEqual({
      bands: [{ from: 9e6, to: 11e6 }, { from: 13.5e6, to: 14.5e6 }],
      lines: [],
      marks: [],
    });
    expect(measurementArt(null, { id: "channel_power", start: 0, stop: 1 })).toBe(null);
    expect(measurementArt(readout({ value: -40 }), undefined)).toBe(null);
  });
  it("draws the OBW edges as lines and the harmonics, tones and peaks as labelled marks", () => {
    expect(measurementArt(readout({ id: "obw", value: 2, unit: "Hz", lower: 9.9e6, upper: 10.1e6 }), { id: "obw" })).toEqual({
      bands: [],
      lines: [{ x: 9.9e6 }, { x: 10.1e6 }],
      marks: [],
    });
    expect(
      measurementArt(
        readout({ id: "harmonics", value: -20, fundamental_x: 100e6, harmonics: [{ n: 2, x: 200e6, level: -10, reason: "" }, { n: 3, reason: "outside span" }] }),
        { id: "harmonics" },
      ),
    ).toEqual({
      bands: [],
      lines: [],
      marks: [
        { x: 100e6, y: -20, label: "f0" },
        { x: 200e6, y: -30, label: "H2" },
      ],
    });
    expect(
      measurementArt(
        readout({ id: "toi", value: -10, tone1_x: 20, tone1_power: -20, tone2_x: 40, tone2_power: -25, im3_lower: { x: 0, power: -50, toi: -5, reason: "" } }),
        { id: "toi" },
      )?.marks,
    ).toEqual([
      { x: 20, y: -20, label: "f1" },
      { x: 40, y: -25, label: "f2" },
      { x: 0, y: -50, label: "IM3" },
    ]);
    expect(measurementArt(readout({ id: "peak_table", value: -10, peaks: [{ x: 1, y: -10 }, { x: 4, y: -20 }] }), { id: "peak_table" })?.marks).toEqual([
      { x: 1, y: -10, label: "P1" },
      { x: 4, y: -20, label: "P2" },
    ]);
  });
});

describe("zero-span measurements", () => {
  it("lists the zero-span kinds on a seconds axis and the spectrum kinds on any other", () => {
    expect(measurementsFor("zero_span").map((descriptor) => descriptor.id)).toEqual(["burst", "gate", "am"]);
    expect(measurementsFor("spectrum").map((descriptor) => descriptor.id)).toEqual(["channel_power", "aclr", "obw", "cnr", "harmonics", "toi", "peak_table", "phase_noise", "sem", "spurious"]);
  });
  it("starts the zero-span kinds with their defaults: a 3 dB threshold, no gate edges, no AM settings", () => {
    expect(defaultMeasurement("burst", 0, 0.001)).toEqual({ id: "burst", db: 3 });
    expect(defaultMeasurement("gate", 0, 0.001)).toEqual({ id: "gate" });
    expect(defaultMeasurement("am", 0, 0.001)).toEqual({ id: "am" });
  });
  it("shows the burst's off level, times, period, frequency and duty cycle in the result table", () => {
    const rows = measurementRows(
      readout({ id: "burst", value: -20, off_level: -60, rise_time: 8e-6, fall_time: 7.5e-6, width: 9e-3, period: 0.02, frequency: 50, duty_cycle: 45 }),
      "s",
      "dBm",
    );
    expect(rows).toEqual([
      { label: "Off level", value: "−60.0 dBm" },
      { label: "Rise", value: "8 µs" },
      { label: "Fall", value: "7.5 µs" },
      { label: "Width", value: "9 ms" },
      { label: "Period", value: "20 ms" },
      { label: "Rep. frequency", value: "50 Hz" },
      { label: "Duty cycle", value: "45 %" },
    ]);
  });
  it("shows the gate's peak and minimum in the result table", () => {
    expect(measurementRows(readout({ id: "gate", value: -10, peak: 0, min: -20 }), "s", "dBm")).toEqual([
      { label: "Peak", value: "0.0 dBm" },
      { label: "Min", value: "−20.0 dBm" },
    ]);
  });
  it("shows the AM envelope's frequency, Vmax and Vmin in the result table", () => {
    expect(measurementRows(readout({ id: "am", value: 50, unit: "%", frequency: 100, vmax: -10, vmin: -30 }), "s", "dBm")).toEqual([
      { label: "Modulation frequency", value: "100 Hz" },
      { label: "Vmax", value: "−10.0 dBm" },
      { label: "Vmin", value: "−30.0 dBm" },
    ]);
  });
  it("headlines the zero-span kinds in the readout corner", () => {
    expect(measurementHeadline(readout({ id: "burst", value: -20 }))).toEqual({ label: "Burst", value: "−20.0", unit: "dBm", warnings: "" });
    expect(measurementHeadline(readout({ id: "gate", value: -10 }))).toEqual({ label: "Gate", value: "−10.0", unit: "dBm", warnings: "" });
    expect(measurementHeadline(readout({ id: "am", value: 50, unit: "%" }))).toEqual({ label: "AM depth", value: "50.0", unit: "%", warnings: "" });
  });
  it("draws the burst's threshold line, on-period bands and edge marks", () => {
    expect(
      measurementArt(
        readout({
          id: "burst",
          value: -20,
          threshold: -23,
          on_periods: [{ start: 0.001, end: 0.002 }],
          rise_points: [{ x: 0.001, level: -26 }],
          fall_points: [{ x: 0.002, level: -26 }],
        }),
        { id: "burst" },
      ),
    ).toEqual({
      bands: [{ from: 0.001, to: 0.002 }],
      lines: [],
      hlines: [{ y: -23, dashed: true }],
      marks: [
        { x: 0.001, y: -26, label: "" },
        { x: 0.002, y: -26, label: "" },
      ],
    });
  });
  it("draws the gate's two lines and shaded interval, falling back to the frame for a missing edge", () => {
    expect(measurementArt(readout({ id: "gate", value: -10 }), { id: "gate", gate_start: 0.002, gate_stop: 0.004 })).toEqual({
      bands: [{ from: 0.002, to: 0.004 }],
      lines: [{ x: 0.002 }, { x: 0.004 }],
      marks: [],
    });
    // A gate with one edge, or the default gate, draws the missing edge at the frame's extent.
    expect(measurementArt(readout({ id: "gate", value: -10 }), { id: "gate", gate_start: 0.002 }, 0, 0.1)).toEqual({
      bands: [{ from: 0.002, to: 0.1 }],
      lines: [{ x: 0.002 }, { x: 0.1 }],
      marks: [],
    });
    expect(measurementArt(readout({ id: "gate", value: -10 }), { id: "gate" }, 0, 0.1)).toEqual({
      bands: [{ from: 0, to: 0.1 }],
      lines: [{ x: 0 }, { x: 0.1 }],
      marks: [],
    });
    expect(measurementArt(readout({ id: "gate", value: -10 }), { id: "gate" })).toEqual({ bands: [], lines: [], marks: [] });
  });
  it("draws the AM envelope's Vmax and Vmin as horizontal lines", () => {
    expect(measurementArt(readout({ id: "am", value: 50, unit: "%", vmax: -10, vmin: -30 }), { id: "am" })).toEqual({
      bands: [],
      lines: [],
      hlines: [{ y: -10 }, { y: -30 }],
      marks: [],
    });
  });
});

// A limit line across 1–2 MHz from −40 to −20 dBm, upper and linear by default.
function limit(over: Partial<LimitSetting> = {}): LimitSetting {
  return { id: "L1", kind: "upper", points: [{ x: 1e6, y: -40 }, { x: 2e6, y: -20 }], interp: "lin", unit: "dBm", ...over };
}

describe("limit lines", () => {
  it("names the next line after the highest number in use", () => {
    expect(nextLimitId([])).toBe("L1");
    expect(nextLimitId([limit(), { ...limit(), id: "L3" }])).toBe("L4");
    expect(nextLimitId([{ ...limit(), id: "span" }])).toBe("L1");
  });
  it("makes a new upper line at 0 across the window", () => {
    expect(limitLevel([-80, Number.NaN, -43.2, -71], "dBm")).toBe(-40);
    expect(limitLevel([-40], "dBm")).toBe(-30);
    expect(limitLevel([-3], "dBm", 0)).toBe(-5); // the reference level is the plot's upper edge
    expect(limitLevel([0.1, 0.3], "V")).toBe(0.3);
    expect(limitLevel([], "dBm")).toBe(0);
    expect(newLimit([limit()], 9e6, 1e7, "dBm")).toEqual({ id: "L2", kind: "upper", interp: "lin", unit: "dBm", points: [{ x: 9e6, y: 0 }, { x: 1e7, y: 0 }] });
  });
  it("summarises a line by kind, trace, unit and point count", () => {
    expect(limitSummary(limit())).toBe("Upper · T1 · dBm · 2 points");
    expect(limitSummary(limit({ kind: "lower", trace_no: 3, points: [{ x: 0, y: 0 }, { x: 1, y: 0 }, { x: 2, y: 0 }] }))).toBe("Lower · T3 · dBm · 3 points");
    expect(limitSummary(limit({ relative: true, reference: "ref_level" }))).toBe("Upper · T1 · dBm · 2 points · rel. ref level");
    expect(limitSummary(limit({ relative: true, reference: "M2" }))).toBe("Upper · T1 · dBm · 2 points · rel. M2");
  });
  it("samples a linear line at the frame x and stops at its range", () => {
    expect(sampleLimitLine(limit(), [1, 1.5, 2, 2.5], "MHz")).toEqual([-40, -30, -20, NaN]);
  });
  it("samples a log line in the log of x and refuses x at or below 0", () => {
    const log = limit({ points: [{ x: 1e6, y: -40 }, { x: 1e7, y: -20 }], interp: "log" });
    expect(sampleLimitLine(log, [1, 10], "MHz")).toEqual([-40, -20]);
    expect(sampleLimitLine(log, [1e5, 10], "MHz")).toEqual([NaN, -20]); // outside the line's range
    expect(sampleLimitLine(limit({ points: [{ x: 0, y: -40 }, { x: 1e7, y: -20 }], interp: "log" }), [1], "MHz")).toEqual([NaN]); // a log line cannot start at 0
  });
  it("moves a relative line with its reference", () => {
    const line = limit({ points: [{ x: 0, y: 0 }, { x: 1e6, y: 0 }], relative: true, reference: "M1" });
    expect(sampleLimitLine(line, [1, 2, 0.5], "MHz", 1e6, -10)).toEqual([-10, -10, NaN]);
  });
  it("takes the readout corner's worst margin from the evaluated lines", () => {
    expect(worstLimit(null)).toBe(null);
    const report = {
      passed: false,
      lines: [
        { id: "L1", name: "", reason: "the line's unit is not the trace's unit" },
        { id: "L2", name: "", reason: "", passed: true, worst_margin: -3, worst_x: 1e6, ranges: [], unit: "dBm" },
        { id: "L3", name: "", reason: "", passed: false, worst_margin: -10, worst_x: 2e6, ranges: [[2e6, 2e6] as [number, number]], unit: "dBm" },
      ],
    };
    expect(worstLimit(report)).toEqual({ passed: false, worst: -10, unit: "dB" });
    expect(worstLimit({ passed: true, lines: [{ id: "L1", name: "", reason: "skipped" }] })).toBe(null);
    // An SWR of +∞ against an upper line: the worst margin reads −inf and the corner shows −∞.
    expect(worstLimit({ passed: false, lines: [{ id: "L1", name: "", reason: "", passed: false, worst_margin: "-inf", worst_x: 0, ranges: [], unit: "" }] })).toEqual({ passed: false, worst: -Infinity, unit: "" });
  });
  it("names the failing lines in the badge's tooltip", () => {
    expect(limitTooltip({ passed: true, lines: [] })).toBe("limit lines pass");
    expect(limitTooltip({ passed: false, lines: [{ id: "L1", name: "", reason: "", passed: false, worst_margin: -10, worst_x: 0, ranges: [], unit: "dBm" }] })).toBe("L1 fails −10.00 dB");
    expect(limitTooltip({ passed: false, lines: [{ id: "L2", name: "mask", reason: "", passed: false, worst_x: 0, ranges: [], unit: "" }] })).toBe("mask fails");
    expect(limitTooltip({ passed: false, lines: [{ id: "L3", name: "", reason: "", passed: false, worst_margin: "-inf", worst_x: 0, ranges: [], unit: "" }] })).toBe("L3 fails −∞");
  });
});

// The server's formats of one complex point at 1 GHz, Γ = 0.5·j: −6.02 dB, 90°, SWR 3, Z = 30 + j40 Ω, delay 1 ns.
const server_formats: PointFormats = {
  logmag: -6.0206,
  mag: 0.5,
  phase: 90,
  unwrap: 90,
  re: 0,
  im: 0.5,
  swr: 3,
  rl: 6.0206,
  z_r: 30,
  z_x: 40,
  z_mag: 50,
  g: 0.012,
  b: -0.016,
  y_mag: 0.02,
  delay: 1e-9,
};

// One ripple band across 1–2 GHz with a 0.5 limit.
function band(): RippleBandSetting {
  return { f1: 1e9, f2: 2e9, max: 0.5 };
}

// A ripple table R1 on trace 1 in log mag with one band.
function rippleTable(over: Partial<RippleTableSetting> = {}): RippleTableSetting {
  return { id: "R1", trace_no: 1, bands: [band()], ...over };
}

describe("S-parameter formats and ripple", () => {
  // The corner's y of a complex marker in a tile's format, with the server's point formats.
  function row(format: string | undefined, over: Partial<PointFormats> = {}): { y: string; yu: string } {
    const rows = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats: { ...server_formats, ...over }, warnings: [] }],
      "Hz",
      "",
      1e4,
      format,
    );
    return { y: rows[0].y, yu: rows[0].yu };
  }
  it("shows the complex marker in the tile's format", () => {
    expect(row(undefined)).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("logmag")).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("magphase")).toEqual({ y: "−6.02", yu: "dB ∠ 90.0°" });
    expect(row("phase")).toEqual({ y: "90.0", yu: "°" });
    expect(row("vswr")).toEqual({ y: "3.00", yu: "" });
    expect(row("returnloss")).toEqual({ y: "6.02", yu: "dB" });
    expect(row("delay")).toEqual({ y: "1", yu: "ns" });
    expect(row("smith")).toEqual({ y: "30.00 + j40.00", yu: "Ω" });
    expect(row("polar")).toEqual({ y: "0.5000", yu: "∠ 90.0°" });
  });
  it("shows the infinities and NaN as symbols and a dash", () => {
    expect(row("smith", { z_r: "inf", z_x: "inf" })).toEqual({ y: "∞", yu: "Ω" });
    expect(row("vswr", { swr: "inf" })).toEqual({ y: "∞", yu: "" });
    expect(row("delay", { delay: "nan" })).toEqual({ y: "—", yu: "" });
    expect(row(undefined, { logmag: "-inf" })).toEqual({ y: "−∞", yu: "dB ∠ 90.0°" });
  });
  it("shows a dash for a complex marker whose frame carries no formats", () => {
    // The browser computes no format: without the server's `formats` the corner shows a dash.
    const bare = (format: string | undefined): { y: string; yu: string } => {
      const rows = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, warnings: [] }], "Hz", "", 1e4, format);
      return { y: rows[0].y, yu: rows[0].yu };
    };
    expect(bare("smith")).toEqual({ y: "—", yu: "" });
    expect(bare("vswr")).toEqual({ y: "—", yu: "" });
    expect(bare("returnloss")).toEqual({ y: "—", yu: "" });
    expect(bare("phase")).toEqual({ y: "—", yu: "" });
    expect(bare("delay")).toEqual({ y: "—", yu: "" });
    expect(bare(undefined)).toEqual({ y: "—", yu: "" });
  });
  it("names the next ripple table after the highest number in use", () => {
    expect(nextRippleId([])).toBe("R1");
    expect(nextRippleId([rippleTable(), { ...rippleTable(), id: "R3" }])).toBe("R4");
    expect(nextRippleId([{ ...rippleTable(), id: "band" }])).toBe("R1");
  });
  it("summarises a table by trace, format and band count", () => {
    expect(rippleSummary(rippleTable())).toBe("T1 · Log mag · 1 band");
    expect(rippleSummary(rippleTable({ trace_no: 3, format: "phase", bands: [band(), band()] }))).toBe("T3 · Phase · 2 bands");
  });
  it("names the failing bands in the badge's tooltip", () => {
    expect(rippleTooltip({ passed: true, tables: [] })).toBe("ripple bands pass");
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R1", name: "", reason: "", passed: false, unit: "dB", bands: [{ ...band(), passed: false, reason: "", measured: 0.7 }] }],
      }),
    ).toBe("band 1 of R1 fails 0.70 dB");
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R2", name: "mask", reason: "", bands: [{ ...band(), passed: false, reason: "the band holds no points" }] }],
      }),
    ).toBe("band 1 of mask fails");
    // A band holding an SWR of +∞ measures an infinite ripple.
    expect(
      rippleTooltip({
        passed: false,
        tables: [{ id: "R3", name: "", reason: "", passed: false, unit: "", bands: [{ ...band(), passed: false, reason: "", measured: "inf" }] }],
      }),
    ).toBe("band 1 of R3 fails ∞");
  });
});

describe("the time domain's distance and the cable loss", () => {
  it("converts a typed distance to seconds with the velocity factor, and back", () => {
    // A reflection's round trip 2·d/(vf·c) and a transmission's one-way d/(vf·c); vf 0.66, a 1 m cable.
    expect(secondsOfDistance(1, 0.66)).toBeCloseTo((2 * 1) / (0.66 * speed_of_light), 15);
    expect(secondsOfDistance(1, 0.66, false)).toBeCloseTo(1 / (0.66 * speed_of_light), 15);
    expect(distanceOfSeconds(secondsOfDistance(1, 0.66), 0.66)).toBeCloseTo(1, 12);
    expect(distanceOfSeconds(secondsOfDistance(2.5, 1, false), 1, false)).toBeCloseTo(2.5, 12);
  });
  it("converts the typed start and stop with the rule the Distance switch and channel give", () => {
    // The boxes in metres follow the tile's Distance switch, and the rule the shown channel's kind gives: a 2 m
    // reflection is the round trip 2·d/(vf·c), the same text on an S21 tile the one-way delay, half the seconds.
    const reflection = timeBoxRule(true, "s11");
    const transmission = timeBoxRule(true, "s21");
    expect(secondsOfDistance(2, 0.66, reflection.reflection)).toBeCloseTo((2 * 2) / (0.66 * speed_of_light), 15);
    expect(secondsOfDistance(2, 0.66, transmission.reflection)).toBeCloseTo(2 / (0.66 * speed_of_light), 15);
    expect(distanceOfSeconds((2 * 2) / (0.66 * speed_of_light), 0.66, reflection.reflection)).toBeCloseTo(2, 12);
  });
  it("reads the time domain view's notice from the frame header", () => {
    // The reason reads as the view's empty-state text, the warnings in the readout corner; a header without a time
    // domain result reads empty.
    const readout: TimeDomainReadout = {
      mode: "bandpass",
      reason: "",
      warnings: [],
      time: [0, 1e-8],
      distance: {},
      channels: {},
      faults: {},
    };
    const withTd = (time_domain: TimeDomainReadout | null): MeasureHeader => ({ traces: [], markers: [], time_domain });
    expect(timeDomainNotice(null)).toEqual({ reason: "", warnings: [] });
    expect(timeDomainNotice(undefined)).toEqual({ reason: "", warnings: [] });
    expect(timeDomainNotice(withTd(null))).toEqual({ reason: "", warnings: [] });
    expect(timeDomainNotice(withTd(readout))).toEqual({ reason: "", warnings: [] });
    expect(timeDomainNotice(withTd({ ...readout, reason: "the gate's stop is not above its start" }))).toEqual({
      reason: "the gate's stop is not above its start",
      warnings: [],
    });
    expect(timeDomainNotice(withTd({ ...readout, warnings: ["a NaN point is treated as 0"] }))).toEqual({
      reason: "",
      warnings: ["a NaN point is treated as 0"],
    });
  });
  it("shows the cable loss's result rows: the loss at both ends of the window and the loss per metre", () => {
    expect(measurementRows(readout({ id: "cable_loss", unit: "dB", value: 3.0103, start_loss: 2.8, stop_loss: 3.2 }), "Hz", "dBm")).toEqual([
      { label: "Loss at start", value: "2.80 dB" },
      { label: "Loss at stop", value: "3.20 dB" },
    ]);
    expect(
      measurementRows(readout({ id: "cable_loss", unit: "dB", value: 3.0103, start_loss: 2.8, stop_loss: 3.2, per_metre: 1.50515 }), "Hz", "dBm"),
    ).toEqual([
      { label: "Loss at start", value: "2.80 dB" },
      { label: "Loss at stop", value: "3.20 dB" },
      { label: "Loss per metre", value: "1.51 dB/m" },
    ]);
    expect(measurementRows(readout({ id: "cable_loss", unit: "dB", warnings: ["not a reflection"] }), "Hz", "dBm")).toEqual([]);
  });
});

describe("fixtures", () => {
  it("moves a fixture before the one ahead of it on its own port", () => {
    const fixture = (name: string, port: 1 | 2): FixtureSetting => ({ name, port, mode: "deembed", vna_side: 1, points: [] });
    const list = [fixture("a", 1), fixture("b", 2), fixture("c", 1)];
    expect(moveFixtureUp(list, 2).map((one) => one.name)).toEqual(["c", "b", "a"]);
    expect(moveFixtureUp(list, 1)).toBe(list);
  });
});

describe("a skipped limit line", () => {
  it("is neither pass nor fail and says why", () => {
    const report = { lines: [{ id: "L1", name: "", reason: "the line's unit is not the trace's unit" }] };
    expect(limitTooltip(report)).toBe("L1 not evaluated: the line's unit is not the trace's unit");
  });
});

describe("the Smith chart's marker readouts", () => {
  const formats = { z_r: 30, z_x: 40, z_mag: 50, g: 0.012, b: -0.016, y_mag: 0.02 } as unknown as PointFormats;
  const corner = (format: string) => {
    const [line] = cornerRows([{ id: "M1", channel: "s11", found: true, unit: "", x: 1e9, y: { re: 0, im: 0.5 }, formats, warnings: [] }], "Hz", "", 1e4, format);
    return `${line.y} ${line.yu}`;
  };

  it("reads |Z|, the admittance and |Y| from the server's formats", () => {
    expect(corner("smith_z_mag")).toBe("50.00 Ω |Z|");
    expect(corner("smith_y")).toBe("12.00 − j16.00 mS");
    expect(corner("smith_y_mag")).toBe("20.00 mS |Y|");
  });
});

describe("failingOf", () => {
  const entry = { id: "L1", name: "", passed: false, ranges: [[1e6, 2e6]] as [number, number][], worst_x: 1.5e6, reason: "" };

  it("gives a failing line's ranges and worst x in the plot's unit, and nothing for a passing one", () => {
    expect(failingOf(entry, "MHz")).toEqual({ ranges: [[1, 2]], worst: 1.5 });
    expect(failingOf({ ...entry, passed: true }, "MHz")).toBeUndefined();
  });
});

describe("addLimitPoint", () => {
  it("adds a tenth of the window further, not beyond its end", () => {
    expect(addLimitPoint([{ x: 0, y: 1 }, { x: 95, y: 2 }], 0, 100).at(-1)).toEqual({ x: 100, y: 2 });
    expect(addLimitPoint([{ x: 0, y: 1 }, { x: 50, y: 2 }], 0, 100).at(-1)).toEqual({ x: 60, y: 2 });
  });

  it("splits the last segment of a line that reaches the window's end", () => {
    expect(addLimitPoint([{ x: 0, y: -60 }, { x: 100, y: -40 }], 0, 100)).toEqual([{ x: 0, y: -60 }, { x: 50, y: -50 }, { x: 100, y: -40 }]);
  });
});

describe("the result table, field by field", () => {
  const rows = (over: Partial<MeasurementReadout>, x = "Hz", level = "dBm") => measurementRows(readout(over), x, level).map((row) => [row.label, row.value]);
  it("has a row only for what the readout carries", () => {
    for (const id of ["channel_power", "aclr", "obw", "cnr", "harmonics", "toi", "peak_table", "burst", "gate", "am", "cable_loss"] as const) {
      expect(rows({ id }), id).toEqual([]);
    }
    expect(measurementRows(null, "Hz", "dBm")).toEqual([]);
  });
  it("shows density, the adjacent bands and the OBW edges", () => {
    expect(rows({ density: -120.456 })).toEqual([["Density", "−120.5 dBm/Hz"]]);
    expect(rows({ id: "aclr", adjacent: [{ lower_power: -60, lower_ratio: -40 }, { upper_power: -50 }] as never })).toEqual([
      ["A1 lower", "−60.0 dBm"], ["A1 lower rel", "−40.0 dBc"], ["A1 upper", "outside the span"],
      ["A2 lower", "outside the span"], ["A2 upper", "−50.0 dBm"],
    ]);
    expect(rows({ id: "obw", lower: 1e6, upper: 2e6, centre: 1.5e6, offset: 0 })).toEqual([["Lower", "1 MHz"], ["Upper", "2 MHz"], ["Center", "1.5 MHz"], ["Center offset", "0 Hz"]]);
    expect(rows({ id: "cnr", carrier: -10, noise: -70, density: -130, cn0: 120 })).toEqual([["Carrier", "−10.0 dBm"], ["Noise power", "−70.0 dBm"], ["Noise density", "−130.0 dBm/Hz"], ["C/N0", "120.00 dB"]]);
  });
  it("shows harmonics, the two tones and the peaks", () => {
    expect(rows({ id: "harmonics", fundamental_x: 1e6, harmonics: [{ n: 2, x: 2e6, level: -30 }, { n: 3, x: 3e6, reason: "no x" }, { n: 4, level: -40, reason: "no level" }] as never, thd_percent: 1.23456, thd_db: -38 })).toEqual([
      ["f0", "1 MHz"], ["H2", "2 MHz"], ["H2 level", "−30.0 dBc"], ["H3", "no x"], ["H4", "no level"], ["THD", "1.23 %"], ["THD", "−38.00 dB"],
    ]);
    expect(rows({ id: "toi", tone1_x: 1e6, tone1_power: -10, tone2_x: 2e6, im3_lower: { x: 3e6, power: -60, toi: 15 } as never, im3_upper: { x: 4e6, reason: "out" } as never })).toEqual([
      ["Tone 1", "1 MHz"], ["Tone 1 level", "−10.0 dBm"], ["IM3 lower", "3 MHz"], ["IM3 lower lvl", "−60.0 dBm"], ["TOI lower", "15.0 dBm"], ["IM3 upper", "out"],
    ]);
    expect(rows({ id: "toi", tone2_power: -10 })).toEqual([]);
    expect(rows({ id: "peak_table", peaks: [{ x: 1e6, y: -10 }] })).toEqual([["P1", "1 MHz"], ["P1 level", "−10.0 dBm"]]);
  });
  it("shows the zero span's numbers one at a time", () => {
    const one = (over: Partial<MeasurementReadout>) => rows(over, "s", "V");
    expect(one({ id: "burst", threshold: -20 })).toEqual([["Threshold", "−20.0 dBm"]]);
    expect(one({ id: "burst", off_level: -80 })).toEqual([["Off level", "−80.0 dBm"]]);
    expect(one({ id: "burst", rise_time: 0.001, fall_time: 0.002, width: 0.003, period: 0.004 })).toEqual([["Rise", "1 ms"], ["Fall", "2 ms"], ["Width", "3 ms"], ["Period", "4 ms"]]);
    expect(one({ id: "burst", frequency: 1000 })).toEqual([["Rep. frequency", "1 kHz"]]);
    expect(one({ id: "burst", duty_cycle: 25 })).toEqual([["Duty cycle", "25 %"]]);
    expect(one({ id: "gate", peak: -1 })).toEqual([["Peak", "−1.0 dBm"]]);
    expect(one({ id: "gate", min: -2 })).toEqual([["Min", "−2.0 dBm"]]);
    expect(one({ id: "am", frequency: 1000 })).toEqual([["Modulation frequency", "1 kHz"]]);
    expect(one({ id: "am", vmax: 0.5 })).toEqual([["Vmax", "500 mV"]]);
    expect(one({ id: "am", vmin: 0.25 })).toEqual([["Vmin", "250 mV"]]);
    expect(one({ id: "cable_loss", start_loss: 1 })).toEqual([["Loss at start", "1.00 dB"]]);
    expect(one({ id: "cable_loss", stop_loss: 2 })).toEqual([["Loss at stop", "2.00 dB"]]);
    expect(one({ id: "cable_loss", per_metre: 0.5 })).toEqual([["Loss per metre", "0.50 dB/m"]]);
    expect(sFormatUnit("logmag")).toBe("dB");
    expect(sFormatUnit("swr")).toBe("");
  });
  it("shows a value in its unit's form and no value as a dash", () => {
    expect(measurementValue(null)).toBe("—");
    expect(measurementValue(readout({}))).toBe("—");
    expect(measurementValue(readout({ value: 1.5e6, unit: "Hz" }))).toBe("1.5 MHz");
    expect(measurementValue(readout({ value: 0.002, unit: "s" }))).toBe("2 ms");
    expect(measurementValue(readout({ value: 12.3456, unit: "%" }))).toBe("12.3 %");
    expect(measurementValue(readout({ value: 7, unit: "" }))).toBe("7");
    expect(measurementValue(readout({ value: 0.5, unit: "V" }))).toBe("500 mV");
    expect(measurementHeadline(null)).toBeNull();
    expect(measurementHeadline(readout({ warnings: ["a", "b"] }))).toEqual({ label: "Channel power", value: "", unit: "", warnings: "a; b" });
    expect(measurementHeadline(readout({ id: "obw", value: 2000, unit: "Hz" }))).toMatchObject({ value: "2", unit: "kHz" });
  });
});

describe("measurement geometry", () => {
  const art = (over: Partial<MeasurementReadout>, more: Record<string, unknown> = {}, from?: number, to?: number) =>
    measurementArt(readout(over), { id: over.id ?? "channel_power", start: 100, stop: 200, ...more }, from, to)!;
  it("draws nothing without a readout or a setting", () => {
    expect(measurementArt(null, { id: "channel_power" })).toBeNull();
    expect(measurementArt(readout({}), undefined)).toBeNull();
  });
  it("shades the channel, the adjacent bands about its centre and the noise band", () => {
    expect(art({}).bands).toEqual([{ from: 100, to: 200 }]);
    expect(art({ id: "aclr" }, { adjacent: [{ offset: 100, bandwidth: 20 }] }).bands).toEqual([{ from: 100, to: 200 }, { from: 40, to: 60 }, { from: 240, to: 260 }]);
    expect(art({ id: "aclr" }).bands).toHaveLength(1);
    expect(art({ id: "cnr" }, { noise_offset: 100, noise_bandwidth: 10 }).bands).toEqual([{ from: 100, to: 200 }, { from: 245, to: 255 }]);
  });
  it("marks only what the readout places", () => {
    expect(art({ id: "obw", lower: 1 }).lines).toEqual([{ x: 1 }]);
    expect(art({ id: "obw", upper: 2 }).lines).toEqual([{ x: 2 }]);
    expect(art({ id: "harmonics", fundamental_x: 5 }).marks).toEqual([]);
    expect(art({ id: "harmonics", value: -10, unit: "dBm", harmonics: [{ n: 2, x: 9 }, { n: 3, level: -3 }, { n: 4, x: 20, level: -30 }] as never }).marks).toEqual([{ x: 20, y: -40, label: "H4" }]);
    expect(art({ id: "harmonics", fundamental_x: 5, value: 1, unit: "V", harmonics: [{ n: 2, x: 9, level: -20 }] as never }).marks).toEqual([{ x: 5, y: 1, label: "f0" }, { x: 9, y: 0.1, label: "H2" }]);
    expect(art({ id: "harmonics", value: 2, unit: "W", harmonics: [{ n: 2, x: 9, level: -10 }] as never }).marks).toEqual([{ x: 9, y: 0.2, label: "H2" }]);
    expect(art({ id: "toi", tone1_x: 1, tone2_power: 2, im3_lower: { x: 3 } as never, im3_upper: { x: 4, power: 5 } as never }).marks).toEqual([{ x: 4, y: 5, label: "IM3" }]);
    expect(art({ id: "toi", tone1_x: 1, tone1_power: 2 }).marks).toEqual([{ x: 1, y: 2, label: "f1" }]);
    expect(art({ id: "peak_table", peaks: [{ x: 1, y: 2 }, { x: 3, y: 4 }] }).marks.map((mark) => mark.label)).toEqual(["P1", "P2"]);
  });
  it("draws a burst's threshold, periods and edges, and a gate over the frame where its ends are not set", () => {
    const burst = art({ id: "burst", threshold: -3, on_periods: [{ start: 1, end: 2 }], rise_points: [{ x: 1, level: 5 }], fall_points: [{ x: 2, level: 6 }] });
    expect(burst).toMatchObject({ hlines: [{ y: -3, dashed: true }], bands: [{ from: 1, to: 2 }], marks: [{ x: 1, y: 5, label: "" }, { x: 2, y: 6, label: "" }] });
    expect(art({ id: "burst" })).toEqual({ bands: [], lines: [], marks: [] });
    expect(art({ id: "gate" }, { gate_start: 3 }, 0, 9)).toMatchObject({ lines: [{ x: 3 }, { x: 9 }], bands: [{ from: 3, to: 9 }] });
    expect(art({ id: "gate" }, { gate_stop: 4 }, 1).bands).toEqual([{ from: 1, to: 4 }]);
    expect(art({ id: "gate" }, {}, 1).lines).toEqual([]);
    expect(art({ id: "am", vmax: 2 }).hlines).toEqual([expect.objectContaining({ y: 2 })]);
    expect(art({ id: "am", vmin: 1 }).hlines).toEqual([expect.objectContaining({ y: 1 })]);
    expect(art({ id: "am" }).hlines ?? []).toEqual([]);
  });
});

describe("marker edits", () => {
  const chain = [
    { id: "M1", kind: "peak" as const },
    { id: "M2", kind: "next_peak" as const, of: "M1" },
    { id: "M3", kind: "next_peak" as const, of: "M2" },
    { id: "M4", kind: "peak" as const, reference: "M2" },
    { id: "M5", kind: "x" as const, x: 1, reference: "M4" },
  ];
  it("deletes what hangs on a marker and only the deltas to the deleted", () => {
    expect(deleteMarker(chain, "M1")).toEqual([{ id: "M4", kind: "peak", reference: undefined }, { id: "M5", kind: "x", x: 1, reference: "M4" }]);
  });
  it("changes only the marker named", () => {
    expect(setTrack(chain, "M2", false).map((marker) => marker.track)).toEqual([undefined, false, undefined, undefined, undefined]);
    expect(setReference(chain, "M1", "M5")[0].reference).toBe("M5");
    expect(setReference(chain, "M4", "")[3].reference).toBeUndefined();
    expect(setReference(chain, "M4", "")[4].reference).toBe("M4");
    expect(setMarkerTrace(chain, "M1", "MEM1").map((marker) => marker.trace)).toEqual(["MEM1", undefined, undefined, undefined, undefined]);
    expect(setMarkerTrace(chain, "M1", "")[0].trace).toBeUndefined();
    expect(setMarkerTraceNo(chain, "M2", 3).map((marker) => marker.trace_no)).toEqual([undefined, 3, undefined, undefined, undefined]);
  });
  it("places a fixed marker or a new one, leaving the others", () => {
    expect(placeMarker(chain, "M5", 7)[4]).toEqual({ id: "M5", kind: "x", x: 7, reference: "M4" });
    expect(placeMarker(chain, "M5", 7)[0]).toBe(chain[0]);
    expect(placeMarker(chain, "", 7).at(-1)).toEqual({ id: "M6", kind: "x", x: 7 });
    expect(placeMarker(chain, "", 7, "c", 2).at(-1)).toEqual({ id: "M6", kind: "x", channel: "c", trace_no: 2, x: 7 });
  });
  it("adopts every field the server answers with, and no other", () => {
    const full = { id: "M1", kind: "ndb" as const, channel: "c", trace: "MEM1", trace_no: 2, x: 0, of: "M0", db: 0, reference: "M2", track: false, enabled: false };
    expect(adoptMarkers([full])).toEqual([full]);
    expect(Object.keys(adoptMarkers([{ id: "M1", kind: "peak" }])[0])).toEqual(["id", "kind"]);
    expect(adoptMarkers(undefined)).toEqual([]);
  });
});

describe("limit line sampling and verdict texts", () => {
  it("follows the middle segments, linearly or on a log axis, shifted", () => {
    const line = limit({ points: [{ x: 1, y: 0 }, { x: 10, y: 10 }, { x: 100, y: 30 }, { x: 1000, y: 0 }] });
    expect(sampleLimitLine(line, [0, 1, 5.5, 10, 55, 100, 550, 1000, 1001], "Hz")).toEqual([NaN, 0, 5, 10, 20, 30, 15, 0, NaN]);
    const log = sampleLimitLine({ ...line, interp: "log" }, [Math.sqrt(10), Math.sqrt(1000)], "Hz");
    expect(log[0]).toBeCloseTo(5);
    expect(log[1]).toBeCloseTo(20);
    expect(sampleLimitLine(line, [105.5], "Hz", 100, 3)).toEqual([8]);
    expect(sampleLimitLine(limit({ points: [{ x: 5, y: 1 }, { x: 5, y: 2 }] }), [5], "Hz", 0, 1)).toEqual([2]);
    expect(sampleLimitLine({ ...limit({ points: [{ x: 0, y: 1 }, { x: 5, y: 2 }] }), interp: "log" }, [2], "Hz")).toEqual([NaN]);
  });
  it("takes the smallest evaluated margin", () => {
    const line = (worst_margin: number | string | undefined, unit?: string) => ({ id: "L", name: "", reason: "", passed: false, worst_margin, unit, ranges: [] });
    expect(worstLimit(null)).toBeNull();
    expect(worstLimit(undefined)).toBeNull();
    expect(worstLimit({ passed: false, lines: [line("nan"), line(undefined)] })).toBeNull();
    expect(worstLimit({ passed: false, lines: [line(2, "dB"), line("-inf", "dBm"), line(-5)] })).toEqual({ passed: false, worst: -Infinity, unit: "dB" });
    expect(worstLimit({ passed: true, lines: [line(2), line(3, "V")] })).toEqual({ passed: true, worst: 2, unit: "" });
  });
  it("words failing lines and bands with what they measured", () => {
    const line = { id: "L1", name: "", reason: "", passed: false, worst_margin: "nan", ranges: [] };
    expect(limitTooltip({ passed: false, lines: [line, { ...line, id: "L2", name: "mask", worst_margin: -1, unit: "dB" }] })).toBe("L1 fails; mask fails −1.00 dB");
    expect(limitTooltip({ lines: [{ ...line, passed: undefined, reason: "no points" }] })).toBe("L1 not evaluated: no points");
    const band = (measured: number | string | undefined) => ({ f1: 0, f2: 1, max: 1, passed: false, reason: "", measured });
    const table = { id: "R1", name: "", reason: "", passed: false, unit: "dB", bands: [band(1.234), band("inf"), band("-inf"), band("nan"), band(undefined)] };
    expect(rippleTooltip({ passed: false, tables: [table] })).toBe(
      "band 1 of R1 fails 1.23 dB; band 2 of R1 fails ∞ dB; band 3 of R1 fails −∞ dB; band 4 of R1 fails — dB; band 5 of R1 fails",
    );
    expect(rippleTooltip({ passed: false, tables: [{ ...table, name: "flat", unit: "", bands: [band(2)] }] })).toBe("band 1 of flat fails 2.00");
    expect(rippleTooltip({ passed: true, tables: [{ ...table, bands: [{ ...band(1), passed: true }] }] })).toBe("ripple bands pass");
  });
});

describe("device traces and their captions", () => {
  const schema = (ids: string[]): SchemaJson => ({ parameters: ids.map((id) => ({ id })) });
  it("lists the switches of traces that deliver no channel, on a stream of traces only", () => {
    const switches = schema(["trace[1].enabled", "trace[12].enabled", "trace[2].enabled.x", "xTrace[3].enabled"]);
    expect(offTraceSwitches(switches, ["trace[1]"]).map((entry) => entry.id)).toEqual(["trace[12].enabled"]);
    expect(offTraceSwitches(switches, ["s11", "trace[1]x"])).toEqual([]);
    expect(offTraceSwitches(null, ["trace[1]"])).toEqual([]);
  });
});

describe("frame texts", () => {
  it("scales x to the plot and back, and reads a complex level in dB", () => {
    expect(plotX(2e6, "MHz")).toBe(2);
    expect(frameX(2, "MHz")).toBe(2e6);
    expect(frameX(2, "s")).toBe(2);
    expect(plotLevel(undefined)).toBeNull();
    expect(plotLevel(-3)).toBe(-3);
    expect(plotLevel({ re: 3, im: 4 })).toBeCloseTo(13.979, 3);
  });
  it("names the transducers that are on, with their chosen factor", () => {
    const schema: SchemaJson = {
      parameters: [
        { id: "cal", tag: "vna.calibration" },
        { id: "a.state", tag: "correction.transducer", type: "boolean" },
        { id: "a.select", tag: "correction.transducer", type: "choice", choices: [{ id: "h", label: "Horn", tag_value: "" }] },
        { id: "b.state", tag: "correction.transducer", type: "boolean" },
      ],
    };
    const texts = (provenance: Record<string, unknown>) => calibrationText(frame({ provenance }), schema);
    expect(texts({})).toEqual([]);
    expect(texts({ cal: "SOL 1.5", "a.state": true, "a.select": "h", "b.state": true })).toEqual(["calibration SOL 1.5", "transducer Horn", "transducer on"]);
    expect(texts({ "a.state": true, "a.select": "other" })).toEqual(["transducer other"]);
    expect(texts({ "a.state": false })).toEqual([]);
  });
  it("shows the bin bandwidth of a computed spectrum and the clock of a stored memory", () => {
    const line = provenanceLine(frame({ provenance: { "fft.rbw": 1000 }, time: "x" }), {}, [{ slot: "MEM1", frame: frame({ time: "x" }) }]);
    expect(line).toBe("sweep 7 · RBW 1 kHz · MEM1");
    expect(memorySummary(undefined)).toBe("empty");
    expect(memorySummary(frame({ time: "x" }))).toBe("T1");
  });
  it("drops the null levels of a measurement readout", () => {
    const measure = measureOfFrame(frame({ measure: { traces: [], measurement: { id: "cnr", carrier: null, noise: -3 } } }));
    expect(measure?.measurement).toEqual({ id: "cnr", noise: -3 });
    expect(measureOfFrame(frame({ measure: { traces: [], measurement: null } }))?.measurement).toBeNull();
    expect(measureOfFrame(null)).toBeNull();
  });
  it("tells axes apart by unit, form, points and grid", () => {
    const grid = { unit: "Hz", start: 0, stop: 1, count: 2 };
    expect(sameAxis(grid, { ...grid })).toBe(true);
    for (const other of [{ ...grid, unit: "s" }, { ...grid, start: 1 }, { ...grid, stop: 2 }, { ...grid, count: 3 }, { unit: "Hz", points: [0, 1] }]) {
      expect(sameAxis(grid, other), JSON.stringify(other)).toBe(false);
    }
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0, 1] })).toBe(true);
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0, 2] })).toBe(false);
    expect(sameAxis({ unit: "Hz", points: [0, 1] }, { unit: "Hz", points: [0] })).toBe(false);
    expect(sameAxis(undefined, undefined)).toBe(true);
    expect(sameAxis(grid, undefined)).toBe(false);
    expect(sameAxis(undefined, grid)).toBe(false);
  });
  it("counts which channel a marker reads", () => {
    const found = { id: "M1", found: true, warnings: [], unit: "dBm" };
    const index = (setting: object | undefined, channels = ["a", "b"], header: MeasureHeader | null = null, traces: TraceSetting[] = []) =>
      readoutChannelIndex(found as never, setting as never, channels, header, traces, "b");
    expect(index(undefined)).toBe(1);
    expect(index({ trace: "" })).toBe(1);
    expect(index({ trace: "MEM1" })).toBeNull();
    expect(index({ channel: "a" })).toBe(0);
    expect(index({ channel: "c" })).toBeNull();
    expect(index({ trace_no: 2 }, ["a", "b"], null, [{ source: "" } as TraceSetting, { source: "a" } as TraceSetting])).toBe(0);
    expect(index({ trace_no: 2 }, ["a"], null, [])).toBeNull();
    expect(readoutChannelIndex({ ...found, found: false } as never, undefined, ["b"], null, [], "b")).toBeNull();
  });
  it("adds a segment per processing trace, then the device's average and the corrections", () => {
    const entries = [
      entry({ id: 1, mode: "average", count: 12, sweeps: 12, average_count: 10 }),
      entry({ id: 2, mode: "max_hold", count: 1, sweeps: 1 }),
      entry({ id: 3, mode: "min_hold", count: 3, sweeps: 5 }),
      entry({ id: 4, mode: "min_hold", count: 2, sweeps: 2 }),
      entry({ id: 5, mode: "clear_write" }),
    ];
    expect(measureSegments(header({ traces: entries, device_trace_mode: "max_hold", transducers: { factors: [{ name: "T1" } as never, { name: "T2" } as never], warnings: ["w"] }, deembed: { warnings: ["d"] } as never }))).toEqual([
      "T1 average 10/10", "T2 max hold 1 sweep", "T3 min hold 3 of 5 sweeps", "T4 min hold 2 sweeps", "on device max hold", "transducers T1, T2", "w", "d",
    ]);
    expect(measureSegments(null)).toEqual([]);
  });
  it("words a marker's and a limit's summary", () => {
    expect(markerSummary({ id: "M1", kind: "peak", reference: "", enabled: true })).toBe("Peak");
    expect(markerSummary({ id: "M1", kind: "noise", trace_no: 2, reference: "M2", enabled: false })).toBe("Noise · T2 · Δ M2 · off");
    expect(limitSummary(limit({ relative: true }))).toContain("rel. ");
    expect(limitSummary(limit({ kind: "lower", trace_no: 3, relative: true, reference: "ref_level" }))).toBe("Lower · T3 · dBm · 2 points · rel. ref level");
  });
});
