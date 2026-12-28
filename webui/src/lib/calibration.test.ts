import { describe, expect, it } from "vitest";
import { assignmentProblem, calibrationChipText, detectedPorts, deviationLines, stepInstruction, stepTitle, isModule, moduleOf, requestPorts, temperatureText, vnaPorts } from "./calibration";
import type { SchemaJson } from "./panel";

const parameter = (id: string, tag: string, extra = {}) => ({ id, tag, ...extra });
const vna: SchemaJson = {
  parameters: [
    ...["vna.calibration", "spectrum.start", "spectrum.stop", "spectrum.points", "vna.if_bandwidth", "generator.level"].map((tag) => parameter(tag, tag)),
    parameter("select", "vna.parameters", { choices: [{ id: "f", tag_value: "s11,s21" }, { id: "full", tag_value: "s11,s21,s12,s22" }] }),
  ],
} as SchemaJson;
const module: SchemaJson = {
  parameters: [
    parameter("port[1].standard", "ecal.port_standard"),
    parameter("port[2].standard", "ecal.port_standard"),
    parameter("coefficients.set", "ecal.coefficient_set"),
    parameter("coefficients.p1_open", "ecal.coefficients"),
    parameter("temperature.stable", "ecal.stable"),
  ],
} as SchemaJson;

describe("calibration", () => {
  it("tells a VNA and a module by their tags", () => {
    expect(vnaPorts(vna)).toBe(2);
    expect(vnaPorts(module)).toBe(0);
    expect(vnaPorts({ parameters: vna.parameters!.filter((entry) => entry.tag !== "vna.if_bandwidth") })).toBe(0);
    expect(moduleOf(module)?.ports).toBe(2);
    expect(moduleOf(module)?.stable?.id).toBe("temperature.stable");
    expect(moduleOf(vna)).toBeNull();
    expect(moduleOf(null)).toBeNull();
  });

  it("refuses a port assigned twice and nothing assigned", () => {
    expect(assignmentProblem(["auto", "auto"])).toBeNull();
    expect(assignmentProblem(["2", "auto"])).toBeNull();
    expect(assignmentProblem(["unused", "1"])).toBeNull();
    expect(assignmentProblem(["2", "2"])).toBe("Module port 2 is assigned to more than one VNA port.");
    expect(assignmentProblem(["unused", "unused"])).toMatch(/at least one/);
    expect(requestPorts(["3", "unused", "auto"])).toEqual({ "1": 3, "2": "unused", "3": "auto" });
  });

  it("shortens the chip to type and ports, or says uncalibrated", () => {
    expect(calibrationChipText("None", true)).toEqual({ text: "no calibration", active: false });
    expect(calibrationChipText(undefined, false)).toEqual({ text: "no calibration", active: false });
    expect(calibrationChipText("SOLT 1,2 · 100 kHz–6 GHz · level differs from -20 dBm", false)).toEqual({ text: "SOLT 1,2", active: true });
    expect(calibrationChipText("SOL 1 · 1 GHz–2 GHz", true)).toEqual({ text: "uncalibrated", active: false });
  });

  it("words the temperature and the detected ports", () => {
    expect(temperatureText(true, 35)).toBe("Stable, 35 °C");
    expect(temperatureText(false, undefined)).toBe("Not stable (heating up)");
    expect(temperatureText(undefined, undefined)).toBe("Unknown");
    expect(detectedPorts({ ports: [{ port: 1, ecal_port: 2 }, { port: 2, ecal_port: null }] })).toEqual(["VNA port 1: module port 2", "VNA port 2: unused"]);
    expect(detectedPorts(undefined)).toEqual([]);
  });
});

describe("isModule", () => {
  it("goes by the discovered role, not by the address", () => {
    expect(isModule({ role: "calibration_module" })).toBe(true);
    expect(isModule({})).toBe(false);
  });
});

describe("what the calibration dialog words", () => {
  it("names the deviations per module port, the manual steps and what to connect", () => {
    expect(deviationLines({ deviations: { "1": [0.0125, "inf"], "2": [1, 2] } })).toEqual([
      "VNA port 1 deviation per module port: 1: 0.013 · 2: inf",
      "VNA port 2 deviation per module port: 1: 1.000 · 2: 2.000",
    ]);
    expect(deviationLines(undefined)).toEqual([]);
    const open = { step: "a", standard: "open" as const, ports: [2], done: false };
    const through = { step: "b", standard: "through" as const, ports: [1, 2], done: false };
    expect([stepTitle(open), stepInstruction(open)]).toEqual(["Open on port 2", "Connect the open standard to VNA port 2."]);
    expect(stepInstruction({ ...through, standard: "line" })).toBe("Connect the line between VNA ports 1 and 2.");
    expect([stepTitle(through), stepInstruction(through)]).toEqual(["Through between ports 1 and 2", "Connect the through between VNA ports 1 and 2."]);
  });

  it("takes a module's temperature only from a °C parameter of that name", () => {
    const withTemperature = (unit: string) => moduleOf({ parameters: [...module.parameters!, parameter("temperature", "", { unit })] } as SchemaJson);
    expect(withTemperature("°C")?.temperature?.id).toBe("temperature");
    expect(withTemperature("V")?.temperature).toBeNull();
    expect(moduleOf({ parameters: module.parameters!.filter((entry) => entry.tag !== "ecal.coefficients") } as SchemaJson)).toBeNull();
  });
});
