import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { chip_order, chipRow, chipSections, chips, underMore } from "./groups";
import type { SchemaJson } from "./panel";

/** The sim's analyzer mode, a few untagged parameters and the FSH's transducers. */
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
    actions: [{ id: "single_sweep", tag: "spectrum.single_sweep" }, { id: "self_test" }], // the first is the card's Single, not a key
  };
}

function chipOf(list: ReturnType<typeof chips>, id: string): string | undefined {
  return list.find((chip) => chip.parameterIds.includes(id) || chip.actionIds.includes(id))?.id;
}

describe("chips", () => {
  it("maps the tagged parameters onto the chips of the tag table", () => {
    const list = chips(analyzerSchema());
    expect(list.map((chip) => chip.id)).toEqual(["mode", "frequency", "bandwidth", "amplitude", "sweep", "setup", "traces"]);
    expect(chipOf(list, "sweep.start")).toBe("frequency");
    expect(chipOf(list, "sweep.center")).toBe("frequency");
    expect(chipOf(list, "rbw")).toBe("bandwidth");
    expect(chipOf(list, "unit.power")).toBe("amplitude");
    expect(chipOf(list, "ref_level")).toBe("amplitude");
    expect(chipOf(list, "sweep_time")).toBe("sweep");
    expect(chipOf(list, "detector")).toBe("traces");
    expect(chipOf(list, "trace[2].enabled")).toBe("traces");
    expect(chipOf(list, "correction.transducer[1].state")).toBe("amplitude");
    expect(chipOf(list, "mode")).toBe("mode");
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
    expect(order).toEqual(["mode", "receiver", "frequency", "input", "bandwidth", "amplitude", "sweep", "trigger", "position", "setup", "traces", "markers", "peaks", "measure", "standards", "generator"]);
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

  it("leaves out what the card's buttons already do", () => {
    const parameters = [{ id: "continuous", type: "boolean", tag: "spectrum.continuous" }, { id: "sweep_time", tag: "spectrum.sweep_time" }];
    expect(chips({ parameters }).map((chip) => chip.parameterIds)).toEqual([["sweep_time"]]);
    // A switch that only reports has no button, so its field stays.
    expect(chips({ parameters: [{ ...parameters[0], access: "read" }] }).map((chip) => chip.parameterIds)).toEqual([["continuous"]]);
  });

  it("puts a level without an output switch among the levels, the received band into Frequency and the ENBW last", () => {
    const level = { id: "generator.level", tag: "generator.level", group: "generator" };
    const chipsOf = (parameters: SchemaJson["parameters"]): Record<string, string[]> => Object.fromEntries(chips({ parameters }).map((chip) => [chip.id, chip.parameterIds]));
    expect(chipsOf([level])).toEqual({ amplitude: ["generator.level"] });
    expect(chipsOf([level, { id: "generator.output", tag: "generator.output" }])).toEqual({ generator: ["generator.level", "generator.output"] });
    expect(chipsOf([{ id: "iq.center", tag: "iq.center", group: "iq" }, { id: "rate", tag: "iq.sample_rate" }])).toEqual({ frequency: ["iq.center", "rate"] });
    expect(chipsOf([{ id: "enbw", tag: "spectrum.enbw_ratio" }, { id: "rbw", tag: "spectrum.rbw" }])).toEqual({ bandwidth: ["rbw", "enbw"] });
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

describe("the chips of the plugins' schemas", () => {
  it("places the FSH's menu items in the expected chips", () => {
    const schema = JSON.parse(readFileSync(new URL("./fixtures/fsh_analyzer.json", import.meta.url), "utf8")) as SchemaJson;
    const list = chips(schema);
    const chip = (id: string) => list.find((entry) => entry.id === id);
    // The FREQ and SPAN menus in their order, then Points.
    expect(chip("frequency")?.parameterIds).toEqual(["sweep.center", "sweep.center_step", "freq.offset", "sweep.start", "sweep.stop", "sweep.span", "sweep.points"]);
    // The detector and the trace settings are per trace, in Traces.
    expect(chip("bandwidth")?.parameterIds).toEqual(["rbw", "rbw.auto", "vbw", "vbw.auto"]);
    expect(chip("traces")?.parameterIds).toContain("detector");
    expect(chip("traces")?.parameterIds).toContain("trace[1].mode");
    // The AMPT menu in its order, then the Transducers subsection.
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
    // The GPS receiver first.
    expect(chip("sweep")?.parameterIds).toEqual(["sweep_time", "sweep_time.auto"]);
    expect(chip("sweep")?.actionIds).toEqual([]); // the card's Single runs it
    expect(chip("trigger")?.parameterIds).toEqual(["trigger.source", "trigger.level", "trigger.slope"]);
    expect(chip("setup")?.parameterIds).toEqual(["max_input_level", "clock.source", "options", "power_source", "battery_percent"]);
    expect(chip("position")?.parameterIds).toEqual(["gps.receiver", "position.latitude", "position.longitude", "position.altitude", "position.fix", "position.satellites", "gps.correction"]);
    expect(chip("markers")?.actionIds).toEqual(["frequency_counter", "noise_marker", "ndb_down"]);
  });

  it("places the tinySA's items in its menu order", () => {
    const schema = JSON.parse(readFileSync(new URL("./fixtures/tinysa_analyzer.json", import.meta.url), "utf8")) as SchemaJson;
    const list = chips(schema);
    const chip = (id: string) => list.find((entry) => entry.id === id);
    expect(chip("frequency")?.parameterIds).toEqual(["sweep.start", "sweep.stop", "sweep.center", "sweep.span"]);
    expect(chip("bandwidth")?.parameterIds).toEqual(["rbw", "rbw.auto", "enbw_ratio"]);
    expect(chip("sweep")?.parameterIds).toEqual(["sweep.points", "sweep_time", "repeat"]);
    expect(chip("sweep")?.actionIds).toEqual([]); // the card's Single runs it
    expect(chip("trigger")?.parameterIds).toEqual(["trigger.mode", "trigger.level"]);
    expect(chip("traces")).toBeUndefined(); // its calc mode carries no tag: it is not applied to the scanned levels
    expect(chip("generator")?.parameterIds).toEqual(["calibration.output"]); // the generator's own settings belong to its mode
    const generator = JSON.parse(readFileSync(new URL("./fixtures/tinysa_generator.json", import.meta.url), "utf8")) as SchemaJson;
    expect(chips(generator).find((entry) => entry.id === "generator")?.parameterIds.slice(0, 4)).toEqual([
      "generator.frequency",
      "generator.level",
      "generator.output",
      "generator.modulation",
    ]);
    expect(chip("amplitude")?.parameterIds).toEqual(["attenuation", "attenuation.auto", "preamp", "ref_level", "display.range", "ext_gain", "lna2", "agc"]);
    expect(chip("setup")?.parameterIds).toEqual([
      "measurement",
      "measurement.channel_width",
      "measurement.lower_power",
      "measurement.channel_power",
      "measurement.upper_power",
      "spur_removal",
      "trace[1].mode",
      "max_input_level",
      "battery",
      "status",
      "avoid",
      "ultra",
      "direct",
      "direct.start",
      "direct.stop",
    ]);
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

describe("chipSections", () => {
  const table = (id: string) => ({ id, group: "coefficients", type: "table", access: "read" });
  const schema: SchemaJson = {
    groups: [{ id: "setup", label: "Setup" }, { id: "ports", label: "Ports" }, { id: "coefficients", label: "Coefficients" }],
    parameters: [{ id: "a", group: "setup" }, { id: "p1", group: "ports" }, { id: "b" }, { id: "p2", group: "ports" }, table("t1"), table("t2"), table("t3")],
  };

  it("puts the chip's own parameters first and every other group under its label", () => {
    expect(chipSections(schema, "setup", ["a", "p1", "b", "p2"])).toEqual([
      { label: "", ids: ["a", "b"], tables: false },
      { label: "Ports", ids: ["p1", "p2"], tables: false },
    ]);
  });

  it("draws more than two tables of a group as one selectable table", () => {
    expect(chipSections(schema, "setup", ["t1", "t2", "t3"])).toEqual([{ label: "Coefficients", ids: ["t1", "t2", "t3"], tables: true }]);
    expect(chipSections(schema, "setup", ["t1", "t2"])[0].tables).toBe(false);
  });

  it("keeps the fields and the many tables of one group under one heading", () => {
    const fields = { ...schema, parameters: [...(schema.parameters ?? []), { id: "set", group: "coefficients" }] };
    expect(chipSections(fields, "setup", ["set", "t1", "t2", "t3"])).toEqual([
      { label: "Coefficients", ids: ["set"], tables: false },
      { label: "Coefficients", ids: ["t1", "t2", "t3"], tables: true, continued: true },
    ]);
  });
});

describe("a chip's sections", () => {
  const schema: SchemaJson = {
    groups: [
      { id: "sweep", label: "Sweep" },
      { id: "maps", label: "Maps" },
    ],
    parameters: [
      { id: "points", group: "sweep" },
      { id: "plain" },
      { id: "a", group: "maps", type: "table", access: "read" },
      { id: "b", group: "maps", type: "table", access: "read" },
      { id: "c", group: "maps", type: "table", access: "read" },
      { id: "d", group: "maps", type: "table" },
    ],
  } as SchemaJson;

  it("puts the chip's own group first without a heading and draws three read-only tables as one", () => {
    expect(chipSections(schema, "sweep", ["points", "a", "plain", "b", "c", "d"])).toEqual([
      { label: "", ids: ["points", "plain"], tables: false },
      { label: "Maps", ids: ["d"], tables: false },
      { label: "Maps", ids: ["a", "b", "c"], tables: true, continued: true }, // under the same heading
    ]);
    // two tables are drawn each for itself
    expect(chipSections(schema, "sweep", ["a", "b"])).toEqual([{ label: "Maps", ids: ["a", "b"], tables: false }]);
  });
});

it("shows a device's own level offset without opening More", () => {
  const schema = { parameters: [{ id: "ref_level.offset", advanced: true }, { id: "other", advanced: true }, { id: "plain" }] } as unknown as SchemaJson;
  const chip = { id: "amplitude", label: "Amplitude", parameterIds: [], actionIds: [] };
  expect(underMore(schema, chip, ["ref_level.offset", "other", "plain"])).toEqual(["other"]);
});

describe("chipRow", () => {
  const rows = { trace: false, standards: false, bandwidth: false, amplitude: false, record: false };

  it("adds the card's own sections in order, the record last and no mode", () => {
    const row = chipRow(analyzerSchema(), {}, { trace: true, standards: false, bandwidth: true, amplitude: true, record: true });
    const ids = row.map((chip) => chip.id);
    expect(ids).not.toContain("mode");
    expect(ids).not.toContain("standards");
    expect(ids.indexOf("traces")).toBeLessThan(ids.indexOf("markers"));
    expect(ids.at(-1)).toBe("record");
    expect(new Set(ids).size).toBe(ids.length);
  });

  it("is empty without a schema and nothing to add", () => {
    expect(chipRow(null, {}, rows)).toEqual([]);
  });
});
