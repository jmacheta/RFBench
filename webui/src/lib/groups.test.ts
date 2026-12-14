import { describe, expect, it } from "vitest";
import { more_group_id, softkeyGroups } from "./groups";
import type { SchemaJson } from "./panel";

/**
 * A schema with the tags of the analyzer mode of the sim and a few untagged parameters (doc/plugins/sim.md), and the
 * transducer parameters of doc/plugins/fsh.md.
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
      { id: "trace[2].enabled" },
      { id: "noise_floor", access: "read" },
    ],
    actions: [{ id: "single_sweep", tag: "spectrum.single_sweep" }, { id: "self_test" }],
  };
}

describe("softkeyGroups", () => {
  it("maps tagged parameters onto the groups of the tag table", () => {
    const groups = softkeyGroups(analyzerSchema());
    const ids = groups.map((group) => group.id);
    expect(ids).toEqual(["frequency", "bandwidth", "amplitude", "sweep", "transducers", more_group_id]);
    expect(groups[0].parameterIds).toContain("sweep.start");
    expect(groups[0].parameterIds).toContain("sweep.center");
    expect(groups[1].parameterIds).toContain("rbw");
    expect(groups[1].parameterIds).toContain("detector");
    expect(groups[2].parameterIds).toContain("unit.power");
    expect(groups[2].parameterIds).toContain("ref_level");
    expect(groups[3].parameterIds).toContain("sweep_time");
    expect(groups[4].parameterIds).toContain("correction.transducer[1].state");
    expect(groups[4].parameterIds).toContain("correction.transducer[1].select");
  });

  it("puts the auto switch of a parameter into the group of its target", () => {
    const groups = softkeyGroups(analyzerSchema());
    expect(groups[1].parameterIds).toContain("rbw.auto");
    expect(groups[3].parameterIds).toContain("sweep_time.auto");
  });

  it("puts parameters no tag names into More", () => {
    const groups = softkeyGroups(analyzerSchema());
    expect(groups[5].parameterIds).toContain("mode");
    expect(groups[5].parameterIds).toContain("trace[2].enabled");
    expect(groups[5].parameterIds).toContain("noise_floor");
  });

  it("leaves out a group the schema leaves empty, so the menu shows only what the device has", () => {
    const groups = softkeyGroups({ parameters: [{ id: "x" }] });
    expect(groups.map((group) => group.id)).toEqual([more_group_id]);
    expect(groups[0].parameterIds).toEqual(["x"]);
  });

  it("handles a schema without parameters", () => {
    expect(softkeyGroups({})).toEqual([]);
  });

  it("leaves the Transducers key out of a schema without the tag", () => {
    const without_tag = softkeyGroups({ parameters: [{ id: "rf.frequency", tag: "spectrum.center" }] });
    expect(without_tag.map((group) => group.id)).toEqual(["frequency"]);
  });

  it("puts the device.position values into the Position key and leaves the key out of a schema without the tag", () => {
    const groups = softkeyGroups({ parameters: [{ id: "position.fix", tag: "device.position" }] });
    expect(groups.map((group) => group.id)).toEqual(["position"]);
    expect(groups[0].parameterIds).toEqual(["position.fix"]);
    const without_tag = softkeyGroups({ parameters: [{ id: "gps.receiver" }] });
    expect(without_tag.map((group) => group.id)).toEqual([more_group_id]);
  });

  it("puts the spectrum.trigger parameters into the Trigger key after Sweep and leaves the key out without the tag", () => {
    const groups = softkeyGroups({
      parameters: [
        { id: "sweep_time", tag: "spectrum.sweep_time" },
        { id: "trigger.mode", tag: "spectrum.trigger" },
        { id: "trigger.level", tag: "spectrum.trigger" },
      ],
    });
    expect(groups.map((group) => group.id)).toEqual(["sweep", "trigger"]);
    expect(groups[1].parameterIds).toEqual(["trigger.mode", "trigger.level"]);
    const without_tag = softkeyGroups({ parameters: [{ id: "ref_level", tag: "spectrum.ref_level" }] });
    expect(without_tag.map((group) => group.id)).toEqual(["amplitude"]);
  });

  it("puts a tagged action into the group of its tag and an untagged one into More", () => {
    const groups = softkeyGroups(analyzerSchema());
    expect(groups[3].actionIds).toEqual(["single_sweep"]);
    expect(groups[5].actionIds).toContain("self_test");
    expect(groups.some((group) => group.id !== more_group_id && group.actionIds.includes("self_test"))).toBe(false);
  });
});