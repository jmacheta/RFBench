import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { chip_order, chips } from "./groups";
import type { SchemaJson } from "./panel";

/**
 * A schema with the tags of the analyzer mode of the sim and a few untagged parameters, and the transducer parameters
 * of the FSH.
 *
 * @return the schema
 */
function analyzerSchema(): SchemaJson {
  return {
    parameters: [
      { id: "mode", tag: "device.mode" },
      { id: "sweep.start", tag: "spectrum.start" },
      { id: "sweep.center", tag: "spectrum.center" },
      { id: "rbw", tag: "spectrum.rbw" },
      { id: "rbw.auto", auto_of: "rbw" },
      { id: "detector", tag: "spectrum.detector" },
      { id: "sweep_time", tag: "spectrum.sweep_time" },
      { id: "sweep_time.auto", auto_of: "sweep_time" },
      { id: "unit.power", tag: "spectrum.level_unit" },
      { id: "ref_level", tag: "spectrum.ref_level" },
      { id: "correction.transducer[1].state", tag: "correction.transducer" },
      { id: "correction.transducer[1].select", tag: "correction.transducer" },
      { id: "trace[2].enabled", tag: "spectrum.trace_enabled" },
      { id: "noise_floor", access: "read" },
    ],
    actions: [{ id: "single_sweep", tag: "spectrum.single_sweep" }, { id: "self_test" }],
  };
}

/** The chip of an id in a chip list, or undefined. */
function chipOf(list: ReturnType<typeof chips>, id: string): string | undefined {
  return list.find((chip) => chip.parameterIds.includes(id) || chip.actionIds.includes(id))?.id;
}

describe("chips", () => {
  it("maps the tagged parameters onto the chips of the tag table", () => {
    const list = chips(analyzerSchema());
    expect(list.map((chip) => chip.id)).toEqual(["frequency", "bandwidth", "amplitude", "sweep", "setup", "traces"]);
    expect(chipOf(list, "sweep.start")).toBe("frequency");
    expect(chipOf(list, "sweep.center")).toBe("frequency");
    expect(chipOf(list, "rbw")).toBe("bandwidth");
    expect(chipOf(list, "unit.power")).toBe("amplitude");
    expect(chipOf(list, "ref_level")).toBe("amplitude");
    expect(chipOf(list, "sweep_time")).toBe("sweep");
    expect(chipOf(list, "detector")).toBe("traces");
    expect(chipOf(list, "trace[2].enabled")).toBe("traces");
    expect(chipOf(list, "correction.transducer[1].state")).toBe("amplitude");
    expect(chipOf(list, "mode")).toBe("setup");
  });

  it("puts the auto switch of a parameter into the chip of its target", () => {
    const list = chips(analyzerSchema());
    expect(chipOf(list, "rbw.auto")).toBe("bandwidth");
    expect(chipOf(list, "sweep_time.auto")).toBe("sweep");
  });

  it("dissolves More: the parameters no tag names go into Setup", () => {
    const list = chips(analyzerSchema());
    expect(chipOf(list, "noise_floor")).toBe("setup");
    expect(chipOf(list, "self_test")).toBe("setup");
  });

  it("lets the device's own group place a parameter, ahead of its tag", () => {
    // tinySA's Points sits in the Sweep chip while the FSH's sits in Frequency.
    const list = chips({ parameters: [{ id: "sweep.points", tag: "spectrum.points", group: "sweep" }, { id: "rbw", tag: "spectrum.rbw" }] });
    expect(chipOf(list, "sweep.points")).toBe("sweep");
    expect(chipOf(list, "rbw")).toBe("bandwidth");
  });

  it("leaves out a chip the schema leaves empty, so the row shows only what the device has", () => {
    const list = chips({ parameters: [{ id: "x" }] });
    expect(list.map((chip) => chip.id)).toEqual(["setup"]);
    expect(list[0].parameterIds).toEqual(["x"]);
  });

  it("handles a schema without parameters", () => {
    expect(chips({})).toEqual([]);
  });

  it("keeps the chip order", () => {
    const order = chip_order.map((entry) => entry.id);
    expect(order).toEqual(["frequency", "bandwidth", "amplitude", "sweep", "trigger", "position", "setup", "traces", "markers", "measure", "generator"]);
    const list = chips({
      parameters: [
        { id: "gps.receiver", group: "position" },
        { id: "sweep.start", tag: "spectrum.start" },
        { id: "rbw", tag: "spectrum.rbw" },
        { id: "generator.output", tag: "generator.output" },
      ],
    });
    expect(list.map((chip) => chip.id)).toEqual(["frequency", "bandwidth", "position", "generator"]);
  });

  it("puts the spectrum.trigger parameters into the Trigger chip after Sweep", () => {
    const list = chips({
      parameters: [
        { id: "sweep_time", tag: "spectrum.sweep_time" },
        { id: "trigger.mode", tag: "spectrum.trigger" },
        { id: "trigger.level", tag: "spectrum.trigger" },
      ],
    });
    expect(list.map((chip) => chip.id)).toEqual(["sweep", "trigger"]);
    expect(list[1].parameterIds).toEqual(["trigger.mode", "trigger.level"]);
  });
});

