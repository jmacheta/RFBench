/** One row per measurement: what the UI says of a header with known numbers. */

import { describe, expect, it } from "vitest";
import {
  defaultMeasurement,
  limitLines,
  measurementArt,
  measurementHeadline,
  measurementRows,
  measurements,
  measurementValue,
  zero_span_measurements,
  type MeasurementReadout,
  type MeasurementSetting,
} from "./measure";

interface Row {
  unit: string;
  xUnit?: string;
  fields: Partial<MeasurementReadout>;
  setting?: Partial<MeasurementSetting>;
  value: string; // the panel's line
  headline: [label: string, value: string, unit: string];
  rows: string[];
  marks?: string[];
  lines?: number; // vertical lines of the art
  bands?: number;
  limits?: string[];
}

const table: Record<string, Row> = {
  channel_power: {
    unit: "dBm",
    fields: { value: -40.04, density: -110.26 },
    value: "−40.0 dBm",
    headline: ["Channel power", "−40.0", "dBm"],
    rows: ["Density=−110.3 dBm/Hz"],
    bands: 1,
  },
  aclr: {
    unit: "dBm",
    fields: { value: -40, adjacent: [{ offset: 2e6, bandwidth: 1e6, lower_power: -40.001, lower_ratio: -0.001, upper_ratio: undefined }] },
    setting: { adjacent: [{ offset: 2e6, bandwidth: 1e6 }] },
    value: "0.0 dBc",
    headline: ["ACLR", "0.0", "dBc"],
    rows: ["Channel power=−40.0 dBm", "A1 lower=−40.0 dBm", "A1 lower rel=0.0 dBc", "A1 upper=outside the span"],
    bands: 3,
  },
  obw: {
    unit: "Hz",
    fields: { value: 40000, lower: 99.98e6, upper: 100.02e6, centre: 100e6, offset: 0 },
    value: "40 kHz",
    headline: ["OBW", "40", "kHz"],
    rows: ["Lower=99.98 MHz", "Upper=100.02 MHz", "Center=100 MHz", "Center offset=0 Hz"],
    lines: 2,
  },
  cnr: {
    unit: "dB",
    fields: { value: 31.236, carrier: -40, noise: -71.2, density: -130, cn0: 91.2 },
    value: "31.24 dB",
    headline: ["C/N", "31.24", "dB"],
    rows: ["Carrier=−40.0 dBm", "Noise power=−71.2 dBm", "Noise density=−130.0 dBm/Hz", "C/N0=91.20 dB"],
    bands: 2,
  },
  harmonics: {
    unit: "dBm",
    fields: {
      value: -40,
      fundamental_x: 100e6,
      harmonics: [
        { n: 2, x: 200e6, level: -61.234, at_most: true, reason: "" },
        { n: 3, x: 300e6, level: -55, at_most: false, reason: "" },
        { n: 4, reason: "outside span" },
      ],
      thd_percent: 0.19,
      thd_db: -54.4,
    },
    value: "−40.0 dBm",
    headline: ["Harmonics", "−40.0", "dBm"],
    rows: ["f0=100 MHz", "H2=200 MHz", "H2 level=≤ −61.2 dBc", "H3=300 MHz", "H3 level=−55.0 dBc", "H4=outside span", "THD=0.19 %", "THD=−54.40 dB"],
    marks: ["f0", "H2", "H3"],
  },
  toi: {
    unit: "dBm",
    fields: {
      value: 12.34,
      at_least: true,
      tone1_x: 99e6,
      tone1_power: -20,
      tone2_x: 101e6,
      tone2_power: -20,
      im3_lower: { x: 97e6, power: -90, toi: 15, at_least: true, reason: "" },
      im3_upper: { x: 103e6, power: -80, toi: 12.34, at_least: false, reason: "" },
    },
    value: "≥ 12.3 dBm",
    headline: ["TOI", "≥ 12.3", "dBm"],
    rows: [
      "Tone 1=99 MHz",
      "Tone 1 level=−20.0 dBm",
      "Tone 2=101 MHz",
      "Tone 2 level=−20.0 dBm",
      "IM3 lower=97 MHz",
      "IM3 lower lvl=−90.0 dBm",
      "TOI lower=≥ 15.0 dBm",
      "IM3 upper=103 MHz",
      "IM3 upper lvl=−80.0 dBm",
      "TOI upper=12.3 dBm",
    ],
    marks: ["f1", "f2", "IM3", "IM3"],
  },
  peak_table: {
    unit: "dBm",
    fields: { value: -40, peaks: [{ x: 100e6, y: -40 }, { x: 101e6, y: -0.04 }], threshold: -70 },
    value: "−40.0 dBm",
    headline: ["Peaks", "−40.0", "dBm"],
    rows: ["P1=100 MHz", "P1 level=−40.0 dBm", "P2=101 MHz", "P2 level=0.0 dBm"],
    marks: ["P1", "P2"],
  },
  phase_noise: {
    unit: "dBc/Hz",
    fields: {
      fundamental_x: 100e6,
      carrier: -40,
      noise_points: [
        { offset: 1e3, level: -90, at_most: false, reason: "", limit: -80, margin: 10, passed: true },
        { offset: 1e6, level: -120, at_most: true, reason: "", limit: -130, margin: -10 },
      ],
      jitter_deg: 0.5,
      jitter_at_most: true,
      int_start: 1e3,
      int_stop: 1e6,
      passed: true,
      worst_margin: 10,
      worst_offset: 1e3,
    },
    value: "—",
    headline: ["Phase noise", "", ""],
    rows: ["Verdict=pass", "Worst margin=10.00 dB at 1 kHz", "Carrier=100 MHz", "Carrier level=−40.0 dBm", "RMS jitter=≤ 0.5°", "Integrated=1 kHz … 1 MHz"],
    lines: 5,
    limits: ["1 kHz|−90.0 dBc/Hz|10.00 dB|PASS", "1 MHz|≤ −120.0 dBc/Hz|no verdict|"],
  },
  sem: {
    unit: "dB",
    fields: { value: 4, carrier: -40, passed: true, segments: [{ x: 101e6, level: -80, limit: -76, margin: 4, passed: true, reason: "" }] },
    setting: { segments: [{ start: 1e6, stop: 2e6, side: "both", dbc: -30 }] },
    value: "4.00 dB",
    headline: ["Mask margin", "4.00", "dB"],
    rows: ["Verdict=pass", "Reference=−40.0 dBm"],
    bands: 1,
    limits: ["±1–2 MHz|−30 dBc|margin 4.00 dB|PASS"],
  },
  spurious: {
    unit: "dB",
    fields: { value: -2, passed: false, found: 1, spurs: [{ x: 103e6, level: -38, limit: -40, margin: -2, range: 1, harmonic: 2 }] },
    setting: { ranges: [{ start: 90e6, stop: 110e6, limit: -40 }] },
    value: "−2.00 dB",
    headline: ["Spur margin", "−2.00", "dB"],
    rows: ["Verdict=FAIL", "Found=1", "1 H2=103 MHz, −38.0 dBm", "1 margin=−2.00 dB"],
    marks: ["H2"],
    limits: ["90–110 MHz|−40 dBm|margin −2.00 dB|FAIL"],
  },
  noise_figure: {
    unit: "dB",
    fields: { value: 6.5, density: -167.5 },
    value: "6.50 dB",
    headline: ["Noise figure", "6.50", "dB"],
    rows: ["Noise=−167.5 dBm/Hz"],
    bands: 0,
  },
  filter: {
    unit: "Hz",
    fields: { value: 2e8, shape: "bandpass", lower: 2.3e9, upper: 2.5e9, centre: 2.4e9, quality: 12, loss: 1.5 },
    value: "200 MHz",
    headline: ["Bandwidth", "200", "MHz"],
    rows: ["Type=Bandpass", "Lower=2.3 GHz", "Upper=2.5 GHz", "Center=2.4 GHz", "Q=12", "Insertion loss=1.50 dB"],
    lines: 2,
  },
  compression: {
    unit: "dBm",
    fields: { value: -5, gain: 20, level_out: 14 },
    value: "−5.0 dBm",
    headline: ["Compression", "−5.0", "dBm"],
    rows: ["Gain=20.00 dB", "Output=14.0 dBm"],
  },
  cable_loss: {
    unit: "dB",
    fields: { value: 1.234, start_loss: 0.5, stop_loss: 2, per_metre: 0.12 },
    value: "1.23 dB",
    headline: ["Cable loss", "1.23", "dB"],
    rows: ["Loss at start=0.50 dB", "Loss at stop=2.00 dB", "Loss per metre=0.12 dB/m"],
  },
  burst: {
    unit: "dBm",
    xUnit: "s",
    fields: { value: -40, threshold: -43, off_level: -90, rise_time: 1e-5, fall_time: 1e-5, width: 0.002, period: 0.01, frequency: 100, duty_cycle: 20, on_periods: [{ start: 0, end: 0.002 }] },
    value: "−40.0 dBm",
    headline: ["Burst", "−40.0", "dBm"],
    rows: ["Threshold=−43.0 dBm", "Off level=−90.0 dBm", "Rise=10 µs", "Fall=10 µs", "Width=2 ms", "Period=10 ms", "Rep. frequency=100 Hz", "Duty cycle=20 %"],
    bands: 1,
  },
  gate: {
    unit: "dBm",
    xUnit: "s",
    fields: { value: -40, peak: -36.5, min: -46 },
    value: "−40.0 dBm",
    headline: ["Gate", "−40.0", "dBm"],
    rows: ["Peak=−36.5 dBm", "Min=−46.0 dBm"],
  },
  am: {
    unit: "%",
    xUnit: "s",
    fields: { value: 50, frequency: 100, vmax: -36.5, vmin: -46 },
    value: "50 %",
    headline: ["AM depth", "50.0", "%"],
    rows: ["Modulation frequency=100 Hz", "Vmax=−36.5 dBm", "Vmin=−46.0 dBm"],
  },
};

