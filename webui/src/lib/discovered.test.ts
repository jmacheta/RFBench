import { afterEach, describe, expect, it, vi } from "vitest";
import { recallDiscovered, rememberDiscovered } from "./discovered";

/** A localStorage the tests can read and write, standing in for the browser's. */
function fakeStorage(): Map<string, string> {
  const store = new Map<string, string>();
  vi.stubGlobal("localStorage", {
    getItem: (key: string) => store.get(key) ?? null,
    setItem: (key: string, value: string) => void store.set(key, value),
    removeItem: (key: string) => void store.delete(key),
  });
  return store;
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("rememberDiscovered and recallDiscovered", () => {
  it("remembers the devices of a round and recalls one by its address", () => {
    fakeStorage();
    rememberDiscovered([
      { address: "sim:analyzer", label: "Simulated analyzer", serial: "sim-1" },
      { address: "fsh:192.168.11.117", label: "R&S FSH20", serial: "120655/030" },
    ]);
    expect(recallDiscovered("fsh:192.168.11.117")).toEqual({
      address: "fsh:192.168.11.117",
      label: "R&S FSH20",
      serial: "120655/030",
    });
  });

  it("recalls nothing for an address the round did not list", () => {
    fakeStorage();
    rememberDiscovered([{ address: "sim:analyzer", label: "Simulated analyzer" }]);
    expect(recallDiscovered("tinysa:/dev/ttyACM1")).toBeNull();
  });

  it("recalls nothing before a round is remembered", () => {
    fakeStorage();
    expect(recallDiscovered("sim:analyzer")).toBeNull();
  });

  it("recalls nothing when the stored text is not a list of devices", () => {
    const store = fakeStorage();
    store.set("rfb.discovered", "not json");
    expect(recallDiscovered("sim:analyzer")).toBeNull();
  });
});