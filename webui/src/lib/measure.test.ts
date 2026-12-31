import { describe, expect, it, vi } from "vitest";
import { addMarker } from "./markers";
import { newLimit } from "./limits";
import { distanceOfSeconds, moveFixtureUp, secondsOfDistance, speed_of_light, timeDomainNotice, type FixtureSetting, type MeasureHeader, type TimeDomainReadout, type TraceSetting } from "./measure";
import methods from "./fixtures/methods.json";
import { measureOf } from "./measure.svelte";
import type { ProtocolClient } from "./protocol";
import { SessionPool, type DeviceSession } from "./session.svelte";
import { timeBoxRule } from "./vna";

/** As the server encodes one: the header JSON, pad to 4 bytes, then two float32 samples. */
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

function withChannels(session: DeviceSession, channels = ["trace[1]", "trace[2]"]): DeviceSession {
  session.schema = { parameters: [], streams: [{ id: "spectrum", channels }] };
  return session;
}

/** With the layer-2 requests it sends. */
function recorded() {
  const sent: { method: string; params: Record<string, unknown> }[] = [];
  const client = {
    on: () => () => undefined,
    request: (method: string, params: Record<string, unknown>) => {
      if (method.startsWith("measure.") && method !== "measure.methods") {
        sent.push({ method, params });
      }
      return Promise.resolve(method === "measure.store" ? { file: { base64: frameFile() } } : { devices: [{ device: "d1", address: "sim:analyzer" }] });
    },
  } as unknown as ProtocolClient;
  const session = withChannels(new SessionPool(client).acquire("d1"));
  return { sent, session, state: measureOf(session) };
}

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
    const session = withChannels(new SessionPool(client).acquire("d1"));
    const state = measureOf(session);
    expect(measureOf(session)).toBe(state);
    await state.updateTrace("spectrum", 1, { mode: "average", count: 20 });
    await state.update("spectrum", { markers: addMarker([], "peak") });
    await state.reset("spectrum");
    const sent = requests.filter((request) => request.method.startsWith("measure.") && request.method !== "measure.methods");
    const traces = [{ id: 1, source: "trace[1]", mode: "average", count: 20 }, { id: 2, source: "trace[2]", mode: "clear_write", count: 10 }];
    expect(sent[0].params).toEqual({ device: "d1", stream: "spectrum", traces, excursion: 6, markers: [] });
    expect(sent[1].params).toEqual({ device: "d1", stream: "spectrum", traces, excursion: 6, markers: [{ id: "M1", kind: "peak" }] });
    expect(sent[2]).toEqual({ method: "measure.reset", params: { device: "d1", stream: "spectrum" } });
    await state.update("spectrum", { markers: addMarker(state.of("spectrum").markers, "x", 95e6) });
    expect(state.active("spectrum")).toBe("M2");
    state.pick("spectrum", "M1");
    expect(state.active("spectrum")).toBe("M1");
    await state.update("spectrum", { markers: [{ id: "M2", kind: "x", x: 95e6 }] });
    expect(state.active("spectrum")).toBe("M2");
  });
  it("normalises trace 1 on its memory and takes that away again", async () => {
    const { state, sent } = recorded();
    await state.normalise("spectrum");
    expect(sent.map(({ method }) => method)).toEqual(["measure.set", "measure.store", "measure.set"]); // the server knows no trace before the first settings
    expect(sent[1].params).toMatchObject({ trace: 1, memory: 1 });
    expect((sent[2].params.traces as TraceSetting[])[0]).toMatchObject({ id: 1, math: "-T1M1" });
    await state.normalise("spectrum");
    expect((sent[3].params.traces as TraceSetting[])[0]).toMatchObject({ id: 1, math: "" });
    expect(sent).toHaveLength(4);
    await state.memory.store("spectrum", 1);
    await state.normalise("spectrum");
    expect(sent.at(-2)!.params).toMatchObject({ trace: 1, memory: 1 }); // the same memory again
    expect(state.memory.of("spectrum").map(({ slot, name }) => [slot, name])).toEqual([[1, "Through"], [2, ""]]);
  });
  it("averages the measured trace for a measurement that wants it, and gives the mode back unless it was changed", async () => {
    const sent: Record<string, unknown>[] = [];
    const client = {
      on: () => () => undefined,
      request: (method: string, params: Record<string, unknown>) => {
        if (method === "measure.set") {
          sent.push(params);
        }
        return Promise.resolve({ devices: [], methods: methods.methods });
      },
    } as unknown as ProtocolClient;
    const state = measureOf(withChannels(new SessionPool(client).acquire("d1")));
    await vi.waitFor(() => expect(state.methods).not.toEqual([]));
    const mode = (): string => state.of("spectrum").traces[0].mode;
    const measure = (id?: string): Promise<boolean> => state.update("spectrum", { measurement: id === undefined ? undefined : { id, fields: {} } });

    await measure("toi");
    expect(mode()).toBe("average");
    expect(sent.at(-1)).not.toHaveProperty("raised", 1); // the server never hears of it
    expect(JSON.stringify(sent.at(-1))).not.toContain("raised");
    await measure("harmonics");
    await measure("peak_table");
    expect(mode()).toBe("average");
    await measure("obw");
    expect(mode()).toBe("clear_write");

    await measure("toi");
    await state.updateTrace("spectrum", 1, { mode: "max_hold" });
    await measure(undefined);
    expect(mode()).toBe("max_hold");

    await measure("toi");
    expect(mode()).toBe("max_hold"); // only a clear/write trace is turned
    await state.updateTrace("spectrum", 1, { mode: "clear_write" });
    await measure(undefined);
    await measure("toi");
    await state.updateTrace("spectrum", 1, { mode: "average" }); // picked by the user
    await measure(undefined);
    expect(mode()).toBe("average");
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
  it("forgets settings and memories when its device closed and opened again, as the server did", async () => {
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
    await state.memory.store("spectrum", 1);
    expect(state.memory.of("spectrum")).toHaveLength(1);
    session.noteWrite(40);
    closed({ device: "d1" });
    await vi.waitFor(() => expect(session.lastWriteSequence).toBe(0)); // revived: the new run's frames are not greyed
    expect(state.of("spectrum").markers).toEqual([]);
    expect(state.memory.of("spectrum")).toEqual([]);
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
    vi.stubGlobal("window", { sessionStorage: { getItem: (key: string) => storage.get(key) ?? null, setItem: (key: string, value: string) => storage.set(key, value) } });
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
    await first.state.update("spectrum", { markers: addMarker([], "peak"), traces: [{ id: 1, source: "trace[1]", mode: "max_hold", math: "-T1M1" }] });
    first.state.addTrace("spectrum");
    await vi.waitFor(() => expect(first.sent).toHaveLength(2));
    await Promise.resolve();
    await first.state.update("iq", { excursion: 9 });

    const second = await page();
    await second.state.restore();
    await second.state.restore();
    expect(second.sent).toHaveLength(1); // once, and only the stream the device has now
    expect(second.sent[0]).toMatchObject({ stream: "spectrum", markers: [{ id: "M1" }] });
    expect(second.sent[0].traces).toEqual([
      { id: 1, source: "trace[1]", mode: "max_hold", count: 10, math: "" },
      { id: 2, source: "trace[1]", mode: "average", count: 10 },
    ]);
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
  it("does not show a memory whose store is refused", async () => {
    const client = { on: () => () => undefined, request: (method: string) => (method === "measure.store" ? Promise.reject(new Error("no frame yet")) : Promise.resolve({ devices: [] })) } as unknown as ProtocolClient;
    const state = measureOf(new SessionPool(client).acquire("d1"));
    await state.memory.store("spectrum", 1);
    expect(state.error).toBe("no frame yet");
    expect(state.memory.of("spectrum")).toEqual([]);
  });
  it("shares the chosen stream per session", () => {
    const client = { on: () => () => undefined, request: () => Promise.resolve({ devices: [] }) } as unknown as ProtocolClient;
    const pool = new SessionPool(client);
    const state = measureOf(pool.acquire("d1"));
    expect(state.chosen).toBe("");
    state.chosen = "spectrum";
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
  it("keeps four memories of a trace, with a switch and a name of their own", async () => {
    const { state, sent } = recorded();
    for (let count = 0; count < 5; ++count) {
      await state.memory.store("spectrum", 2);
    }
    const slots = () => state.memory.of("spectrum").map(({ trace, slot, name, shown }) => [trace, slot, name, shown]);
    expect(slots()).toEqual([1, 2, 3, 4].map((slot) => [2, slot, "", true]));
    expect(state.error).toBe("All 4 memories of the trace are taken");
    expect(sent.filter(({ method }) => method === "measure.store").map(({ params }) => params.memory)).toEqual([1, 2, 3, 4]);
    const [first, second, third] = state.memory.of("spectrum", 2);
    expect(first.frame.header.time).toBe("2026-12-13T10:00:01.000000Z");
    state.memory.patch("spectrum", first, { shown: false });
    state.memory.rename("spectrum", second, " Filter ");
    state.memory.rename("spectrum", third, "Filter");
    expect(slots()).toEqual([[2, 1, "", false], [2, 2, "Filter", true], [2, 3, "Filter 2", true], [2, 4, "", true]]);
    state.memory.rename("spectrum", second, "");
    state.memory.rename("spectrum", third, "T2 mem 4");
    expect(slots().map((entry) => entry[2])).toEqual(["", "", "T2 mem 4 2", ""]);
    expect(state.memory.of("zero")).toEqual([]);
    await state.memory.clear("spectrum", [second]);
    expect(state.memory.freeSlot("spectrum", 2)).toBe(2);
    expect(state.memory.freeSlot("spectrum", 1)).toBe(1);
  });
  it("gives two quick clicks a memory each", async () => {
    const { state, sent } = recorded();
    await Promise.all([state.memory.store("spectrum", 2), state.memory.store("spectrum", 2)]);
    expect(sent.filter(({ method }) => method === "measure.store").map(({ params }) => params.memory)).toEqual([1, 2]);
    expect(state.memory.of("spectrum", 2).map(({ slot }) => slot).sort()).toEqual([1, 2]);
  });
  it("clears a memory with the math and the markers on it, of any trace", async () => {
    const { state, sent } = recorded();
    await state.memory.store("spectrum", 2);
    await state.memory.store("spectrum", 2);
    await state.updateTrace("spectrum", 1, { math: "+T2M1" });
    await state.updateTrace("spectrum", 2, { math: "-T2M2" });
    await state.update("spectrum", { markers: [{ id: "M1", kind: "peak", trace_no: 2, memory: 1 }, { id: "M2", kind: "peak", trace_no: 2, memory: 2 }] });
    await state.memory.clear("spectrum", state.memory.of("spectrum").slice(0, 1));
    expect(sent.at(-1)).toEqual({ method: "measure.clear", params: { device: "d1", stream: "spectrum", trace: 2, memory: 1 } });
    expect(state.of("spectrum").traces.map((trace) => trace.math ?? "")).toEqual(["", "-T2M2"]);
    expect(state.of("spectrum").markers.map((marker) => marker.memory)).toEqual([undefined, 2]);
    expect(state.memory.of("spectrum").map(({ slot }) => slot)).toEqual([2]);
  });
  it("adds an average of the first shown trace, and removes it with its memory and what hangs on it", async () => {
    const { state, sent } = recorded();
    state.toggleTrace("spectrum", 1);
    expect(state.addTrace("spectrum")).toBe(3);
    expect(state.of("spectrum").traces[2]).toEqual({ id: 3, source: "trace[2]", mode: "average", count: 10 });
    await state.memory.store("spectrum", 3);
    await state.updateTrace("spectrum", 1, { math: "-T3" });
    await state.update("spectrum", { markers: [{ id: "M1", kind: "peak", trace_no: 3, memory: 1 }] });
    await state.removeTrace("spectrum", 3);
    expect(sent.filter(({ method }) => method === "measure.clear").map(({ params }) => params.trace)).toEqual([3]);
    expect(state.of("spectrum").traces.map((trace) => [trace.id, trace.math ?? ""])).toEqual([[1, ""], [2, ""]]);
    expect(state.of("spectrum").markers).toEqual([{ id: "M1", kind: "peak", trace_no: 2 }]);
  });
  it("moves a removed trace's limit lines and ripple tables to its channel's plain trace", async () => {
    const { state, sent } = recorded();
    const id = state.addTrace("spectrum");
    await state.updateTrace("spectrum", id, { source: "trace[2]" });
    await state.update("spectrum", { limits: [{ id: "L1", trace_no: id }] as never, ripple: [{ id: "R1", trace_no: id }] as never });
    await state.removeTrace("spectrum", id);
    const last = sent.at(-1)!.params;
    expect(last.limits).toEqual([{ id: "L1", trace_no: 2 }]);
    expect(last.ripple).toEqual([{ id: "R1", trace_no: 2 }]);
  });
  it("drops the memory of a trace that reads another channel", async () => {
    const { state } = recorded();
    const id = state.addTrace("spectrum");
    await state.memory.store("spectrum", id);
    await state.updateTrace("spectrum", id, { source: "trace[2]" });
    expect(state.memory.of("spectrum", id)).toEqual([]);
  });
  it("sends the settings again when the stream's channels changed", async () => {
    const { state, sent, session } = recorded();
    await state.updateTrace("spectrum", 2, { mode: "max_hold" });
    withChannels(session, ["trace[1]"]);
    await state.restore();
    await state.restore();
    expect(sent.map(({ params }) => (params.traces as TraceSetting[]).map((trace) => trace.id))).toEqual([[1, 2], [1]]);
    withChannels(session, ["trace[1]", "trace[2]"]);
    expect(state.of("spectrum").traces[1].mode).toBe("max_hold"); // kept while its channel was away
  });
});

describe("the time domain's distance", () => {
  it("converts a typed distance to seconds with the velocity factor, and back", () => {
    // A reflection's round trip 2·d/(vf·c) and a transmission's one-way d/(vf·c); vf 0.66, a 1 m cable.
    expect(secondsOfDistance(1, 0.66)).toBeCloseTo((2 * 1) / (0.66 * speed_of_light), 15);
    expect(secondsOfDistance(1, 0.66, false)).toBeCloseTo(1 / (0.66 * speed_of_light), 15);
    expect(distanceOfSeconds(secondsOfDistance(1, 0.66), 0.66)).toBeCloseTo(1, 12);
    expect(distanceOfSeconds(secondsOfDistance(2.5, 1, false), 1, false)).toBeCloseTo(2.5, 12);
  });
  it("converts the typed start and stop with the rule the Distance switch and channel give", () => {
    // The boxes in metres follow the tile's Distance switch and the shown channel's kind: the same text on an S21 tile is half the
    // seconds of an S11 one.
    const reflection = timeBoxRule(true, "s11");
    const transmission = timeBoxRule(true, "s21");
    expect(secondsOfDistance(2, 0.66, reflection.reflection)).toBeCloseTo((2 * 2) / (0.66 * speed_of_light), 15);
    expect(secondsOfDistance(2, 0.66, transmission.reflection)).toBeCloseTo(2 / (0.66 * speed_of_light), 15);
    expect(distanceOfSeconds((2 * 2) / (0.66 * speed_of_light), 0.66, reflection.reflection)).toBeCloseTo(2, 12);
  });
  it("reads the time domain view's notice from the frame header", () => {
    // The reason is the view's empty-state text, the warnings go to the readout corner.
    const readout: TimeDomainReadout = {
      mode: "bandpass",
      reason: "",
      warnings: [],
      time: [0, 1e-8],
      distance: {},
      channels: [],
      faults: [],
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
});

describe("fixtures", () => {
  it("moves a fixture before the one ahead of it on its own port", () => {
    const fixture = (name: string, port: 1 | 2): FixtureSetting => ({ name, port, mode: "deembed", vna_side: 1, points: [] });
    const list = [fixture("a", 1), fixture("b", 2), fixture("c", 1)];
    expect(moveFixtureUp(list, 2).map((one) => one.name)).toEqual(["c", "b", "a"]);
    expect(moveFixtureUp(list, 1)).toBe(list);
  });
});

it("keeps what belongs to the setup at a preset, the level offset with it", async () => {
  const { sent, state } = recorded();
  await state.update("spectrum", { level_offset: 20, excursion: 3 });
  await (state as unknown as { preset(): Promise<void> }).preset();
  expect(sent.at(-1)).toMatchObject({ method: "measure.set", params: { level_offset: 20 } });
  expect(state.of("spectrum").excursion).not.toBe(3);
});
