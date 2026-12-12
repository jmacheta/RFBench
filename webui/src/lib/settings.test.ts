import { describe, expect, it } from "vitest";
import { settingsEntries } from "./settings";
import type { SchemaJson } from "./panel";

/**
 * A schema with the analyzer tags of the sim and values for them (doc/plugins/sim.md).
 *
 * @return the schema
 */
function analyzerSchema(): SchemaJson {
  return {
    parameters: [
      { id: "sweep.center", unit: "Hz", tag: "spectrum.center" },
      { id: "sweep.span", unit: "Hz", tag: "spectrum.span" },
      { id: "rbw", unit: "Hz", tag: "spectrum.rbw" },
      { id: "sweep_time", unit: "s", tag: "spectrum.sweep_time" },
      { id: "ref_level", unit: "dBm", tag: "spectrum.ref_level" },
      { id: "display.range", unit: "dB", tag: "spectrum.display_range" },
    ],
  };
}

describe("settingsEntries", () => {
  it("shows the settings the schema carries, in line order, with the SI-prefix form", () => {
    const entries = settingsEntries(analyzerSchema(), {
      "sweep.center": 98_000_000,
      "sweep.span": 20_000_000,
      rbw: 100_000,
      sweep_time: 0.001,
      ref_level: -20,
    });
    expect(entries).toEqual([
      { label: "Center", text: "98 MHz" },
      { label: "Span", text: "20 MHz" },
      { label: "RBW", text: "100 kHz" },
      { label: "Ref level", text: "-20 dBm" },
      { label: "Sweep", text: "1 ms" },
    ]);
  });

  it("shows at most four significant digits after the prefix choice", () => {
    const entries = settingsEntries(analyzerSchema(), { rbw: 9863.28125, "sweep.center": 123_456_789 });
    expect(entries).toEqual([
      { label: "Center", text: "123.5 MHz" },
      { label: "RBW", text: "9.863 kHz" },
    ]);
  });

  it("drops a tag the schema does not carry", () => {
    const entries = settingsEntries({ parameters: [{ id: "rbw", unit: "Hz", tag: "spectrum.rbw" }] }, { rbw: 1000 });
    expect(entries).toEqual([{ label: "RBW", text: "1 kHz" }]);
  });

  it("drops a tag whose value has not arrived or is not a number", () => {
    const schema = analyzerSchema();
    expect(settingsEntries(schema, {})).toEqual([]);
    expect(settingsEntries(schema, { "sweep.center": "98 MHz" })).toEqual([]);
  });

  it("handles a schema without parameters", () => {
    expect(settingsEntries({}, { rbw: 1000 })).toEqual([]);
  });
});