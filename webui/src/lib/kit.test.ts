import { describe, expect, it } from "vitest";
import { stepInstruction, stepTitle } from "./calibration";
import { formOf, kitOf, type Kit } from "./kit";

describe("calibration kits", () => {
  const kit: Kit = { name: "85033", open: { delay_ps: 29.243, c0: 49.43, c1: -310.1 }, load: { touchstone: "# Hz S RI R 50" } };

  it("a kit comes back from its form as it was", () => {
    expect(kitOf(formOf(kit))).toEqual({ kit });
  });

  it("a comma is a decimal point, an empty field is left to the ideal value", () => {
    const form = formOf({ name: " k " });
    form.standards.short.values.delay_ps = "31,785";
    expect(kitOf(form)).toEqual({ kit: { name: "k", short: { delay_ps: 31.785 } } });
  });

  it("the minus sign the UI writes is read back", () => {
    const form = formOf({ name: "k" });
    form.standards.short.values.delay_ps = "−31,5";
    expect(kitOf(form)).toEqual({ kit: { name: "k", short: { delay_ps: -31.5 } } });
  });

  it("a kit without a name or with a text in a number field is none", () => {
    expect(kitOf(formOf({ name: "" }))).toEqual({ problem: "The kit needs a name." });
    const form = formOf({ name: "k" });
    form.standards.load.values.r_ohm = "fifty";
    expect(kitOf(form)).toHaveProperty("problem", "load: Resistance (Ω) is not a number.");
  });

  it("a step says what to connect where", () => {
    expect(stepTitle({ step: "open:2", standard: "open", ports: [2], done: false })).toBe("Open on port 2");
    expect(stepInstruction({ step: "through:1-2", standard: "through", ports: [1, 2], done: false })).toBe("Connect the through between VNA ports 1 and 2.");
  });
});
