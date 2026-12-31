import { describe, expect, it } from "vitest";
import { makeTile } from "./layout";
import { deviceColor, railCards, stateChips } from "./rail";
import type { SchemaJson } from "./panel";

/** As `devices.list` carries it. */
const device = (id: string, address: string) => ({ id, address, name: address, plots: true, generator: false });

describe("deviceColor", () => {
  it("gives neighbours different colours, starts over after six and dims an unknown one", () => {
    const devices = ["a", "b", "c", "d", "e", "f", "g"];
    expect(deviceColor(devices, "a")).toBe("var(--device-1)");
    expect(deviceColor(devices, "b")).toBe("var(--device-2)");
    expect(deviceColor(devices, "g")).toBe("var(--device-1)");
    expect(deviceColor(devices, "gone")).toBe("var(--text-dim)");
    expect(deviceColor(devices, "g", ["a", "b", "g"])).toBe("var(--device-3)");
    expect(deviceColor(devices, "a", ["a", "b", "g"])).toBe("var(--device-1)");
    expect(deviceColor(devices, "g", devices)).toBe("var(--device-1)");
  });
});

describe("railCards", () => {
  it("gives a card to every open device, also one without a tile, in the server's order, then the closed ones", () => {
    const tiles = [makeTile("b", "s", "trace"), makeTile("a", "s", "trace"), makeTile("c", "s", "trace")];
    // d3 is open with no tile in the tab; c is not open.
    const cards = railCards(tiles, [device("d2", "b"), device("d1", "a"), device("d3", "z")]);
    expect(cards.map((card) => card.address)).toEqual(["b", "a", "z", "c"]);
    expect(cards.map((card) => card.id)).toEqual(["d2", "d1", "d3", null]);
    expect(cards.map((card) => card.open)).toEqual([true, true, true, false]);
  });
  it("keeps one card per address when the server has an address open twice", () => {
    const tiles = [makeTile("a", "s", "trace")];
    const cards = railCards(tiles, [device("d1", "a"), device("d2", "a")]);
    expect(cards).toEqual([{ open: true, id: "d1", address: "a", name: "a" }]);
  });
  it("names the addresses a tab holds that are not open and puts them after the open ones", () => {
    const tiles = [makeTile("gone", "s", "trace"), makeTile("a", "s", "trace"), makeTile("gone", "s", "waterfall")];
    const cards = railCards(tiles, [device("d1", "a")]);
    expect(cards).toEqual([
      { open: true, id: "d1", address: "a", name: "a" },
      { open: false, id: null, address: "gone", name: "gone" },
    ]);
  });
});

describe("stateChips", () => {
  it("shows continuous and stopped from the spectrum.continuous value", () => {
    const schema: SchemaJson = { parameters: [{ id: "continuous", tag: "spectrum.continuous" }] };
    expect(stateChips(schema, { continuous: true })).toEqual([{ id: "state", label: "continuous", cal: false }]);
    expect(stateChips(schema, { continuous: false })).toEqual([{ id: "state", label: "stopped", cal: false }]);
    expect(stateChips(schema, {})).toEqual([]);
  });
  it("shows streaming for a device that carries only iq streams", () => {
    const schema: SchemaJson = { streams: [{ id: "rx", kind: "iq" }] };
    expect(stateChips(schema, {})).toEqual([{ id: "state", label: "streaming", cal: false }]);
  });
  it("names the calibration of a vna.calibration parameter and says no correction without one", () => {
    const schema: SchemaJson = { parameters: [{ id: "calibration.active", tag: "vna.calibration" }] };
    expect(stateChips(schema, { "calibration.active": "SOLT" })).toEqual([{ id: "correction", label: "SOLT", cal: true, title: "SOLT" }]);
    expect(stateChips(schema, { "calibration.active": "None" })).toEqual([{ id: "correction", label: "no calibration", cal: false, title: "No calibration" }]);
  });
  it("reads the transducer states for a device without vna.calibration", () => {
    const schema: SchemaJson = {
      parameters: [
        { id: "correction.transducer[1].state", tag: "correction.transducer" },
        { id: "correction.transducer[2].state", tag: "correction.transducer" },
      ],
    };
    expect(stateChips(schema, { "correction.transducer[1].state": false, "correction.transducer[2].state": true })).toEqual([
      { id: "correction", label: "correction on", cal: true },
    ]);
    expect(stateChips(schema, { "correction.transducer[1].state": false })).toEqual([{ id: "correction", label: "no correction", cal: false }]);
  });
  it("says nothing for a schema without either", () => {
    expect(stateChips({ parameters: [{ id: "trace[1].mode", tag: "spectrum.trace_mode" }] }, {})).toEqual([]);
    expect(stateChips(null, {})).toEqual([]);
  });
  it("shows the position chip of the device.position tag: the fix label with the satellite count, no chip while no fix is valid", () => {
    const schema: SchemaJson = {
      parameters: [
        { id: "position.fix", tag: "device.position", choices: [{ id: "none", label: "No fix", tag_value: "none" }, { id: "low", label: "Low", tag_value: "vendor:low" }] },
        { id: "position.satellites", tag: "device.position" },
      ],
    };
    expect(stateChips(schema, { "position.fix": "low", "position.satellites": 8 })).toEqual([{ id: "position", label: "Low · 8", cal: false }]);
    expect(stateChips(schema, { "position.fix": "none" })).toEqual([]);
    expect(stateChips(schema, {})).toEqual([]);
  });
});
describe("the output mark", () => {
  it("shows while a generator output is on", () => {
    const schema = { parameters: [{ id: "generator.output", type: "boolean", tag: "generator.output" }] } as unknown as SchemaJson;
    expect(stateChips(schema, { "generator.output": true }).map((chip) => chip.id)).toEqual(["output"]);
    expect(stateChips(schema, { "generator.output": false })).toEqual([]);
  });
});

describe("what a chip says", () => {
  const chips = (parameters: object[], values: Record<string, unknown>, extra = {}) => stateChips({ parameters, ...extra } as SchemaJson, values as never);

  it("titles the output and the calibration chip, and counts the satellites of a fix", () => {
    const [output, correction, position] = chips(
      [
        { id: "out", tag: "generator.output", type: "bool" },
        { id: "cal", tag: "vna.calibration" },
        { id: "gps.fix", tag: "device.position", choices: [{ id: "3d", label: "3D fix" }] },
        { id: "gps.satellites", tag: "device.position" },
      ],
      { out: true, cal: "SOLT 1-2 · 1.5 GHz", "gps.fix": "3d", "gps.satellites": 9 },
    );
    expect([output.label, output.warn, output.title]).toEqual(["output on", true, "The generator output is on"]);
    expect([correction.label, correction.title]).toEqual(["SOLT 1-2", "SOLT 1-2 · 1.5 GHz"]);
    expect(position.label).toBe("3D fix · 9");
    expect(chips([{ id: "cal", tag: "vna.calibration" }], { cal: "None" })[0].title).toBe("No calibration");
    expect(chips([{ id: "gps.fix", tag: "device.position" }], { "gps.fix": "2d" })[0].label).toBe("2d");
    expect(chips([{ id: "gps.fix", tag: "device.position" }], { "gps.fix": "none" })).toEqual([]);
  });
});