const all = [...measurements, ...zero_span_measurements];
const nonsense = /[-−]0(\.0+)?(?![\d.])|NaN|undefined|Infinity/;

function said(id: string, row: Row, fields: Partial<MeasurementReadout>): { value: string; rows: string[]; headline: string; limits: string[]; marks: string[]; art: ReturnType<typeof measurementArt> } {
  const readout: MeasurementReadout = { id, unit: row.unit, warnings: [], ...fields };
  const setting = { ...defaultMeasurement(id, 90e6, 110e6), ...row.setting };
  const headline = measurementHeadline(readout)!;
  const art = measurementArt(readout, setting);
  return {
    value: measurementValue(readout),
    rows: measurementRows(readout, row.xUnit ?? "Hz", "dBm").map((entry) => `${entry.label}=${entry.value}`),
    headline: `${headline.label} ${headline.value} ${headline.unit} ${headline.warnings} ${headline.verdict?.text ?? ""}`,
    limits: limitLines(readout, setting, "Hz", "dBm").map((line) => `${line.name}|${line.value}|${line.margin}|${line.verdict}`),
    marks: (art?.marks ?? []).map((mark) => mark.label),
    art,
  };
}

it("has a row for every measurement", () => {
  expect(Object.keys(table).sort()).toEqual(all.map((entry) => entry.id).sort());
});

