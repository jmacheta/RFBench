import { describe, expect, it, vi } from "vitest";
import type { ProtocolClient } from "./protocol";
import { actionModel } from "./panel";
import { downloadBlob } from "./download";
import { SessionPool } from "./session.svelte";

vi.mock("./download", async (original) => ({ ...(await original<object>()), downloadBlob: vi.fn() }));

/** Records its requests and lets a test send events. */
function fakeClient(open: string[] = []) {
  const handlers = new Map<string, Set<(params: unknown) => void>>();
  const requests: { method: string; params: unknown }[] = [];
  let operations = 0;
  const refused = new Set<string>(); // methods the server turns down
  const client = {
    on(name: string, handler: (params: unknown) => void) {
      const set = handlers.get(name) ?? new Set();
      set.add(handler);
      handlers.set(name, set);
      return () => set.delete(handler);
    },
    request(method: string, params: unknown) {
      requests.push({ method, params });
      if (refused.has(method)) {
        return Promise.reject(new Error("busy"));
      }
      const operation = ["device.watch", "devices.list", "run.profiles"].includes(method) ? "" : `o${++operations}`;
      return Promise.resolve({ devices: open.map((device) => ({ device })), results: [], operation });
    },
  };
  const emit = (name: string, params: unknown) => handlers.get(name)?.forEach((handler) => handler(params));
  return { client: client as unknown as ProtocolClient, requests, emit, refused };
}

