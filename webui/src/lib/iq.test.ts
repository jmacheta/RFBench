import { describe, expect, it } from "vitest";
import { iqRange, iqViewChannels, largest } from "./iq";
import { traceStreams } from "./rendered";
import { iqKind, viewsFor } from "./views";
import type { SchemaJson } from "./panel";

const schema: SchemaJson = {
  streams: [
    { id: "rx", kind: "iq", channels: ["rx[1]"] },
    { id: "rx.spectrum", kind: "trace", channels: ["rx[1]"], source: "rx" },
    { id: "rx.time", kind: "trace", channels: ["i", "q", "amplitude", "level", "frequency", "phase"], source: "rx" },
    { id: "rx.constellation", kind: "trace", channels: ["iq"], source: "rx" },
  ],
};
const offered = (index: number): string[] => viewsFor(schema, schema.streams![index]).map((view) => view.id);

describe("the views of IQ", () => {
  it("are offered for their streams and for no other", () => {
    expect(offered(0)).toEqual([]);
    expect(offered(1)).toEqual(["trace", "waterfall"]);
    expect(offered(2)).toEqual(["iq_iq", "iq_amplitude", "iq_frequency", "iq_phase"]);
    expect(offered(3)).toEqual(["iq_constellation"]);
    expect(iqKind({ id: "rx.time", channels: [] })).toBe(""); // a device's own stream of that name
  });

  it("keep the constellation out of the cards' stream lists", () => {
    expect(traceStreams(schema).map((stream) => stream.id)).toEqual(["rx.spectrum", "rx.time"]);
  });

  it("draw their channels", () => {
    expect(iqViewChannels("iq_iq", {})).toEqual(["i", "q"]);
    expect(iqViewChannels("iq_amplitude", {})).toEqual(["amplitude"]);
    expect(iqViewChannels("iq_amplitude", { amplitude_db: true })).toEqual(["level"]);
    expect(iqViewChannels("trace", {})).toEqual([]);
  });

  it("start from ranges noise cannot widen where the values are bounded", () => {
    const noise = [new Float64Array([-4000, 5000])];
    expect(iqRange("iq_phase", noise, 1e6)).toEqual({ min: -180, max: 180 });
    expect(iqRange("iq_frequency", noise, 2000)).toEqual({ min: -1000, max: 1000 });
    expect(iqRange("iq_iq", [new Float64Array([-0.4, 0.2])], undefined)).toEqual({ min: -0.5, max: 0.5 });
    expect(iqRange("iq_amplitude", [new Float64Array([0.4])], undefined)).toEqual({ min: 0, max: 0.5 });
    expect(iqRange("iq_amplitude_db", noise, undefined)).toBeNull();
    expect(largest([new Float64Array(3)])).toBe(1);
  });
});
