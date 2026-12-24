import { describe, expect, it } from "vitest";
import {
  buildPanel,
  convertText,
  decadeStops,
  rangeText,
  siUnit,
  sliderInput,
  sliderPosition,
  sliderValue,
  type ParameterModel,
  type PanelModel,
  type SchemaJson,
  type SliderModel,
  type TextResult,
} from "./panel";

// The sim's analyzer schema, built by hand from schema_for(Mode::analyzer) in plugins/sim/sim_device.cpp, with every
// field the server's codec writes and one action with a prompt, which the sim has none of.
const simAnalyzer: SchemaJson = {
  device_label: "Simulated analyzer (sim)",
  groups: [
    { id: "spectrum", label: "Spectrum", parent: "" },
    { id: "tone", label: "Tone", parent: "" },
  ],
  parameters: [
    {
      id: "mode",
      label: "Mode",
      description: "What the device does; changing it changes the schema.",
      type: "choice",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [
        { id: "analyzer", label: "analyzer", tag_value: "analyzer" },
        { id: "generator", label: "generator", tag_value: "generator" },
        { id: "iq", label: "iq", tag_value: "iq" },
      ],
      columns: [],
      shapes_data: true,
      tag: "device.mode",
      group: "",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep.start",
      label: "Start",
      description: "Part of the sweep window, in Hz.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [{ min: 0, max: 6e9, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.start",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep.stop",
      label: "Stop",
      description: "Part of the sweep window, in Hz.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [{ min: 0, max: 6e9, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.stop",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep.center",
      label: "Center",
      description: "Part of the sweep window, in Hz.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [{ min: 0, max: 6e9, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.center",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep.span",
      label: "Span",
      description: "Part of the sweep window, in Hz.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [{ min: 0, max: 6e9, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.span",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep.points",
      label: "Points",
      description: "Points per trace.",
      type: "integer",
      access: "read_write",
      unit: "",
      ranges: [{ min: 11, max: 10001, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.points",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "rbw",
      label: "RBW",
      description: "Resolution bandwidth; requests are coerced to the 1-3-10 ladder.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [],
      allowed: [10, 30, 100, 300, 1000, 3000, 10000, 30000, 100000, 300000, 1000000, 3000000],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.rbw",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "rbw.auto",
      label: "RBW auto",
      description: "RBW = span / 500, coerced to the ladder.",
      type: "boolean",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "",
      group: "spectrum",
      auto_of: "rbw",
      log_scale: false,
    },
    {
      id: "detector",
      label: "Detector",
      description: "What each point of the trace holds.",
      type: "choice",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [
        { id: "peak", label: "peak", tag_value: "peak" },
        { id: "sample", label: "sample", tag_value: "sample" },
        { id: "rms", label: "rms", tag_value: "rms" },
      ],
      columns: [],
      shapes_data: true,
      tag: "spectrum.detector",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "trace[1].mode",
      label: "Trace mode",
      description: "Device-side trace processing; frames arrive already held.",
      type: "choice",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [
        { id: "clear_write", label: "clear_write", tag_value: "clear_write" },
        { id: "max_hold", label: "max_hold", tag_value: "max_hold" },
        { id: "average", label: "average", tag_value: "average" },
      ],
      columns: [],
      shapes_data: true,
      tag: "spectrum.trace_mode",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep_time",
      label: "Sweep time",
      description: "Duration of one sweep.",
      type: "real",
      access: "read_write",
      unit: "s",
      ranges: [{ min: 0.01, max: 600, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "spectrum.sweep_time",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "sweep_time.auto",
      label: "Sweep time auto",
      description: "Sweep time = 2 * span / RBW squared, clamped to 0.01-600 s.",
      type: "boolean",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "",
      group: "spectrum",
      auto_of: "sweep_time",
      log_scale: false,
    },
    {
      id: "ref_level",
      label: "Reference level",
      description: "The top of the display, in dBm; a plugin-side value of the simulator.",
      type: "real",
      access: "read_write",
      unit: "dBm",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "spectrum.ref_level",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "display.range",
      label: "Display range",
      description: "The level span of the display from the reference level down, in dB.",
      type: "real",
      access: "read_write",
      unit: "dB",
      ranges: [{ min: 10, max: 200, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "spectrum.display_range",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "trace[2].enabled",
      label: "Trace 2",
      description: "Adds a second channel with the sample detector to every frame.",
      type: "boolean",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: true,
      tag: "",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "continuous",
      label: "Continuous",
      description: "The device sweeps on its own; when off it sweeps only when armed.",
      type: "boolean",
      access: "read_write",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "spectrum.continuous",
      group: "spectrum",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "tone.frequency",
      label: "Tone frequency",
      description: "Frequency of the simulated tone.",
      type: "real",
      access: "read_write",
      unit: "Hz",
      ranges: [{ min: 0, max: 6e9, step: 0 }],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "",
      group: "tone",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "tone.level",
      label: "Tone level",
      description: "Level of the simulated tone.",
      type: "real",
      access: "read_write",
      unit: "dBm",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "",
      group: "tone",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "noise_floor",
      label: "Noise floor",
      description: "Noise floor: -174 dBm/Hz + 10 log10(RBW * ENBW) + a 10 dB noise figure.",
      type: "real",
      access: "read",
      unit: "dBm",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "",
      group: "",
      auto_of: "",
      log_scale: false,
    },
    {
      id: "enbw_ratio",
      label: "ENBW ratio",
      description: "Equivalent noise bandwidth divided by RBW.",
      type: "real",
      access: "read",
      unit: "",
      ranges: [],
      allowed: [],
      choices: [],
      columns: [],
      shapes_data: false,
      tag: "spectrum.enbw_ratio",
      group: "",
      auto_of: "",
      log_scale: false,
    },
  ],
  actions: [
    {
      id: "single_sweep",
      label: "Single sweep",
      description: "Arms one sweep; its frame comes from acquire.",
      arguments: [],
      results: [],
      prompt: "",
      long_running: false,
      cancellable: false,
      tag: "spectrum.single_sweep",
      group: "spectrum",
    },
    {
      id: "self_test",
      label: "Self test",
      description: "Runs for five seconds and reports pass.",
      arguments: [],
      results: [
        {
          id: "result",
          label: "Result",
          description: "",
          type: "text",
          access: "read_write",
          unit: "",
          ranges: [],
          allowed: [],
          choices: [],
          columns: [],
          shapes_data: false,
          tag: "",
          group: "",
          auto_of: "",
          log_scale: false,
        },
      ],
      prompt: "",
      long_running: true,
      cancellable: true,
      tag: "",
      group: "",
    },
    {
      id: "calibrate",
      label: "Calibrate",
      description: "Runs the calibration.",
      arguments: [],
      results: [],
      prompt: "Connect OPEN to port 1",
      long_running: false,
      cancellable: false,
      tag: "",
      group: "",
    },
  ],
  streams: [{ id: "spectrum", label: "Spectrum", kind: "trace", channels: ["trace[1]"], group: "spectrum" }],
};

// Groups nested by `parent`: the sim has none, so a schema of its own covers the nesting and its order.
const nestedGroups: SchemaJson = {
  device_label: "nested",
  groups: [
    { id: "outer", label: "Outer", parent: "" },
    { id: "inner", label: "Inner", parent: "outer" },
    { id: "sibling", label: "Sibling", parent: "outer" },
    { id: "deep", label: "Deep", parent: "inner" },
  ],
  parameters: [
    { id: "p_outer", label: "Outer param", type: "real", group: "outer" },
    { id: "p_inner", label: "Inner param", type: "real", group: "inner" },
    { id: "p_sibling", label: "Sibling param", type: "real", group: "sibling" },
    { id: "p_deep", label: "Deep param", type: "real", group: "deep" },
  ],
  actions: [],
  streams: [],
};

// The kinds the sim has none of: a log-scale slider, a parameter with two ranges, and the read-only views.
const otherKinds: SchemaJson = {
  device_label: "other",
  groups: [],
  parameters: [
    { id: "log_param", label: "Log", type: "real", unit: "Hz", ranges: [{ min: 1, max: 100, step: 1 }], log_scale: true },
    {
      id: "two_ranges",
      label: "Two",
      type: "real",
      unit: "",
      ranges: [
        { min: 0, max: 10, step: 0 },
        { min: 100, max: 200, step: 0 },
      ],
    },
    { id: "a_table", label: "Table", type: "table", columns: ["frequency", "level"] },
    { id: "a_bytes", label: "Bytes", type: "bytes" },
    { id: "an_array", label: "Array", type: "real_array" },
    { id: "an_int_array", label: "Int array", type: "integer_array" },
    { id: "a_text", label: "Text", type: "text" },
  ],
  actions: [],
  streams: [],
};

/**
 * Looks a parameter model up by id, through the sections and their nested children.
 *
 * @param model the panel model
 * @param id the parameter id
 *
 * @return the parameter model, or undefined when the panel has no such parameter
 */
function findParameter(model: PanelModel, id: string): ParameterModel | undefined {
  for (const section of model.sections) {
    const found = section.parameters.find((parameter) => parameter.id === id);
    if (found !== undefined) {
      return found;
    }
    for (const child of section.children) {
      const nested = findParameter({ sections: [child] }, id);
      if (nested !== undefined) {
        return nested;
      }
    }
  }
  return undefined;
}

/**
 * The ids of the parameters of one section, in order.
 *
 * @param model the panel model
 * @param sectionId the section id
 *
 * @return the parameter ids of that section
 */
function parameterIds(model: PanelModel, sectionId: string): string[] {
  const section = model.sections.find((entry) => entry.id === sectionId);
  return section === undefined ? [] : section.parameters.map((parameter) => parameter.id);
}

describe("buildPanel", () => {
  it("builds the ungrouped section first and one section per group in schema order", () => {
    const model = buildPanel(simAnalyzer);
    expect(model.sections.map((section) => section.id)).toEqual(["", "spectrum", "tone"]);
    expect(parameterIds(model, "")).toEqual(["mode", "noise_floor", "enbw_ratio"]);
    expect(parameterIds(model, "spectrum")).toEqual([
      "sweep.start",
      "sweep.stop",
      "sweep.center",
      "sweep.span",
      "sweep.points",
      "rbw",
      "detector",
      "trace[1].mode",
      "sweep_time",
      "ref_level",
      "display.range",
      "trace[2].enabled",
      "continuous",
    ]);
    expect(parameterIds(model, "tone")).toEqual(["tone.frequency", "tone.level"]);
    const spectrum = model.sections.find((section) => section.id === "spectrum");
    expect(spectrum?.actions.map((action) => action.id)).toEqual(["single_sweep"]);
    const top = model.sections.find((section) => section.id === "");
    expect(top?.actions.map((action) => action.id)).toEqual(["self_test", "calibrate"]);
  });

  it("nests groups by parent and keeps the schema order at every level", () => {
    const model = buildPanel(nestedGroups);
    // Only the group without a parent is top level; the rest hang under it in schema order.
    expect(model.sections.map((section) => section.id)).toEqual(["outer"]);
    const outer = model.sections[0];
    expect(outer.parameters.map((parameter) => parameter.id)).toEqual(["p_outer"]);
    expect(outer.children.map((child) => child.id)).toEqual(["inner", "sibling"]);
    expect(outer.children[0].parameters.map((parameter) => parameter.id)).toEqual(["p_inner"]);
    expect(outer.children[0].children.map((child) => child.id)).toEqual(["deep"]);
    expect(outer.children[0].children[0].parameters.map((parameter) => parameter.id)).toEqual(["p_deep"]);
    expect(outer.children[1].parameters.map((parameter) => parameter.id)).toEqual(["p_sibling"]);
    // A parameter nested three levels deep is still findable.
    expect(findParameter(model, "p_deep")?.id).toBe("p_deep");
  });

  // One parameterized test for the control kind of every row parameter of the sim's analyzer schema.
  it("maps an action's prompt and its long-running and cancellable flags to the model", () => {
    const model = buildPanel(simAnalyzer);
    const top = model.sections.find((section) => section.id === "");
    // No sim action has a prompt, so the fixture's calibrate does; this covers the prompt the confirmation dialog shows.
    expect(top?.actions.find((action) => action.id === "calibrate")?.prompt).toBe("Connect OPEN to port 1");
    expect(top?.actions.find((action) => action.id === "calibrate")?.longRunning).toBe(false);
    expect(top?.actions.find((action) => action.id === "calibrate")?.cancellable).toBe(false);
    const selfTest = top?.actions.find((action) => action.id === "self_test");
    expect(selfTest?.prompt).toBe("");
    expect(selfTest?.longRunning).toBe(true);
    expect(selfTest?.cancellable).toBe(true);
  });

  it.each([
    ["mode", "select"],
    ["detector", "select"],
    ["trace[1].mode", "select"],
    ["sweep.start", "number"],
    ["sweep.stop", "number"],
    ["sweep.center", "number"],
    ["sweep.span", "number"],
    ["sweep.points", "number"],
    ["rbw", "number"],
    ["sweep_time", "number"],
    ["ref_level", "number"],
    ["display.range", "number"],
    ["tone.frequency", "number"],
    ["tone.level", "number"],
    ["continuous", "switch"],
    ["trace[2].enabled", "switch"],
    ["noise_floor", "readonly"],
    ["enbw_ratio", "readonly"],
  ])("gives %s a %s control", (id, kind) => {
    expect(findParameter(buildPanel(simAnalyzer), id)?.kind).toBe(kind);
  });

  it("offers the choices of a choice parameter as select options and the allowed values of a number parameter as slider stops", () => {
    const model = buildPanel(simAnalyzer);
    expect(findParameter(model, "mode")?.options).toEqual([
      { value: "analyzer", label: "analyzer" },
      { value: "generator", label: "generator" },
      { value: "iq", label: "iq" },
    ]);
    expect(findParameter(model, "rbw")?.options).toEqual([]);
    expect(findParameter(model, "rbw")?.slider?.stops).toEqual(
      [10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6],
    );
  });

  it("marks a read access parameter read-only", () => {
    const model = buildPanel(simAnalyzer);
    expect(findParameter(model, "noise_floor")?.readOnly).toBe(true);
    expect(findParameter(model, "enbw_ratio")?.readOnly).toBe(true);
  });

  it("shows a table as a table with its columns", () => {
    const table = findParameter(buildPanel(otherKinds), "a_table");
    expect([table?.kind, table?.columns]).toEqual(["table", ["frequency", "level"]]);
  });

  it.each(["a_bytes", "an_array", "an_int_array"])("shows the %s type as read-only", (id) => {
    expect(findParameter(buildPanel(otherKinds), id)?.kind).toBe("readonly");
  });

  it("gives the text type a text control", () => {
    expect(findParameter(buildPanel(otherKinds), "a_text")?.kind).toBe("text");
  });

  it("does not mark a writable number parameter read-only", () => {
    expect(findParameter(buildPanel(otherKinds), "log_param")?.readOnly).toBe(false);
  });

  it("attaches an auto_of parameter as the auto switch of its target", () => {
    const model = buildPanel(simAnalyzer);
    expect(parameterIds(model, "spectrum")).not.toContain("rbw.auto");
    expect(parameterIds(model, "spectrum")).not.toContain("sweep_time.auto");
    const rbw = findParameter(model, "rbw");
    expect(rbw?.auto?.id).toBe("rbw.auto");
    expect(rbw?.auto?.kind).toBe("switch");
    expect(findParameter(model, "sweep_time")?.auto?.id).toBe("sweep_time.auto");
  });

  it("adds a slider when ranges has exactly one entry, logarithmic when log_scale", () => {
    const model = buildPanel(simAnalyzer);
    expect(findParameter(model, "sweep.start")?.slider).toEqual({
      min: 0, max: 6e9, step: null, log: false, stops: null, integer: false,
    });
    expect(findParameter(model, "sweep.points")?.slider).toEqual({
      min: 11, max: 10001, step: null, log: false, stops: null, integer: true,
    });
    const other = buildPanel(otherKinds);
    expect(findParameter(other, "log_param")?.slider).toEqual({
      min: 1, max: 100, step: 1, log: true, stops: null, integer: false,
    });
    // Two ranges give no slider.
    expect(findParameter(other, "two_ranges")?.slider).toBeNull();
  });

  it("steps a continuous log range through 1-3-10 with its ends", () => {
    expect(decadeStops({ min: 10, max: 10e6 })).toEqual([10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6, 10e6]);
    expect(decadeStops({ min: 15, max: 2500 })).toEqual([15, 30, 100, 300, 1e3, 2500]);
    expect(decadeStops({ min: 0, max: 100 })).toEqual([]);
    const model = buildPanel({
      ...otherKinds,
      parameters: [{ id: "rbw", type: "real", access: "read_write", unit: "Hz", log_scale: true, ranges: [{ min: 10, max: 10e6, step: 0 }] }],
    } as SchemaJson);
    expect(findParameter(model, "rbw")?.slider?.stops?.length).toBe(13);
  });

  it("maps slider positions to values: stops by index, log, and whole numbers for an integer", () => {
    const stops: SliderModel = { min: 10, max: 1e6, step: null, log: false, stops: [10, 100, 1e3, 1e6], integer: false };
    expect(sliderInput(stops)).toEqual({ min: 0, max: 3, step: 1 });
    expect(sliderValue(stops, 2)).toBe(1e3);
    expect(sliderValue(stops, 7)).toBe(1e6);
    expect(sliderPosition(stops, 2999.98)).toBe(2); // the nearest stop on a log scale: 3 kHz is nearer 1 kHz than 1 MHz
    expect(sliderPosition(stops, 400e3)).toBe(3);
    const points: SliderModel = { min: 11, max: 10001, step: null, log: false, stops: null, integer: true };
    expect(sliderInput(points).step).toBe(1);
    expect(sliderValue(points, 801.4)).toBe(801);
    const logInteger: SliderModel = { min: 1, max: 1000, step: null, log: true, stops: null, integer: true };
    expect(sliderValue(logInteger, 0.5)).toBe(32); // 1000^0.5 = 31.6
    expect(sliderPosition(logInteger, 1000)).toBe(1);
    const real: SliderModel = { min: 0, max: 6e9, step: null, log: false, stops: null, integer: false };
    expect(sliderInput(real).step).toBe("any");
    expect(sliderValue(real, 1.5e9 + 0.25)).toBe(1.5e9 + 0.25);
  });
});

describe("convertText", () => {
  const model = buildPanel(simAnalyzer);

  /**
   * Converts the text of one parameter's field; the lookup fails the test when the model lacks the parameter.
   *
   * @param id the parameter id
   * @param text the field text
   *
   * @return the conversion result
   */
  function convResult(id: string, text: string): TextResult {
    const parameter = findParameter(model, id);
    expect(parameter, `the panel has the parameter ${id}`).toBeDefined();
    return parameter === undefined ? { ok: false, reason: "no parameter" } : convertText(parameter, text);
  }

  /**
   * The value the text of one parameter's field converts to, or null when it is no value of the type.
   *
   * @param id the parameter id
   * @param text the field text
   *
   * @return the converted value or null
   */
  function conv(id: string, text: string): unknown {
    const result = convResult(id, text);
    return result.ok ? result.value : null;
  }

  it("converts integer text and marks text that is not an integer", () => {
    expect(conv("sweep.points", "1001")).toBe(1001);
    expect(conv("sweep.points", "-5")).toBe(-5);
    expect(conv("sweep.points", "1.5")).toBeNull();
    expect(conv("sweep.points", "1e3")).toBe(1000);
    expect(conv("sweep.points", "abc")).toBeNull();
    expect(conv("sweep.points", "")).toBeNull();
    expect(conv("sweep.points", "99999999999999999999")).toBeNull();
  });

  it("converts a prefixed integer text and rejects a fraction it leaves", () => {
    expect(conv("sweep.points", "1.5k")).toBe(1500); // the prefix makes it whole
    expect(conv("sweep.points", "0.5k")).toBe(500);
    expect(conv("sweep.points", "1.2345k")).toBeNull(); // 1234.5 is no count
  });

  it("converts real text and marks text that is not a finite number", () => {
    expect(conv("rbw", "1e3")).toBe(1000);
    expect(conv("rbw", "abc")).toBeNull();
    expect(conv("rbw", "")).toBeNull();
    expect(conv("rbw", "nan")).toBeNull();
    expect(conv("rbw", "Infinity")).toBeNull();
  });

  it("snaps a value of an allowed list to its nearest entry; a tie goes to the smaller one", () => {
    // The sim's RBW ladder: 4 kHz lands on 3 kHz, 20 kHz is between 10 and 30.
    expect(conv("rbw", "4000")).toBe(3000);
    expect(conv("rbw", "20 kHz")).toBe(10000);
    expect(conv("rbw", "0.01")).toBe(10);
    // A parameter without an allowed list keeps the typed value; the device's own rule stays.
    expect(conv("sweep.center", "100123457")).toBe(100123457);
  });

  it("snaps a tie to the smaller entry whatever the allowed list's order", () => {
    // The RBW ladder declared descending: 20 kHz is equidistant from 30 kHz and 10 kHz.
    const rbw = findParameter(model, "rbw");
    expect(rbw).toBeDefined();
    const descending: ParameterModel = { ...(rbw as ParameterModel), allowed: [30000, 10000, 3000, 1000] };
    expect(convertText(descending, "20 kHz")).toEqual({ ok: true, value: 10000 });
  });

  it("converts prefixed and unit-carrying number text", () => {
    expect(conv("sweep.center", "100M")).toBe(100e6);
    expect(conv("sweep.center", "433.92 M")).toBe(433.92e6);
    expect(conv("rbw", "30 kHz")).toBe(30000);
    expect(conv("tone.level", "-30")).toBe(-30);
    expect(conv("tone.level", "-30 dBm")).toBe(-30);
    expect(conv("tone.level", "1k dBm")).toBeNull(); // a dB unit takes no prefix
    expect(conv("sweep.start", "100 MHz")).toBe(100e6);
    expect(conv("sweep.start", "100 s")).toBeNull(); // the unit text has to be the parameter's unit
  });

  it("converts boolean text and marks anything else", () => {
    expect(conv("continuous", "true")).toBe(true);
    expect(conv("continuous", "false")).toBe(false);
    expect(conv("continuous", "yes")).toBeNull();
    expect(conv("continuous", "")).toBeNull();
  });

  it("converts choice text to the option id and marks empty text", () => {
    expect(conv("mode", "iq")).toBe("iq");
    expect(conv("mode", " peak ")).toBe("peak");
    expect(conv("mode", "")).toBeNull();
  });

  it("refuses text for a read-only parameter", () => {
    expect(conv("noise_floor", "5")).toBeNull();
  });

  it("carries the reason of text that is no value of the type", () => {
    expect(convResult("rbw", "abc")).toEqual({ ok: false, reason: "not a number" });
    expect(convResult("rbw", "100 X")).toEqual({ ok: false, reason: "unknown unit `X`" });
    expect(convResult("sweep.points", "1.5")).toEqual({ ok: false, reason: "not a whole number" });
  });
});
describe("sliders at their edges", () => {
  const slider = (more: Partial<SliderModel>): SliderModel => ({ min: 1, max: 1000, step: null, log: false, stops: null, integer: false, ...more });
  it("has a position domain of its own for stops, a log scale over a positive range, and a plain range", () => {
    expect(sliderInput(slider({ stops: [1, 2, 3] }))).toEqual({ min: 0, max: 2, step: 1 });
    expect(sliderInput(slider({ log: true }))).toEqual({ min: 0, max: 1, step: 0.001 });
    expect(sliderInput(slider({ log: true, min: 0 }))).toEqual({ min: 0, max: 1000, step: "any" });
    expect(sliderInput(slider({ integer: true }))).toEqual({ min: 1, max: 1000, step: 1 });
    expect(sliderInput(slider({ step: 5 }))).toEqual({ min: 1, max: 1000, step: 5 });
  });
  it("maps a log position and back, clamped to the slider", () => {
    const log = slider({ log: true, min: 10, max: 1000 });
    expect(sliderValue(log, 0.5)).toBeCloseTo(100);
    expect(sliderPosition(log, 100)).toBeCloseTo(0.5);
    expect(sliderPosition(log, 1)).toBe(0);
    expect(sliderPosition(log, 1e6)).toBe(1);
    expect(sliderValue(slider({ log: true, min: 0 }), 5)).toBe(5);
    expect(sliderPosition(slider({ log: true, min: 0 }), 5)).toBe(5);
    expect(sliderPosition(slider({}), 7)).toBe(7);
  });
  it("finds the nearest stop by ratio for positive values and by difference otherwise", () => {
    const stops = slider({ stops: [1, 10, 100] });
    expect(sliderPosition(stops, 40)).toBe(2);
    expect(sliderPosition(stops, 4)).toBe(1);
    expect(sliderPosition(stops, -5)).toBe(0);
    const signed = slider({ stops: [-20, 0, 10] });
    expect(sliderPosition(signed, 9)).toBe(2);
    expect(sliderPosition(signed, -12)).toBe(0);
    expect(sliderValue(stops, -1)).toBe(1);
    expect(sliderValue(stops, 9)).toBe(100);
    expect(sliderValue(stops, 1.4)).toBe(10);
  });
  it("steps decades only over a positive range", () => {
    expect(decadeStops({ min: 0, max: 100 })).toEqual([]);
    expect(decadeStops({ min: 5, max: 5 })).toEqual([]);
    expect(decadeStops({})).toEqual([]);
    expect(decadeStops({ min: 2, max: 30 })).toEqual([2, 3, 10, 30]);
    expect(decadeStops({ min: 3, max: 10 })).toEqual([3, 10]);
  });
});

describe("what a schema leaves out", () => {
  const panel = buildPanel({
    groups: [{ id: "a" }, { id: "b", label: "", parent: "nowhere" }, { id: "c", label: "C", parent: "c" }],
    parameters: [
      { id: "plain", access: "read" },
      { id: "gain", group: "a", allowed: [7], unit: "dB" },
      { id: "level", group: "a", type: "real", ranges: [{ min: -10, max: 10, step: 0 }] },
      { id: "width", group: "a", allowed: [30, 10, 30], unit: "Hz" },
      { id: "choose", group: "a", type: "choice", choices: [{ id: "x", label: "", tag_value: "" }, { id: "y", label: "Why", tag_value: "" }] },
      { id: "odd", group: "a", type: "mystery" },
      { id: "lost", group: "missing" },
    ],
    actions: [{ id: "go" }, { id: "stop", label: "", group: "a" }],
  });
  const all = [...panel.sections.flatMap((section) => [...section.parameters])];
  const find = (id: string) => all.find((entry) => entry.id === id)!;
  it("names sections, parameters and actions by their ids and keeps the ungrouped ones first", () => {
    expect(panel.sections.map((section) => [section.id, section.label])).toEqual([["", ""], ["a", "a"], ["b", "b"], ["c", "C"]]);
    expect(panel.sections[0].parameters.map((entry) => entry.id)).toEqual(["plain", "lost"]);
    expect(panel.sections[0].actions[0]).toEqual({ id: "go", label: "go", description: "", prompt: "", longRunning: false, cancellable: false, results: [] });
    expect(panel.sections[1].actions.map((action) => action.label)).toEqual(["stop"]);
  });
  it("is a real number without type, unit, label or description", () => {
    expect(find("plain")).toMatchObject({ label: "plain", description: "", unit: "", type: "real", kind: "readonly", range: "", readOnly: true, columns: [], allowed: [] });
    expect(find("odd").kind).toBe("readonly");
    expect(find("lost").kind).toBe("number");
    expect(find("lost").slider).toBeNull();
  });
  it("offers one allowed value beside the field, two as the stops, a range as the slider", () => {
    expect(find("gain").options).toEqual([{ value: 7, label: "7 dB" }]);
    expect(find("gain").slider).toBeNull();
    expect(find("gain").range).toBe("");
    expect(find("width").slider).toMatchObject({ stops: [10, 30], min: 10, max: 30 });
    expect(find("width").options).toEqual([]);
    expect(find("width").range).toBe("30 Hz, 10 Hz, 30 Hz");
    expect(find("level").slider).toEqual({ min: -10, max: 10, step: null, log: false, stops: null, integer: false });
    expect(find("level").range).toBe("−10 to 10");
    expect(find("choose").options).toEqual([{ value: "x", label: "x" }, { value: "y", label: "Why" }]);
  });
  it("leaves out the top section when nothing is ungrouped", () => {
    expect(buildPanel({ groups: [{ id: "a" }], parameters: [{ id: "p", group: "a" }] }).sections.map((section) => section.id)).toEqual(["a"]);
    expect(buildPanel({}).sections).toEqual([]);
    expect(buildPanel({ actions: [{ id: "go" }] }).sections).toHaveLength(1);
  });
});

describe("text that is no value", () => {
  const parameter = (kind: ParameterModel["kind"], type = "real") => buildPanel({ parameters: [{ id: "p", type }] }).sections[0].parameters.map((entry) => ({ ...entry, kind }))[0];
  it("says why for every kind", () => {
    expect(convertText(parameter("switch"), "yes")).toEqual({ ok: false, reason: "not true or false" });
    expect(convertText(parameter("switch"), " false ")).toEqual({ ok: true, value: false });
    expect(convertText(parameter("select"), "  ")).toEqual({ ok: false, reason: "empty" });
    expect(convertText(parameter("text"), " a ")).toEqual({ ok: true, value: "a" });
    expect(convertText(parameter("table"), "1")).toEqual({ ok: false, reason: "read-only" });
    expect(convertText(parameter("readonly"), "1")).toEqual({ ok: false, reason: "read-only" });
  });
  it("snaps only over a list of two or more", () => {
    const one = buildPanel({ parameters: [{ id: "p", allowed: [5] }] }).sections[0].parameters[0];
    expect(convertText(one, "9")).toEqual({ ok: true, value: 9 });
    const two = buildPanel({ parameters: [{ id: "p", allowed: [5, 9] }] }).sections[0].parameters[0];
    expect(convertText(two, "6")).toEqual({ ok: true, value: 5 });
    expect(convertText(two, "8")).toEqual({ ok: true, value: 9 });
  });
});

describe("a schema that says the least", () => {
  // built inside each test: a mutation run sees what a test itself runs
  const least = () => buildPanel({
    groups: [{ id: "child", parent: "child" }, { id: "orphan", parent: "gone", label: "" }],
    parameters: [
      { id: "bare" },
      { id: "one", type: "real", allowed: [10] },
      { id: "pick", type: "choice", choices: [{ id: "a", label: "", tag_value: "" }, { id: "b", label: "B", tag_value: "" }] },
      { id: "lost", group: "no such group" },
    ],
    actions: [{ id: "go" }],
  });
  const byId = () => new Map(least().sections.flatMap((section) => section.parameters).map((model) => [model.id, model]));

  it("names things by their ids and takes nothing else for granted", () => {
    const [panel, parameters] = [least(), byId()];
    expect(panel.sections.map((section) => section.label)).toEqual(["", "child", "orphan"]); // no group vanishes
    expect(panel.sections[0].parameters.map((model) => model.id)).toEqual(["bare", "one", "pick", "lost"]);
    expect(parameters.get("bare")).toMatchObject({ label: "bare", description: "", unit: "", type: "real", allowed: [], columns: [] });
    expect(panel.sections[0].actions[0]).toMatchObject({ label: "go", description: "", prompt: "", longRunning: false, cancellable: false, results: [] });
  });

  it("offers a single allowed value beside the field and labels a choice without a label by its id", () => {
    const parameters = byId();
    expect(parameters.get("one")?.options).toEqual([{ value: 10, label: "10" }]);
    expect(parameters.get("one")?.slider ?? null).toBeNull();
    expect(parameters.get("pick")?.options).toEqual([
      { value: "a", label: "a" },
      { value: "b", label: "B" },
    ]);
  });

  it("words the values a number permits, and only for one that can be written", () => {
    expect(rangeText({ id: "x", unit: "Hz", ranges: [{ min: 1e5, max: 6e9, step: 0 }] })).toBe("100 kHz to 6 GHz");
    expect(rangeText({ id: "x", unit: "Hz", allowed: [1e3, 3e3], ranges: [{ min: 1, max: 2, step: 0 }] })).toBe("1 kHz, 3 kHz");
    expect(rangeText({ id: "x", access: "read", ranges: [{ min: 1, max: 2, step: 0 }] })).toBe("");
    expect(rangeText({ id: "x" })).toBe("");
    expect([siUnit("Hz"), siUnit("s"), siUnit("dB")]).toEqual([true, true, false]);
    expect(decadeStops({ min: 2, max: 200 })).toEqual([2, 3, 10, 30, 100, 200]);
  });
});