describe("SessionPool", () => {
  it("shares one session and one watch between the panels of a device", () => {
    const { client, requests } = fakeClient();
    const pool = new SessionPool(client);
    const first = pool.acquire("d1");
    const second = pool.acquire("d1");
    expect(second).toBe(first);
    expect(pool.size).toBe(1);
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(1);
  });
  it("keeps a session for another device apart", () => {
    const { client } = fakeClient();
    const pool = new SessionPool(client);
    expect(pool.acquire("d1")).not.toBe(pool.acquire("d2"));
    expect(pool.size).toBe(2);
  });
  it("starts over on a device the page left open for others", () => {
    const { client, requests } = fakeClient();
    const pool = new SessionPool(client);
    const session = pool.acquire("d1");
    const revived = vi.fn(); // the server dropped them
    session.onRevive(revived);
    session.leave();
    pool.acquire("d1");
    expect(revived).toHaveBeenCalledOnce();
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(2);
  });
  it("asks for frames only while a tile draws the device", () => {
    const { client, requests, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [], streams: [{ id: "s" }, { id: "level", kind: "reading" }, { id: "iq", kind: "iq" }] } });
    const streams = () => (requests.filter((request) => request.method === "device.watch").at(-1)?.params as { streams: unknown }).streams;
    expect(streams()).toEqual({ s: "none", level: "none", iq: "none" });
    const off = session.showFrames();
    expect(streams()).toEqual({ s: "latest", level: "latest", iq: "none" });
    off();
    expect(streams()).toEqual({ s: "none", level: "none", iq: "none" });
  });
  it("holds the schema and the values of the device and hands frames to the listeners of their stream only", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "p", unit: "Hz" }], streams: [{ id: "s" }] } });
    emit("device.values", { device: "d1", values: { p: 5 } });
    emit("device.values", { device: "other", values: { p: 9 } });
    expect(session.values).toEqual({ p: 5 });
    const seen: string[] = [];
    session.onFrame("s", (frame) => seen.push(frame.header.stream));
    emit("frame", { header: { device: "d1", stream: "s" } });
    emit("frame", { header: { device: "d1", stream: "t" } });
    emit("frame", { header: { device: "other", stream: "s" } });
    expect(seen).toEqual(["s"]);
  });
  it("shows the busy countdown, the event's note while until is null, and plain busy without a note", () => {
    vi.useFakeTimers();
    vi.setSystemTime(new Date("2026-12-14T12:00:00Z"));
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    expect(session.busyText).toBe("");
    // an end in sight: the countdown to it
    emit("device.busy", { device: "d1", busy: true, until: "2026-12-14T12:00:40Z", note: "sweep" });
    expect(session.busyText).toMatch(/^busy until \d{2}:\d{2}:\d{2} \(40 s\)$/);
    // No end: the device waits for an external event and the note says which.
    emit("device.busy", { device: "d1", busy: true, until: null, note: "waiting for trigger" });
    expect(session.busyText).toBe("waiting for trigger");
    emit("device.busy", { device: "d1", busy: true, until: null });
    expect(session.busyText).toBe("busy");
    emit("device.busy", { device: "d1", busy: false, until: null });
    expect(session.busyText).toBe("");
    vi.useRealTimers();
  });
  it("offers Run/Stop and Single only for the tags, writes the continuous parameter and runs the action", async () => {
    const { client, requests, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "p" }], actions: [] } });
    expect(session.runParameter).toBeNull();
    expect(session.singleAction).toBeNull();
    expect(session.continuous).toBeNull();
    emit("device.schema", {
      device: "d1",
      schema: {
        parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }],
        actions: [{ id: "one", label: "One", tag: "spectrum.single_sweep" }],
      },
    });
    emit("device.values", { device: "d1", values: { run: true } });
    expect(session.runParameter?.id).toBe("run");
    expect(session.singleAction?.id).toBe("one");
    expect(session.continuous).toBe(true);
    await session.runSingle(); // stops the continuous sweep first
    expect(requests.find((request) => request.method === "device.write")?.params).toEqual({ device: "d1", changes: [["run", false]] });
    expect(requests.find((request) => request.method === "device.run")?.params).toEqual({ device: "d1", action: "one", arguments: {} });
    emit("device.values", { device: "d1", values: { run: false } });
    expect(session.continuous).toBe(false);
  });
  it("starts no single sweep when stopping the continuous one was refused", async () => {
    const { client, emit, requests, refused } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", {
      device: "d1",
      schema: { parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }], actions: [{ id: "one", tag: "spectrum.single_sweep" }] },
    });
    emit("device.values", { device: "d1", values: { run: true } });
    refused.add("device.write");
    await session.runSingle();
    expect(requests.map((request) => request.method)).not.toContain("device.run");
    expect(session.commandError).not.toBeNull();
  });
  it("gives a new listener the last frame of a stopped device, which sends no other", async () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }] } });
    emit("device.values", { device: "d1", values: { run: true } });
    const frame = { header: { device: "d1", stream: "s", sequence: 7 }, channels: [] };
    emit("frame", frame);
    const running = vi.fn();
    session.onFrame("s", running);
    emit("device.values", { device: "d1", values: { run: false } });
    const stopped = vi.fn();
    const gone = vi.fn();
    session.onFrame("s", stopped);
    session.onFrame("s", gone)();
    await Promise.resolve();
    expect(stopped.mock.calls).toEqual([[frame]]);
    expect(gone).not.toHaveBeenCalled();
    expect(running).not.toHaveBeenCalled(); // the next sweep comes to it
  });
  it("reports a write the plugin rejected, on Run/Stop and on every other write through the session", async () => {
    const { client, emit } = fakeClient();
    client.request = (() => Promise.resolve({ results: [{ id: "run", outcome: "rejected", message: "no sweep in this mode" }] })) as typeof client.request;
    const session = new SessionPool(client).acquire("d1");
    await expect(session.write("center", 1)).rejects.toThrow("no sweep in this mode");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }] } });
    await session.setContinuous(false);
    expect(session.commandError).toBe("no sweep in this mode");
  });
  it("keeps a refused command's reason and drops it with the next that goes through", async () => {
    const { client } = fakeClient();
    let results: { outcome: string; message?: string }[] = [{ outcome: "rejected", message: "outside the range" }];
    client.request = (() => Promise.resolve({ results })) as typeof client.request;
    const session = new SessionPool(client).acquire("d1");
    expect(await session.command([["center", 1]])).toBe(false);
    expect(session.commandError).toBe("outside the range");
    results = [{ outcome: "applied" }];
    expect(await session.command([["center", 2]])).toBe(true);
    expect(session.commandError).toBeNull();
  });
  it("greys the older frames after a write from anywhere, but not after Run/Stop", async () => {
    const { client, emit } = fakeClient();
    let sequence = 7;
    client.request = (() => Promise.resolve({ results: [{ outcome: "applied" }], settings_sequence: sequence })) as typeof client.request;
    const session = new SessionPool(client).acquire("d1");
    await session.command([["center", 1]]);
    expect(session.lastWriteSequence).toBe(7);
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }] } });
    sequence = 9;
    await session.setContinuous(false);
    expect(session.lastWriteSequence).toBe(7);
    sequence = 3; // a late answer
    await session.write("center", 2);
    expect(session.lastWriteSequence).toBe(7);
  });
  it("keeps a run plan by the device's address, not by an id a restarted server gives to another", async () => {
    const kept = new Map<string, string>();
    vi.stubGlobal("window", { sessionStorage: { getItem: (key: string) => kept.get(key) ?? null, setItem: (key: string, value: string) => kept.set(key, value), removeItem: (key: string) => kept.delete(key) } });
    const at = async (address: string) => {
      const { client } = fakeClient();
      client.request = (() => Promise.resolve({ devices: [{ device: "tinysa_1", address }] })) as typeof client.request;
      const session = new SessionPool(client).acquire("tinysa_1");
      await new Promise((done) => setTimeout(done));
      return session;
    };
    const plan = { profile: { steps: [] }, inputs: {}, off: [] } as never;
    (await at("tinysa:a")).runs.setPlan(plan);
    expect((await at("tinysa:b")).runs.plan).toBeNull();
    expect((await at("tinysa:a")).runs.plan).toEqual(plan);
    vi.unstubAllGlobals();
  });
  it("drops a zoom no open view took", async () => {
    const { client } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    session.askZoom({ stream: "spectrum", center: 1e8 });
    expect(session.runZoom).not.toBeNull();
    await new Promise((done) => setTimeout(done));
    expect(session.runZoom).toBeNull();
  });
  it("tells a refused write of a closed field in the status strip", () => {
    const { client } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    session.trackWrite("Stop")();
    expect(session.operationStatus).toBeNull();
    session.trackWrite("Stop")("held by the manual calibration");
    expect(session.operationStatus).toEqual({ label: "Stop", text: "held by the manual calibration", error: true });
  });
  it("does not offer Run/Stop for a continuous parameter that is read-only", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read", tag: "spectrum.continuous" }] } });
    expect(session.runParameter).toBeNull();
  });
  it("does not re-watch a device that closed when its schema event arrives late", () => {
    const { client, requests, emit } = fakeClient();
    new SessionPool(client).acquire("d1");
    emit("device.closed", { device: "d1", reason: null });
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "p", unit: "Hz" }], streams: [{ id: "s" }] } });
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(1); // only the start's watch
  });
  it("watches again a device that closed and opened again under the same id", async () => {
    const { client, requests, emit } = fakeClient(["sim_1"]); // the list already shows the id: another client reopened it at once
    new SessionPool(client).acquire("sim_1");
    emit("device.closed", { device: "sim_1", reason: null });
    await vi.waitFor(() => expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(2));
    emit("device.schema", { device: "sim_1", schema: { parameters: [], streams: [{ id: "s" }] } });
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(3); // the schema watch with streams
  });
  it("watches again a closed session when a panel mounts for the id after the device opened", () => {
    const { client, requests, emit } = fakeClient();
    const pool = new SessionPool(client);
    const session = pool.acquire("sim_1");
    emit("device.closed", { device: "sim_1", reason: null });
    expect(pool.acquire("sim_1")).toBe(session);
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(2);
  });
  it("keeps several keys of the card open, a second press closes one and Escape the last opened", () => {
    const { client } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    session.toggleKey("frequency");
    session.toggleKey("measure");
    session.toggleKey("sweep");
    expect(session.openKeys).toEqual(["frequency", "measure", "sweep"]);
    session.toggleKey("frequency");
    expect(session.openKeys).toEqual(["measure", "sweep"]);
    session.closeLastKey();
    expect(session.openKeys).toEqual(["measure"]);
    session.closeLastKey();
    expect(session.openKeys).toEqual([]);
  });
  it("opens every section of a device without a plot, and closes them when it plots", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    const parameters = [{ id: "port", type: "choice" }];
    emit("device.schema", { device: "d1", schema: { parameters, streams: [] } });
    expect(session.openKeys).toEqual(["setup"]);
    emit("device.schema", { device: "d1", schema: { parameters, streams: [{ id: "spectrum" }] } });
    expect(session.openKeys).toEqual([]);
  });
  it("keeps the calibration it started with its outcome, and ignores the operations of others", async () => {
    const { client, requests, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    emit("operation.done", { operation: "o7", result: {} });
    expect(session.operationStatus).toBeNull();
    await session.calibrate("e1", { set: "FACTORY" });
    expect(requests.at(-1)).toEqual({ method: "calibration.run", params: { device: "d1", ecal: "e1", set: "FACTORY" } });
    expect(session.calibrating).toBe(true);
    emit("operation.progress", { operation: "o1", fraction: 0.5, note: "measuring open" });
    expect(session.running.o1.note).toBe("measuring open");
    emit("operation.done", { operation: "o1", error: { code: "cancelled", message: "" } });
    expect(session.calibrating).toBe(false);
    expect(session.calibration?.done?.error?.code).toBe("cancelled");
    expect(session.operationStatus).toEqual({ label: "Calibration", text: "cancelled", error: true });
    await session.calibrate("e1", {});
    const running = session.calibration!.operation!;
    emit("operation.done", { operation: running, error: { code: "cancelled", message: "" }, restore_problem: "no answer" });
    expect(session.operationStatus?.text).toBe("cancelled; the devices were not put back: no answer");
  });
});

