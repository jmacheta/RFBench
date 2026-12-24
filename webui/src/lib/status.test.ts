import { describe, expect, it } from "vitest";
import { nameParts } from "./name";
import type { SchemaJson } from "./panel";
import { stateChips } from "./rail";
import { chipSummary, statusOf } from "./summary";

const schema = {
  parameters: [
    { id: "status.firmware", label: "Firmware", type: "text", access: "read" },
    { id: "status.pll_unlocked", label: "PLL unlocked", type: "boolean", access: "read", tag: "device.fault" },
    { id: "status.receiver_fault", label: "RX fault", type: "text", access: "read", tag: "device.fault" },
    { id: "max_input_level", label: "Max input level", type: "real", unit: "dBm", access: "read" },
  ],
} as unknown as SchemaJson;
const ids = ["status.firmware", "status.pll_unlocked", "status.receiver_fault"];

describe("what a device says about itself", () => {
  it("sums a status section up by its faults, and only a status section", () => {
    expect(statusOf(ids, schema, { "status.pll_unlocked": false, "status.receiver_fault": "" })).toEqual([]);
    expect(statusOf(ids, schema, { "status.pll_unlocked": true, "status.receiver_fault": "no data" })).toEqual(["status.pll_unlocked", "status.receiver_fault"]);
    expect(statusOf(["status.firmware", "max_input_level"], schema, {})).toBeNull();
  });

  it("puts a fault on the card and nothing without one", () => {
    expect(stateChips(schema, { "status.pll_unlocked": true, "status.receiver_fault": "" }).map((chip) => [chip.label, chip.warn])).toEqual([["PLL unlocked", true]]);
    expect(stateChips(schema, { "status.pll_unlocked": false })).toEqual([]);
  });

  it("leaves what is only reported out of a section header", () => {
    const chip = { id: "amplitude", label: "Amplitude", parameterIds: ["max_input_level"], actionIds: [] };
    expect(chipSummary(schema, { max_input_level: 10 }, chip)).toEqual([]);
  });

  it("keeps the serial of a name in one part", () => {
    expect(nameParts("LibreVNA 1 Rev.B (firmware 1.6.5) · 902430")).toEqual(["LibreVNA 1 Rev.B (firmware 1.6.5)", "· 902430"]);
    expect(nameParts("LibreVNA 209D30805532")).toEqual(["LibreVNA", "209D30805532"]);
    expect(nameParts("Simulated analyzer (sim)")).toEqual(["Simulated analyzer (sim)", ""]);
  });
});
