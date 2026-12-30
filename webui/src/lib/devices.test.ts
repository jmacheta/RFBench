import { describe, expect, it } from "vitest";
import { idOf, isModule, openDevicesOf } from "./devices";

const listed = [
  { device: "d2", address: "sim:analyzer", label: "Simulated analyzer", serial: "sim-1" },
  { device: "d1", address: "sim:analyzer?seed=2", label: "Simulated analyzer", serial: "sim-2" },
];

describe("open devices", () => {
  it("keep the server's order and name each device", () => {
    const open = openDevicesOf(listed);
    expect(open.map((entry) => entry.id)).toEqual(["d2", "d1"]);
    expect(open[0].name).toBe("Simulated analyzer · sim-1");
  });
  it("resolve an address to the id of this run, and give null for a device that is not open", () => {
    const open = openDevicesOf(listed);
    expect(idOf(open, "sim:analyzer?seed=2")).toBe("d1");
    expect(idOf(open, "sim:analyzer?seed=9")).toBeNull();
  });
  it("keep the same order for repeated answers", () => {
    for (let round = 0; round < 5; ++round) {
      expect(openDevicesOf(listed).map((entry) => entry.address)).toEqual(["sim:analyzer", "sim:analyzer?seed=2"]);
    }
  });
});

describe("isModule", () => {
  it("goes by the discovered role, not by the address", () => {
    expect(isModule({ role: "calibration_module" })).toBe(true);
    expect(isModule({})).toBe(false);
  });
});