describe.each(all)("$id", ({ id }) => {
  const row = table[id] ?? { unit: "", fields: {}, value: "", headline: ["", "", ""], rows: [] };

  it("says a full header", () => {
    const readout: MeasurementReadout = { id, unit: row.unit, warnings: [], ...row.fields };
    const shown = said(id, row, row.fields);
    expect(shown.value).toBe(row.value);
    expect(measurementHeadline(readout)).toMatchObject({ label: row.headline[0], value: row.headline[1], unit: row.headline[2] });
    expect(shown.rows).toEqual(row.rows);
    expect(shown.marks).toEqual(row.marks ?? []);
    expect(shown.art?.lines.length).toBe(row.lines ?? 0);
    expect(shown.art?.bands.length).toBe(row.bands ?? 0);
    expect(shown.limits).toEqual(row.limits ?? []);
    expect(JSON.stringify([shown.value, shown.rows, shown.headline, shown.limits])).not.toMatch(nonsense);
  });

  it("says a refusal and a header without fields", () => {
    const refused = said(id, row, { warnings: ["no signal above the noise"] });
    expect(refused.headline).toContain("no signal above the noise");
    expect(refused.value).toBe("—");
    const bare = said(id, row, {});
    for (const shown of [refused, bare]) {
      expect(JSON.stringify([shown.value, shown.rows, shown.headline, shown.limits, shown.marks])).not.toMatch(nonsense);
    }
  });
});
