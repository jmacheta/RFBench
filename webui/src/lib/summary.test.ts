import { describe, expect, it } from "vitest";
import { chips } from "./groups";
import type { JsonValue, SchemaJson } from "./panel";
import fixture from "./fixtures/methods.json";
import type { MeasurementMethod } from "./measurement";
import { chipText, chipSummary, markerSummary, measureSummary, traceSummary, type ChipContext } from "./summary";

const methods = fixture.methods as MeasurementMethod[];

const schema: SchemaJson = {
  parameters: [
    { id: "start", type: "real", unit: "Hz", tag: "spectrum.start" },
    { id: "stop", type: "real", unit: "Hz", tag: "spectrum.stop" },
    { id: "att", type: "real", unit: "dB", tag: "spectrum.attenuation" },
    { id: "ref", type: "real", unit: "dBm", tag: "spectrum.ref_level" },
    { id: "rbw", type: "real", unit: "Hz", tag: "spectrum.rbw" },
    { id: "rbw_auto", type: "boolean", auto_of: "rbw" },
  ],
};

const summary = (id: string, values: Record<string, JsonValue>): string => chipSummary(schema, values, chips(schema).find((chip) => chip.id === id)!).join(", ");

describe("section summaries", () => {
  it("writes start and stop as one range", () => {
    expect(summary("frequency", { start: 88e6, stop: 108e6 })).toBe("88 – 108 MHz");
    expect(summary("frequency", { start: 9e3, stop: 108e6 })).toBe("9 kHz – 108 MHz");
    expect(summary("frequency", { start: 1e7, stop: 1e7 })).toBe("10 MHz, zero span");
  });

  it("names the values in the tag order and says auto", () => {
    expect(summary("amplitude", { att: 10, ref: -20 })).toBe("ref −20 dBm, att 10 dB");
    expect(summary("bandwidth", { rbw: 1e4, rbw_auto: true })).toBe("RBW 10 kHz auto");
    expect(summary("bandwidth", { rbw: 1e4, rbw_auto: false })).toBe("RBW 10 kHz");
    expect(summary("bandwidth", { rbw: null, rbw_auto: true })).toBe("RBW auto");
    expect(summary("bandwidth", {})).toBe("");
  });

  it("names the traces, markers and measurements", () => {
    const settings = { traces: [{ id: 1, source: "trace[1]", mode: "max_hold" as const }, { id: 2, source: "trace[2]", mode: "clear_write" as const }], excursion: 6, markers: [{ id: "M1", kind: "peak" as const }] };
    const channels = ["trace[1]", "trace[2]"];
    expect(traceSummary(settings, [], channels)).toEqual(["T1 max hold", "T2"]);
    expect(traceSummary(settings, [1], channels)).toEqual(["T2"]);
    expect(traceSummary(settings, [1, 2], channels)).toEqual(["none"]);
    const s11 = (id: number, mode: "average" | "max_hold") => ({ ...settings, traces: [{ id, source: "s11", mode, count: 16 }] });
    expect([s11(1, "max_hold"), s11(5, "max_hold"), s11(5, "average")].flatMap((held) => traceSummary(held, [], ["s11"]))).toEqual(["S11 max hold", "S11 max", "S11 avg 16"]);
    expect(markerSummary(settings)).toEqual(["M1"]);
    expect(markerSummary({ ...settings, markers: [] })).toEqual(["none"]);
    expect(measureSummary(methods, settings)).toEqual(["off"]);
    const power = { ...settings, measurement: { id: "channel_power", fields: {} }, limits: [{} as never] };
    expect(measureSummary(methods, power)).toEqual(["Channel power", "1 limit line"]);
    expect(measureSummary(methods, power, "standards")).toEqual(["off"]);
    expect(measureSummary(methods, { ...settings, measurement: { id: "sem", fields: {} } }, "standards")).toEqual(["Emission mask"]);
  });

  it("leaves out what the name of the section says, the expert settings and repeats", () => {
    const input: SchemaJson = {
      parameters: [
        { id: "receiver", type: "choice", group: "input", choices: [{ id: "rx1", label: "RX1", tag_value: "" }] },
        { id: "antenna", type: "choice", group: "input", choices: [{ id: "a", label: "LNAP", tag_value: "" }] },
        { id: "antenna2", type: "choice", group: "input", choices: [{ id: "a", label: "LNAP", tag_value: "" }] },
        { id: "dc", label: "DC offset", type: "real", group: "input", advanced: true },
      ],
    };
    const chip = chips(input)[0];
    expect(chipSummary(input, { receiver: "rx1", antenna: "a", antenna2: "a", dc: 1 }, chip)).toEqual(["RX1", "LNAP"]);
  });

  it("says an option without a tag only while it is on", () => {
    const input: SchemaJson = { parameters: [{ id: "tone", label: "Tone", type: "boolean", group: "input" }] };
    expect([true, false].map((tone) => chipSummary(input, { tone }, chips(input)[0]))).toEqual([["Tone on"], []]);
  });
});

describe("chipText", () => {
  const context = { schema: {}, values: {}, recording: null, rbws: [0, 1000], offset: -3, planTitle: "Plan", settings: { traces: [], markers: [] } } as unknown as ChipContext;
  const chip = (id: string) => ({ id, label: id, parameterIds: [], actionIds: [] });

  it("says the offset, the computed bandwidth, the plan and a recording", () => {
    expect(chipText(chip("amplitude"), context)).toEqual(["offset −3 dB"]);
    expect(chipText(chip("bandwidth"), context)).toEqual(["RBW auto", "RBW 1 kHz"]);
    expect(chipText(chip("standards"), context)).toEqual(["Plan"]);
    expect(chipText(chip("record"), context)).toEqual(["off"]);
  });
});
