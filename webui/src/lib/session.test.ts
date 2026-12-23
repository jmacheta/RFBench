import { describe, expect, it, vi } from "vitest";
import type { ProtocolClient } from "./protocol";
import { SessionPool } from "./session.svelte";

/** A client that records its requests and lets a test send events. */
function fakeClient(open: string[] = []) {
  const handlers = new Map<string, Set<(params: unknown) => void>>();
  const requests: { method: string; params: unknown }[] = [];
  const client = {
    on(name: string, handler: (params: unknown) => void) {
      const set = handlers.get(name) ?? new Set();
      set.add(handler);
      handlers.set(name, set);
      return () => set.delete(handler);
    },
    request(method: string, params: unknown) {
      requests.push({ method, params });
      return Promise.resolve({ devices: open.map((device) => ({ device })), results: [], operation: "o1" });
    },
  };
  const emit = (name: string, params: unknown) => handlers.get(name)?.forEach((handler) => handler(params));
  return { client: client as unknown as ProtocolClient, requests, emit };
}

describe("SessionPool", () => {
  it("shares one session and one watch between the panels of a device", () => {
    const { client, requests } = fakeClient();
    const pool = new SessionPool(client, "me");
    const first = pool.acquire("d1");
    const second = pool.acquire("d1");
    expect(second).toBe(first);
    expect(pool.size).toBe(1);
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(1);
  });
  it("keeps a session for another device apart", () => {
    const { client } = fakeClient();
    const pool = new SessionPool(client, "me");
    expect(pool.acquire("d1")).not.toBe(pool.acquire("d2"));
    expect(pool.size).toBe(2);
  });
  it("unwatches after the last panel let go, and not when a panel takes it over in the same tick", async () => {
    vi.useFakeTimers();
    const { client, requests } = fakeClient();
    const pool = new SessionPool(client, "me");
    const session = pool.acquire("d1");
    pool.acquire("d1");
    pool.release("d1");
    await vi.runAllTimersAsync();
    expect(requests.some((request) => request.method === "device.unwatch")).toBe(false);
    pool.release("d1");
    pool.acquire("d1"); // replaced in the same update
    await vi.runAllTimersAsync();
    expect(requests.some((request) => request.method === "device.unwatch")).toBe(false);
    expect(pool.acquire("d1")).toBe(session);
    pool.release("d1");
    pool.release("d1");
    await vi.runAllTimersAsync();
    expect(requests.filter((request) => request.method === "device.unwatch")).toHaveLength(1);
    expect(pool.size).toBe(0);
    vi.useRealTimers();
  });
  it("holds the schema and the values of the device and hands frames to the listeners of their stream only", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "p", unit: "Hz" }], streams: [{ id: "s" }] } });
    emit("device.values", { device: "d1", values: { p: 5 } });
    emit("device.values", { device: "other", values: { p: 9 } });
    expect(session.values).toEqual({ p: 5 });
    expect(session.units).toEqual({ p: "Hz" });
    const seen: string[] = [];
    session.onFrame("s", (frame) => seen.push(frame.header.stream));
    emit("frame", { header: { device: "d1", stream: "s" } });
    emit("frame", { header: { device: "d1", stream: "t" } });
    emit("frame", { header: { device: "other", stream: "s" } });
    expect(seen).toEqual(["s"]);
  });
  it("knows whether this client holds the control", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    expect(session.hasControl).toBe(false);
    emit("device.control", { device: "d1", controller: "me" });
    expect(session.hasControl).toBe(true);
    emit("device.control", { device: "d1", controller: "you" });
    expect(session.hasControl).toBe(false);
  });
  it("shows the busy countdown, the event's note while until is null, and plain busy without a note", () => {
    vi.useFakeTimers();
    vi.setSystemTime(new Date("2026-12-14T12:00:00Z"));
    const { client, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    expect(session.busyText).toBe("");
    // an end in sight: the countdown to it
    emit("device.busy", { device: "d1", busy: true, until: "2026-12-14T12:00:40Z", note: "sweep" });
    expect(session.busyText).toMatch(/^busy until \d{2}:\d{2}:\d{2} \(40 s\)$/);
    // No end: the device waits for an external event and the note says which
    emit("device.busy", { device: "d1", busy: true, until: null, note: "waiting for trigger" });
    expect(session.busyText).toBe("waiting for trigger");
    emit("device.busy", { device: "d1", busy: true, until: null });
    expect(session.busyText).toBe("busy");
    emit("device.busy", { device: "d1", busy: false, until: null });
    expect(session.busyText).toBe("");
    vi.useRealTimers();
  });
  it("keeps the control of each device in its own session, shared by every holder of that session", () => {
    const { client, requests, emit } = fakeClient();
    const pool = new SessionPool(client, "me");
    const first = pool.acquire("d1");
    const second = pool.acquire("d2");
    expect(pool.acquire("d1")).toBe(first);
    emit("device.control", { device: "d2", controller: "me" });
    expect(second.hasControl).toBe(true);
    expect(first.hasControl).toBe(false);
    void first.takeControl();
    expect(requests.filter((request) => request.method === "device.take_control")).toEqual([{ method: "device.take_control", params: { device: "d1" } }]);
    emit("device.control", { device: "d1", controller: "me" });
    emit("device.control", { device: "d2", controller: null });
    expect(first.hasControl).toBe(true);
    expect(second.hasControl).toBe(false);
  });
  it("offers Run/Stop and Single only for the tags, writes the continuous parameter and runs the action", async () => {
    const { client, requests, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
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
    await session.setContinuous(false);
    await session.runSingle();
    expect(requests.find((request) => request.method === "device.write")?.params).toEqual({ device: "d1", changes: [["run", false]] });
    expect(requests.find((request) => request.method === "device.run")?.params).toEqual({ device: "d1", action: "one", arguments: {} });
    emit("device.values", { device: "d1", values: { run: false } });
    expect(session.continuous).toBe(false);
  });
  it("reports a write the plugin rejected, on Run/Stop and on every other write through the session", async () => {
    const { client, emit } = fakeClient();
    client.request = (() => Promise.resolve({ results: [{ id: "run", outcome: "rejected", message: "no sweep in this mode" }] })) as typeof client.request;
    const session = new SessionPool(client, "me").acquire("d1");
    await expect(session.write("center", 1)).rejects.toThrow("no sweep in this mode");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read_write", tag: "spectrum.continuous" }] } });
    await session.setContinuous(false);
    expect(session.takeError).toBe("no sweep in this mode");
  });
  it("does not offer Run/Stop for a continuous parameter that is read-only", () => {
    const { client, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "run", type: "boolean", access: "read", tag: "spectrum.continuous" }] } });
    expect(session.runParameter).toBeNull();
  });
  it("does not unwatch a device that closed", async () => {
    vi.useFakeTimers();
    const { client, requests, emit } = fakeClient();
    const pool = new SessionPool(client, "me");
    pool.acquire("d1");
    emit("device.closed", { device: "d1", reason: null });
    pool.release("d1");
    await vi.runAllTimersAsync();
    expect(requests.some((request) => request.method === "device.unwatch")).toBe(false);
    vi.useRealTimers();
  });
  it("does not re-watch a device that closed when its schema event arrives late", () => {
    const { client, requests, emit } = fakeClient();
    new SessionPool(client, "me").acquire("d1");
    emit("device.closed", { device: "d1", reason: null });
    emit("device.schema", { device: "d1", schema: { parameters: [{ id: "p", unit: "Hz" }], streams: [{ id: "s" }] } });
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(1); // only the start's watch
  });
  it("watches again a device that closed and opened again under the same id", async () => {
    const { client, requests, emit } = fakeClient(["sim_1"]); // the list already shows the id: another client reopened it at once
    const session = new SessionPool(client, "me").acquire("sim_1");
    emit("device.closed", { device: "sim_1", reason: null });
    await vi.waitFor(() => expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(2));
    expect(session.isClosed).toBe(false);
    emit("device.schema", { device: "sim_1", schema: { parameters: [], streams: [{ id: "s" }] } });
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(3); // the schema watch with streams
  });
  it("watches again a closed session when a panel mounts for the id after the device opened", () => {
    const { client, requests, emit } = fakeClient();
    const pool = new SessionPool(client, "me");
    const session = pool.acquire("sim_1");
    emit("device.closed", { device: "sim_1", reason: null });
    expect(session.isClosed).toBe(true);
    expect(pool.acquire("sim_1")).toBe(session);
    expect(session.isClosed).toBe(false);
    expect(requests.filter((request) => request.method === "device.watch")).toHaveLength(2);
  });
  it("opens one key of the card at a time, a chip or Measure or Traces, and a second press closes it", () => {
    const { client } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    session.toggleKey("frequency");
    expect(session.openGroups).toEqual(["frequency"]);
    session.toggleKey("measure");
    expect(session.openGroups).toEqual([]);
    expect([session.measureOpen, session.tracesOpen]).toEqual([true, false]);
    session.toggleKey("traces");
    expect([session.measureOpen, session.tracesOpen]).toEqual([false, true]);
    session.toggleKey("sweep");
    expect(session.openGroups).toEqual(["sweep"]);
    session.toggleKey("sweep");
    expect(session.openKey).toBeNull();
    session.toggleKey("traces");
    session.closeAllKeys();
    expect(session.openKey).toBeNull();
  });
  it("keeps the calibration it started with its outcome, and ignores the operations of others", async () => {
    const { client, requests, emit } = fakeClient();
    const session = new SessionPool(client, "me").acquire("d1");
    emit("operation.done", { operation: "o7", result: {} });
    expect(session.operationStatus).toBeNull();
    await session.startCalibration("e1", { set: "FACTORY" });
    expect(requests.at(-1)).toEqual({ method: "calibration.run", params: { device: "d1", ecal: "e1", set: "FACTORY" } });
    expect(session.calibrating).toBe(true);
    emit("operation.progress", { operation: "o1", fraction: 0.5, note: "measuring open" });
    expect(session.running.o1.note).toBe("measuring open");
    emit("operation.done", { operation: "o1", error: { code: "cancelled", message: "" } });
    expect(session.calibrating).toBe(false);
    expect(session.calibration?.done?.error?.code).toBe("cancelled");
    expect(session.operationStatus).toEqual({ label: "Calibration", text: "cancelled", error: true });
    await session.startCalibration("e1", {});
    const running = session.calibration!.operation!;
    emit("operation.done", { operation: running, error: { code: "cancelled", message: "" }, restore_problem: "no answer" });
    expect(session.operationStatus?.text).toBe("cancelled; the devices were not put back: no answer");
  });
});
