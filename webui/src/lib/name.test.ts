import { describe, expect, it } from "vitest";
import { controllerName, deviceColor, displayName, keepColors } from "./name";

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

  it("falls back to the address, then to the id, when a device has neither a label nor a serial", () => {
    expect(displayName(undefined, undefined, "sim:analyzer")).toBe("sim:analyzer");
    expect(displayName("", "   ", "d1")).toBe("d1");
  });
});
describe("deviceColor", () => {
  it("is stable per id and differs between neighbouring ids", () => {
    expect(deviceColor("d1")).toBe(deviceColor("d1"));
    expect(deviceColor("d1")).not.toBe(deviceColor("d2"));
  });
  it("gives open devices different colours, also for ids of the same letters", () => {
    keepColors([]);
    expect(deviceColor("sim_12")).not.toBe(deviceColor("sim_21"));
  });
  it("gives a closed device's colour to the next one", () => {
    keepColors([]);
    const first = deviceColor("a");
    keepColors([]);
    expect(deviceColor("b")).toBe(first);
  });
});

describe("controllerName", () => {
  it("says this window, another client or nobody, and never a client id", () => {
    expect(controllerName("c1", "c1")).toBe("this window");
    expect(controllerName("c2", "c1")).toBe("another client");
    expect(controllerName(null, "c1")).toBe("—");
    expect(controllerName(undefined, "c1")).toBe("—");
  });
});

describe("displayName of a serial cut inside a separator", () => {
  it("does not start the short serial with the separator", () => {
    expect(displayName("Simulated VNA", "sim-vna-1", "sim:vna")).toBe("Simulated VNA · vna-1");
  });
});
