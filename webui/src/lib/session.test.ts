import { describe, expect, it, vi } from "vitest";
import type { ProtocolClient } from "./protocol";
import { SessionPool } from "./session.svelte";

/** A client that records its requests and lets a test send events. */
function fakeClient() {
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
      return Promise.resolve({ devices: [] });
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
});