describe("an action's result", () => {
  it("is named by the action's labels and units", async () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    const action = actionModel({ id: "count", label: "Counter", results: [{ id: "frequency", label: "Frequency", unit: "Hz" }] });
    await session.runAction(action);
    emit("operation.done", { operation: "o1", result: { frequency: 100e6 } });
    expect(session.operationStatus).toEqual({ label: "Counter", text: "Frequency: 100 MHz", error: false });
  });

  it("saves a bytes entry as a file named by its id", async () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    const action = actionModel({ id: "screen.capture", label: "Screenshot", results: [{ id: "screen.png", label: "Screen", type: "bytes" }] });
    await session.runAction(action);
    emit("operation.done", { operation: "o1", result: { "screen.png": { base64: "iVBO" } } });
    expect(vi.mocked(downloadBlob)).toHaveBeenCalledTimes(1);
    const [blob, name] = vi.mocked(downloadBlob).mock.calls[0]!;
    expect(name).toBe("screen.png");
    expect([...new Uint8Array(await blob.arrayBuffer())]).toEqual([0x89, 0x50, 0x4e]);
    expect(session.operationStatus).toEqual({ label: "Screenshot", text: "Screen: saved as screen.png", error: false });
  });

  it("keeps the device's last log lines", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client).acquire("d1");
    for (let line = 0; line < 25; ++line) {
      emit("device.log", { device: "d1", level: "info", message: `line ${line}` });
    }
    emit("device.log", { device: "d2", level: "info", message: "other" });
    expect(session.log).toHaveLength(20);
    expect(session.log.at(-1)?.message).toBe("line 24");
  });
});

