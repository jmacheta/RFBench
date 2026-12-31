import { describe, expect, it } from "vitest";
import { measureOf } from "./measure.svelte";
import type { ProtocolClient } from "./protocol";
import { SessionPool } from "./session.svelte";

// A frame of one point, as `measure.store` answers.
const header = JSON.stringify({ device: "d1", stream: "spectrum", sequence: 1, x: { unit: "Hz", values: [1] }, y: null, channels: [{ id: "trace[1]", unit: "dBm", complex: false }] });
const bytes = new TextEncoder().encode(header);
const file = new Uint8Array(4 + bytes.length + ((4 - (bytes.length % 4)) % 4) + 4);
new DataView(file.buffer).setUint32(0, bytes.length, true);
file.set(bytes, 4);
const base64 = btoa(String.fromCharCode(...file));

/** `measure.store` is answered only when the test says so. */
function late() {
  let answer = (): void => undefined;
  let closed = (_params: unknown): void => undefined;
  const sent: { method: string; params: Record<string, unknown> }[] = [];
  const client = {
    on: (name: string, handler: (params: unknown) => void) => {
      if (name === "device.closed") {
        closed = handler;
      }
      return () => undefined;
    },
    request: (method: string, params: Record<string, unknown>) => {
      sent.push({ method, params });
      return method === "measure.store" ? new Promise((done) => (answer = () => done({ file: { base64 } }))) : Promise.resolve({ devices: [] });
    },
  } as unknown as ProtocolClient;
  const session = new SessionPool(client).acquire("d1");
  return { session, state: measureOf(session), sent, answer: () => answer(), close: () => closed({ device: "d1" }) };
}

describe("a memory answered late", () => {
  it("is not shown on the device opened again after the close", async () => {
    const { session, state, answer, close } = late();
    await state.update("spectrum", {});
    const stored = state.memory.store("spectrum", 1);
    close();
    session.revive();
    answer();
    await stored;
    expect(state.memory.of("spectrum")).toEqual([]);
    expect(state.memory.freeSlot("spectrum", 1)).toBe(1);
  });

  it("is cleared by a Preset that comes before the answer", async () => {
    const { state, sent, answer } = late();
    await state.update("spectrum", {});
    const stored = state.memory.store("spectrum", 1);
    const preset = (state as unknown as { preset(): Promise<void> }).preset();
    answer();
    await Promise.all([stored, preset]);
    expect(sent.filter(({ method }) => method === "measure.clear").map(({ params }) => [params.trace, params.memory])).toEqual([[1, 1]]);
    expect(state.memory.of("spectrum")).toEqual([]);
  });
});