describe("the chips of every plugin's schema", () => {
  // The fixtures are the plugins' own schemas, as `device.schema` carries them, dumped from the offline devices of the
  // plugin tests; every parameter and action must land in exactly one chip.
  const fixtures = ["sim_analyzer", "sim_generator", "sim_iq", "sim_vna", "tinysa", "fsh", "rsa", "soapy_lime", "soapy_pluto", "librevna"];
  for (const name of fixtures) {
    it(`places every parameter of ${name} in exactly one chip`, () => {
      const schema = JSON.parse(readFileSync(new URL(`./fixtures/${name}.json`, import.meta.url), "utf8")) as SchemaJson;
      const list = chips(schema);
      const placed = new Map<string, number>();
      for (const chip of list) {
        for (const id of [...chip.parameterIds, ...chip.actionIds]) {
          placed.set(id, (placed.get(id) ?? 0) + 1);
        }
      }
      for (const parameter of schema.parameters ?? []) {
        expect(placed.get(parameter.id), `${name}: ${parameter.id}`).toBe(1);
      }
      for (const action of schema.actions ?? []) {
        expect(placed.get(action.id), `${name}: action ${action.id}`).toBe(1);
      }
      expect(placed.size).toBe((schema.parameters ?? []).length + (schema.actions ?? []).length);
    });
  }

  it("places the FSH's menu items in the expected chips", () => {
    const schema = JSON.parse(readFileSync(new URL("./fixtures/fsh.json", import.meta.url), "utf8")) as SchemaJson;
    const list = chips(schema);
    const chip = (id: string) => list.find((entry) => entry.id === id);
    // Frequency: the FREQ and SPAN menus in their order, then Points.
    expect(chip("frequency")?.parameterIds).toEqual(["sweep.center", "sweep.center_step", "freq.offset", "sweep.start", "sweep.stop", "sweep.span", "sweep.points"]);
    // Bandwidth: RBW and VBW as auto+value lines; the detector and the trace settings are per trace, in Traces.
    expect(chip("bandwidth")?.parameterIds).toEqual(["rbw", "rbw.auto", "vbw", "vbw.auto"]);
    expect(chip("traces")?.parameterIds).toContain("detector");
    expect(chip("traces")?.parameterIds).toContain("trace[1].mode");
    // Amplitude: the AMPT menu in its order, then the Transducers subsection.
    expect(chip("amplitude")?.parameterIds).toEqual([
      "ref_level",
      "display.range",
      "display.ref_position",
      "display.scale",
      "unit.power",
      "ref_level.offset",
      "attenuation",
      "attenuation.auto",
      "preamp",
      "input_impedance",
      "correction.transducer[1].state",
      "correction.transducer[1].select",
      "correction.transducer[1].unit",
      "correction.transducer[2].state",
      "correction.transducer[2].select",
      "correction.transducer[2].unit",
    ]);
    // Sweep, Trigger, Setup and Position in the menu's order, the GPS receiver first.
    expect(chip("sweep")?.parameterIds).toEqual(["sweep_time", "sweep_time.auto", "continuous"]);
    expect(chip("sweep")?.actionIds).toEqual(["single_sweep"]);
    expect(chip("trigger")?.parameterIds).toEqual(["trigger.source", "trigger.level", "trigger.slope"]);
    expect(chip("setup")?.parameterIds).toEqual(["mode", "clock.source", "options", "power_source", "battery_percent"]);
    expect(chip("position")?.parameterIds).toEqual(["gps.receiver", "position.latitude", "position.longitude", "position.altitude", "position.fix", "position.satellites", "gps.correction"]);
    // The marker actions carry the Markers chip.
    expect(chip("markers")?.actionIds).toEqual(["frequency_counter", "noise_marker", "ndb_down"]);
  });

  it("places the tinySA's items in its menu order", () => {
    const schema = JSON.parse(readFileSync(new URL("./fixtures/tinysa.json", import.meta.url), "utf8")) as SchemaJson;
    const list = chips(schema);
    const chip = (id: string) => list.find((entry) => entry.id === id);
    expect(chip("frequency")?.parameterIds).toEqual(["sweep.start", "sweep.stop", "sweep.center", "sweep.span"]);
    expect(chip("bandwidth")?.parameterIds).toEqual(["rbw", "rbw.auto", "enbw_ratio"]);
    expect(chip("sweep")?.parameterIds).toEqual(["sweep.points", "sweep_time", "continuous"]);
    expect(chip("sweep")?.actionIds).toEqual(["single_sweep"]);
    expect(chip("trigger")?.parameterIds).toEqual(["trigger.mode", "trigger.level"]);
    expect(chip("traces")?.parameterIds).toEqual(["trace[1].mode"]);
    expect(chip("generator")?.parameterIds).toEqual(["generator.frequency", "generator.level", "generator.output"]);
    expect(chip("amplitude")?.parameterIds).toEqual(["attenuation", "attenuation.auto", "preamp", "ref_level", "display.range", "ext_gain", "lna2", "agc"]);
    expect(chip("setup")?.parameterIds).toEqual(["mode", "spur_removal", "battery", "status", "avoid", "ultra"]);
  });
});
describe("trace parameters of a stream without trace channels", () => {
  it("puts a VNA's sweep average count in the Sweep chip", () => {
    const schema = {
      parameters: [{ id: "trace[1].average_count", type: "integer", tag: "spectrum.average_count" }],
      streams: [{ id: "s_parameters", channels: ["s11", "s21"] }],
    } as unknown as SchemaJson;
    expect(chips(schema).find((chip) => chip.id === "sweep")?.parameterIds).toEqual(["trace[1].average_count"]);
  });
});