describe("an operation of the session", () => {
  const started = () => {
    const fake = fakeClient();
    const session = new SessionPool(fake.client).acquire("d1");
    return { ...fake, session };
  };

  it("names what a preset did not set and tells the listeners", async () => {
    const { session, emit } = started();
    let presets = 0;
    session.onPreset(() => ++presets);
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "rbw", label: "RBW" }], streams: [{ id: "s" }] } });
    await session.preset();
    expect(session.running.o1).toMatchObject({ label: "Preset", cancellable: false });
    emit("operation.done", { operation: "o1", result: { refused: [{ id: "rbw" }, { id: "x" }] } });
    expect(session.operationStatus).toEqual({ label: "Preset", text: "not set: RBW, x", error: false });
    expect([session.freshStarts, presets]).toEqual([1, 1]);
    await session.preset();
    emit("operation.done", { operation: "o2", error: { code: "io", message: "gone" } });
    expect(session.operationStatus).toEqual({ label: "Preset", text: "gone", error: true });
    expect([session.freshStarts, presets, session.running]).toEqual([1, 1, {}]);
  });

  it("says what auto set found and sets up for it, and changes nothing without a signal", async () => {
    const { session, emit } = started();
    const found: unknown[] = [];
    session.onAutoset((signal) => found.push(signal));
    await session.autoset();
    emit("operation.done", { operation: "o1", result: { found: false } });
    expect(session.operationStatus).toEqual({ label: "Auto set", text: "no signal found, nothing changed", error: false });
    expect(found).toEqual([]);
    await session.autoset();
    emit("operation.done", { operation: "o2", result: { found: true, frequency: 100e6, level: -20, unit: "dBm", stream: "s", channel: "c" } });
    expect(session.operationStatus?.text).toBe("100 MHz, −20.0 dBm");
    expect([found.length, session.freshStarts]).toEqual([1, 1]);
  });

  it("keeps a level calibration, a response and a manual step with their points and outcomes", async () => {
    const { session, emit } = started();
    await session.startLevel({ name: "L" });
    await session.startResponse({ sweep: "frequency" });
    await session.measureStep("open", "Open");
    expect(Object.values(session.running).map((held) => held.label)).toEqual(["Level calibration", "Response", "Open"]);
    emit("operation.progress", { operation: "o1", fraction: 0.5, point: { x: 1 } });
    emit("operation.progress", { operation: "o2", fraction: 0.5, point: { x: 2 } });
    expect([session.levelRun?.points, session.responseRun?.points]).toEqual([[{ x: 1 }], [{ x: 2 }]]);
    emit("operation.done", { operation: "o1", result: {} });
    expect([session.levelRun?.done?.operation, session.responseRun?.done]).toEqual(["o1", null]);
    expect(session.operationStatus).toEqual({ label: "Level calibration", text: "done", error: false });
    emit("operation.done", { operation: "o2", error: { code: "cancelled", message: "" } });
    expect(session.responseRun?.ended).not.toBe("");
    expect(session.operationStatus).toEqual({ label: "Response", text: "cancelled", error: true });
    emit("operation.done", { operation: "o3", result: {} });
    expect(session.manualStep?.done?.operation).toBe("o3");
    expect(session.operationStatus).toEqual({ label: "Open", text: "done", error: false });
  });

  it("sends the reference with a run of its sweep, and shows that run against it until the reference changes", async () => {
    const { client, emit } = fakeClient();
    const request = vi.spyOn(client, "request");
    const session = new SessionPool(client).acquire("d1");
    const points = [{ x: 1e8, in: -30, out: -40, gain: -10, flags: [] }];
    session.setResponseReference({ sweep: "frequency", points });
    await session.startResponse({ sweep: "frequency" });
    emit("operation.done", { operation: "o1", result: {} });
    expect(request).toHaveBeenLastCalledWith("response.run", expect.objectContaining({ reference: points }));
    expect(session.responseRun?.against).toBe(true);
    session.setResponseReference(null);
    expect(session.responseRun?.against).toBe(false);
    session.setResponseReference({ sweep: "level", points });
    await session.startResponse({ sweep: "frequency" });
    expect(request).toHaveBeenLastCalledWith("response.run", expect.objectContaining({ reference: undefined }));
    expect(session.responseRun?.against).toBe(false);
  });

  it("drops what a refused start had set up", async () => {
    const { session, refused } = started();
    for (const method of ["calibration.level.run", "response.run", "calibration.manual.measure", "calibration.run", "device.preset", "device.autoset"]) {
      refused.add(method);
    }
    await expect(session.startLevel({ name: "L" })).rejects.toThrow("busy");
    await expect(session.startResponse({ sweep: "level" })).rejects.toThrow("busy");
    await expect(session.measureStep("open", "Open")).rejects.toThrow("busy");
    await expect(session.calibrate("e1", {})).rejects.toThrow("busy");
    expect([session.levelRun, session.responseRun, session.manualStep, session.calibration]).toEqual([null, null, null, null]);
    await session.preset();
    expect(session.commandError).toBe("busy");
    session.commandError = null;
    await session.autoset();
    expect([session.commandError, session.running]).toEqual(["busy", {}]);
  });
});
