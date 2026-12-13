import { describe, expect, it } from "vitest";
import { addressOf, idOf, openDevicesOf } from "./devices";

const listed = [
  { device: "d2", address: "sim:analyzer", label: "Simulated analyzer", serial: "sim-1", controller: null },
  { device: "d1", address: "sim:analyzer?seed=2", label: "Simulated analyzer", serial: "sim-2", controller: null },
];

describe("open devices", () => {
  it("keep the server's order and name each device", () => {
    const open = openDevicesOf(listed);
    expect(open.map((entry) => entry.id)).toEqual(["d2", "d1"]);
    expect(open[0].name).toBe("Simulated analyzer · sim-1");
  });
  it("resolve an address to this run's id and back, and give null for a device that is not open", () => {
    const open = openDevicesOf(listed);
    expect(idOf(open, "sim:analyzer?seed=2")).toBe("d1");
    expect(addressOf(open, "d2")).toBe("sim:analyzer");
    expect(idOf(open, "sim:analyzer?seed=9")).toBeNull();
    expect(addressOf(open, "d7")).toBeNull();
  });
  it("keep the same order for repeated answers", () => {
    for (let round = 0; round < 5; ++round) {
      expect(openDevicesOf(listed).map((entry) => entry.address)).toEqual(["sim:analyzer", "sim:analyzer?seed=2"]);
    }
  });
});
