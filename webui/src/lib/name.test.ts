import { describe, expect, it } from "vitest";
import { deviceOf, displayName } from "./name";

describe("displayName", () => {
  it("names a device by its label and the last six characters of its serial", () => {
    expect(displayName("R&S FSH20", "120655/030", "fsh:192.168.11.117")).toBe("R&S FSH20 · 55/030");
    expect(displayName("tinySA4", "0483:5740", "tinysa:/dev/ttyACM1")).toBe("tinySA4 · 3:5740");
  });

  it("keeps a serial of six characters or fewer whole", () => {
    expect(displayName("Simulated analyzer", "sim-1", "sim:analyzer")).toBe("Simulated analyzer · sim-1");
  });

  it("names a device without a serial by its label alone", () => {
    expect(displayName("tinySA4", undefined, "tinysa:/dev/ttyACM1")).toBe("tinySA4");
    expect(displayName("tinySA4", "", "tinysa:/dev/ttyACM1")).toBe("tinySA4");
  });

  it("names a device without a label by its short serial alone", () => {
    expect(displayName(undefined, "0009070602503135", "soapy:driver=lime")).toBe("503135");
  });

  it("adds no suffix to a label that holds the serial", () => {
    expect(displayName("LibreVNA 209D30805532", "209D30805532", "librevna:209D30805532")).toBe("LibreVNA 209D30805532");
  });

  it("falls back to the address, then to the id, when a device has neither a label nor a serial", () => {
    expect(displayName(undefined, undefined, "sim:analyzer")).toBe("sim:analyzer");
    expect(displayName("", "   ", "d1")).toBe("d1");
  });
});
describe("displayName of a serial cut inside a separator", () => {
  it("does not start the short serial with the separator", () => {
    expect(displayName("Simulated VNA", "sim-vna-1", "sim:vna")).toBe("Simulated VNA · vna-1");
  });
});

describe("displayName of a serial with words", () => {
  it("takes whole parts from the end, and cuts only numbers", () => {
    expect(displayName("Simulated receiver", "sim-receiver-1", "sim:receiver")).toBe("Simulated receiver · 1");
    expect(displayName("Simulated analyzer", "sim-analyzer-1", "sim:analyzer")).toBe("Simulated analyzer · 1");
    expect(displayName("Box", "abcdefgh", "d1")).toBe("Box · abcdefgh");
    expect(displayName("Box", "lab-bench", "d1")).toBe("Box · bench");
  });
});

describe("deviceOf", () => {
  it("reads the device of a link and nothing of a broken one", () => {
    expect(deviceOf("#/device/sim%3A1")).toBe("sim:1");
    expect(deviceOf("#/device/%")).toBeNull();
    expect(deviceOf("#/")).toBeNull();
  });
});
