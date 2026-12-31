import { describe, expect, it } from "vitest";
import { dataKind } from "./data_kind";
import { ccdfLevel, demodReadout, gaussianCcdf, iqRange, iqViewChannels, largest } from "./iq";
import { streamsWithData, traceStreams } from "./rendered";
import { iqKind, viewsFor } from "./views";
import type { SchemaJson } from "./panel";

const schema: SchemaJson = {
  streams: [
    { id: "rx", kind: "iq", channels: ["rx[1]"] },
    { id: "rx.spectrum", kind: "trace", channels: ["rx[1]"], source: "rx" },
    { id: "rx.time", kind: "trace", channels: ["i", "q", "amplitude", "level", "frequency", "phase"], source: "rx" },
    { id: "rx.constellation", kind: "trace", channels: ["iq"], source: "rx" },
    { id: "rx.demod", kind: "trace", channels: ["demod"], source: "rx" },
    { id: "rx.audio", kind: "trace", channels: ["demod"], source: "rx" },
    { id: "rx.ccdf", kind: "trace", channels: ["ccdf"], source: "rx" },
  ],
};
const offered = (index: number): string[] => viewsFor(schema, schema.streams![index]).map((view) => view.id);

describe("the views of IQ", () => {
  it("are offered for their streams and for no other", () => {
    expect(offered(0)).toEqual([]);
    expect(offered(1)).toEqual(["trace", "waterfall", "phase_noise", "trend"]);
    expect(offered(2)).toEqual(["iq_iq", "iq_amplitude", "iq_frequency", "iq_phase"]);
    expect(offered(3)).toEqual(["iq_constellation"]);
    expect(offered(4)).toEqual(["iq_demod"]);
    expect(offered(5)).toEqual(["iq_audio"]);
    expect(offered(6)).toEqual(["iq_ccdf"]);
    expect(iqKind({ id: "rx.time", channels: [] })).toBe(""); // a device's own stream of that name
  });

  it("keep the constellation and the CCDF out of the cards' stream lists", () => {
    expect(traceStreams(schema).map((stream) => stream.id)).toEqual(["rx.spectrum", "rx.time", "rx.demod", "rx.audio"]);
    expect(streamsWithData(schema, () => false).map((stream) => stream.id)).toEqual(["rx.spectrum", "rx.time"]);
    expect(streamsWithData(schema, (source) => source === "rx")).toHaveLength(4);
  });

  it("draw their channels", () => {
    expect(iqViewChannels("iq_iq", {})).toEqual(["i", "q"]);
    expect(iqViewChannels("iq_amplitude", {})).toEqual(["amplitude"]);
    expect(iqViewChannels("iq_amplitude", { amplitude_db: true })).toEqual(["level"]);
    expect(["iq_frequency", "iq_phase", "iq_demod", "iq_audio"].flatMap((view) => iqViewChannels(view, {}))).toEqual(["frequency", "phase", "demod", "demod"]);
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
    // without a bandwidth the frequency has no bounds of its own
    expect([iqRange("iq_frequency", noise, 0), iqRange("iq_frequency", noise, undefined)]).toEqual([null, null]);
  });

  it("give a demodulated signal no measurement of a level, and symmetric or 100 dB axes", () => {
    expect(dataKind(schema, schema.streams![4], "s")).toBe("demod");
    expect(dataKind(schema, schema.streams![5], "Hz")).toBe("demod");
    expect(dataKind(schema, schema.streams![2], "s")).toBe("zero_span");
    expect(iqRange("iq_demod", [new Float64Array([-4000, 5000])], 1e6)).toEqual({ min: -6000, max: 6000 });
    expect(iqRange("iq_audio", [new Float64Array([-90, 29.5])], undefined)).toEqual({ min: -60, max: 40 });
  });

  it("read out the numbers a demodulated frame carries, and its warnings", () => {
    const info = { "demod.half_peak": 1, "demod.rate": 1000, "demod.carrier_power": -6, "demod.power_unit": "dBFS", "demod.warning": "no carrier; overload" };
    expect(demodReadout(info, "pm")).toEqual({
      rows: [
        { label: "PM deviation ½ p-p", value: "1.000 rad (57.3°)" },
        { label: "Modulation rate", value: "1.0000 kHz" },
        { label: "Carrier power", value: "−6.0 dBFS" },
      ],
      warnings: ["no carrier", "overload"],
    });
    expect(demodReadout({}, "am")).toEqual({ rows: [], warnings: [] });
    const all = { "demod.peak_pos": 50, "demod.peak_neg": 49.5, "demod.rms": 35, "demod.carrier_error": 12.5, "demod.sinad": 40.04, "demod.thd": 1.234 };
    expect(demodReadout(all, "am").rows).toEqual([
      { label: "AM depth +", value: "50.00 %" },
      { label: "AM depth −", value: "49.50 %" },
      { label: "AM depth RMS", value: "35.00 %" },
      { label: "Carrier offset", value: "12.50 Hz" },
      { label: "SINAD", value: "40.04 dB" },
      { label: "THD", value: "1.23 %" },
    ]);
    expect(demodReadout({ "demod.peak_pos": 75000 }, "fm").rows).toEqual([{ label: "FM deviation +", value: "75.00 kHz" }]);
  });
});

describe("CCDF", () => {
  it("reads the level at a probability between two points, on the log scale the plot has", () => {
    expect(ccdfLevel([0, 1, 2, 3], [40, 10, 0.1, 0], 1)).toBeCloseTo(1.5);
    expect(ccdfLevel([0, 1, 2, 3], [40, 10, 0.1, 0], 0.05)).toBe(3); // the highest sample
    expect(ccdfLevel([0, 1], [40, 10], 1)).toBeNull();
    const xs = Array.from({ length: 201 }, (_value, index) => index / 10);
    expect(ccdfLevel(xs, xs.map(gaussianCcdf), 1)).toBeCloseTo(10 * Math.log10(Math.log(100)), 2);
  });
});
