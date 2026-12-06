// The frame decoder and the axis formatting, without a browser.
import assert from "node:assert/strict";
import { test } from "node:test";

import { decodeFrame } from "../src/api.ts";
import { addMarker, describeMarkers, describePeak, nextName, removeMarker } from "../src/markers.ts";
import { describeLimit, describeMeasurement, measurementBands, nextLabel, parseLimitPoints } from "../src/measure.ts";
import { describeAllowed, describeOutputs, formatValue, isEditable, parseSetting, type SettingDescriptor } from "../src/settings.ts";
import { axisRange, formatFrequency, frequencyAtX, pointSpacing, frequencyAxis, isInPlot, levelAxis, parseNumber, unitName } from "../src/plot.ts";

// Builds a frame as the engine writes it.
function frame(header: object, levels: number[]): ArrayBuffer {
  const json = new TextEncoder().encode(JSON.stringify(header));
  const data = Math.ceil((4 + json.length) / 4) * 4;
  const bytes = new Uint8Array(data + levels.length * 4).fill(0x20, 4 + json.length, data);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, json.length, true);
  bytes.set(json, 4);
  levels.forEach((level, index) => view.setFloat32(data + index * 4, level, true));
  return bytes.buffer;
}

test("decodes a trace frame, padding included", () => {
  for (const subscription of ["sub-1", "sub-12", "sub-123", "sub-1234"]) {
    const header = { type: "trace", subscription, sequence: 3, points: 3, start_hz: 1e6, stop_hz: 2e6, unit: "dbm", flags: [] };
    const trace = decodeFrame(frame(header, [-10.5, -20, -30.25]));
    assert.deepEqual(trace.header, header);
    assert.deepEqual([...trace.levels], [-10.5, -20, -30.25]);
  }
});

test("refuses a frame shorter than its points", () => {
  const bytes = frame({ type: "trace", points: 4 }, [1, 2, 3]);
  assert.throws(() => decodeFrame(bytes), /no trace of 4 points/);
});

test("formats frequencies in their unit", () => {
  assert.equal(formatFrequency(433.92e6), "433.92 MHz");
  assert.equal(formatFrequency(10.7e3), "10.7 kHz");
  assert.equal(formatFrequency(6e9), "6 GHz");
  assert.equal(formatFrequency(500), "500 Hz");
  assert.equal(formatFrequency(0), "0 Hz");
  assert.equal(formatFrequency(89.3652561e6, 111358), "89.4 MHz");
  assert.equal(formatFrequency(-1.78173719e6, 9990), "-1.782 MHz");
  assert.equal(pointSpacing({ start_hz: 0, stop_hz: 1000, points: 11 }), 100);
  assert.equal(pointSpacing({ start_hz: 0, stop_hz: 1000, points: 1 }), 0);
});

test("puts the frequency axis ticks at 1, 2 or 5 times a power of ten", () => {
  const labels = (start: number, stop: number, target?: number) => frequencyAxis(start, stop, target).ticks.map((tick) => tick.label);
  assert.deepEqual(labels(75e6, 125e6), ["75", "80", "85", "90", "95", "100", "105", "110", "115", "120", "125"]);
  assert.equal(frequencyAxis(75e6, 125e6).unit, "MHz");
  assert.deepEqual(labels(70e6, 6e9), ["1", "2", "3", "4", "5", "6"]);
  assert.equal(frequencyAxis(70e6, 6e9).unit, "GHz");
  assert.deepEqual(labels(80e6, 110e6), ["80", "85", "90", "95", "100", "105", "110"]);
  assert.deepEqual(labels(163e6, 1.3e9).slice(0, 3), ["0.2", "0.4", "0.6"]);
  assert.deepEqual(labels(100e3, 102.5e3).slice(0, 3), ["100.0", "100.5", "101.0"]);
  assert.deepEqual(labels(995e6, 1.005e9, 5), ["0.996", "0.998", "1.000", "1.002", "1.004"]);
  assert.deepEqual(labels(0, 10e6, 5), ["0", "2", "4", "6", "8", "10"]);
  assert.deepEqual(frequencyAxis(5, 5).ticks, []);
  for (const [start, stop] of [[0.1e6, 6.123e9], [433.1e6, 434.7e6], [10, 999]]) {
    for (const tick of frequencyAxis(start as number, stop as number).ticks) {
      assert.ok(tick.hz >= (start as number) && tick.hz <= (stop as number));
    }
  }
});

test("decodes the negative peaks that follow the levels", () => {
  const header = { type: "trace", subscription: "s", sequence: 1, points: 2, start_hz: 0, stop_hz: 1, unit: "dbfs", flags: [], negative_levels: true };
  const trace = decodeFrame(frame(header, [-10, -20, -30, -40]));
  assert.deepEqual([...trace.levels], [-10, -20]);
  assert.deepEqual([...(trace.negativeLevels ?? [])], [-30, -40]);
  assert.equal(decodeFrame(frame({ ...header, negative_levels: undefined }, [-10, -20, -30, -40])).negativeLevels, undefined);
});

test("the frequency axis is the applied span when the trace lies within it", () => {
  const fft = { start_hz: 95e6, stop_hz: 105e6 - 1e4, applied: { center_hz: 100e6, span_hz: 10e6 } };
  assert.deepEqual(axisRange(fft), { startHz: 95e6, stopHz: 105e6 });
  assert.deepEqual(axisRange({ start_hz: 1e6, stop_hz: 2e6, applied: { center_hz: 1e6, span_hz: 1e6 } }), { startHz: 1e6, stopHz: 2e6 });
  assert.deepEqual(axisRange({ start_hz: 1e6, stop_hz: 2e6 }), { startHz: 1e6, stopHz: 2e6 });
});

test("labels the level axis from the reference level down", () => {
  assert.deepEqual(levelAxis(0, 10), ["0", "-10", "-20", "-30", "-40", "-50", "-60", "-70", "-80", "-90", "-100"]);
  assert.equal(levelAxis(-20, 2.5)[1], "-22.5");
  assert.equal(unitName("dbm"), "dBm");
  assert.equal(unitName("dbuv"), "dBµV");
});

test("reads numbers with the command line's suffixes", () => {
  assert.equal(parseNumber("433.92M"), 433.92e6);
  assert.equal(parseNumber(" 10 k "), 10e3);
  assert.equal(parseNumber("1e9"), 1e9);
  assert.equal(parseNumber("2G"), 2e9);
  assert.ok(Number.isNaN(parseNumber("1x")));
  assert.ok(Number.isNaN(parseNumber("")));
});

test("names a new marker with the first free number", () => {
  assert.equal(nextName([]), "M1");
  assert.equal(nextName([{ name: "M1", type: "peak" }, { name: "M3", type: "peak" }]), "M2");
});

test("adds markers of each type, and none that needs one that is not there", () => {
  const peak = addMarker([], "peak");
  assert.deepEqual(peak, [{ name: "M1", type: "peak" }]);
  assert.deepEqual(addMarker(peak, "normal", 5e6).at(-1), { name: "M2", type: "normal", frequency_hz: 5e6 });
  assert.deepEqual(addMarker(peak, "delta", 6e6).at(-1), { name: "M2", type: "delta", frequency_hz: 6e6, reference: "M1" });
  assert.deepEqual(addMarker(peak, "delta", 6e6, "M1").at(-1)?.reference, "M1");
  assert.deepEqual(addMarker(peak, "next_peak").at(-1), { name: "M2", type: "next_peak", after: "M1" });
  assert.deepEqual(addMarker(peak, "noise", 7e6).at(-1), { name: "M2", type: "noise", frequency_hz: 7e6 });
  assert.equal(addMarker([], "next_peak").length, 0);
  assert.equal(addMarker([], "delta", 1e6).length, 0);
  assert.equal(addMarker(peak, "normal").length, 1);
});

test("removing a marker removes those that depend on it", () => {
  let list = addMarker([], "peak");
  list = addMarker(list, "delta", 1e6); // M2 refers to M1
  list = addMarker(list, "next_peak"); // M3 follows M2
  list = addMarker(list, "normal", 2e6); // M4 stands alone
  assert.deepEqual(removeMarker(list, "M2").map((marker) => marker.name), ["M1", "M4"]);
  assert.deepEqual(removeMarker(list, "M1").map((marker) => marker.name), ["M4"]);
  assert.deepEqual(removeMarker(list, "M4").map((marker) => marker.name), ["M1", "M2", "M3"]);
  assert.equal(removeMarker(list, "M9").length, 4);
});

test("describes markers by their values, and those without one by dashes", () => {
  const specs = addMarker(addMarker(addMarker([], "peak"), "delta", 101e6), "noise", 90e6);
  const rows = describeMarkers(
    specs,
    [
      { name: "M1", frequency_hz: 100e6, level: -47.3 },
      { name: "M2", frequency_hz: 101e6, level: -60, delta_hz: 1e6, delta_db: -12.7 },
    ],
    "dbm",
  );
  assert.equal(rows[0]?.label, "M1  100 MHz  -47.30 dBm");
  assert.equal(rows[0]?.frequency_hz, 100e6);
  assert.equal(rows[1]?.delta, "Δ +1 MHz, -12.70 dB");
  assert.equal(rows[1]?.label, "M2  Δ +1 MHz, -12.70 dB  -60.00 dBm");
  assert.equal(rows[2]?.level_text, "–");
  assert.equal(rows[2]?.frequency_hz, undefined);
  const noise = describeMarkers([{ name: "N", type: "noise", frequency_hz: 1e6 }], [{ name: "N", frequency_hz: 1e6, level: -112.346 }], "dbm");
  assert.equal(noise[0]?.level_text, "-112.35 dBm/Hz");
  assert.deepEqual(describePeak({ frequency_hz: 98.5e6, level: -40 }, "dbuv"), { frequency: "98.5 MHz", level: "-40.00 dBµV" });
});

test("maps a position on the canvas to a frequency inside the plot only", () => {
  // the plot spans x = 56 to width - 28
  assert.equal(frequencyAtX(56, 584, 100e6, 200e6), 100e6);
  assert.equal(frequencyAtX(556, 584, 100e6, 200e6), 200e6);
  assert.equal(frequencyAtX(306, 584, 100e6, 200e6), 150e6);
  assert.equal(frequencyAtX(40, 584, 100e6, 200e6), undefined);
  assert.equal(frequencyAtX(570, 584, 100e6, 200e6), undefined);
  assert.ok(isInPlot(100, 100, 600, 400));
  assert.ok(!isInPlot(10, 100, 600, 400));
  assert.ok(!isInPlot(100, 390, 600, 400));
});

const gain: SettingDescriptor = {
  name: "soapy.gain_db",
  label: "Gain",
  help: "",
  unit: "dB",
  type: "number",
  range: { min: -12, max: 61 },
  read_only: false,
  output: false,
};
const { range: _range, ...unranged } = gain;
const window: SettingDescriptor = { ...unranged, name: "sim.window", label: "Window", unit: "", type: "choice", choices: ["hann", "flat_top"] };

test("the RF ON indicator names every instrument whose output is on", () => {
  const states = new Map([
    ["librevna-1", { frequency_hz: 433.92e6, level_dbm: -40, output_on: true }],
    ["sim-1", { output_on: false }],
  ]);
  assert.equal(describeOutputs(states), "librevna-1 433.92 MHz -40.0 dBm");
  assert.equal(describeOutputs(new Map([["sim-1", { output_on: false }]])), "");
});

test("only the controller changes a setting that is not read-only, outputs included", () => {
  assert.equal(isEditable(gain, true), true);
  assert.equal(isEditable(gain, false), false);
  assert.equal(isEditable({ ...gain, read_only: true }, true), false);
  assert.equal(isEditable({ ...gain, output: true }, true), true);
});

test("writes a value with its unit and its kind", () => {
  assert.equal(formatValue(gain, 30), "30 dB");
  assert.equal(formatValue(gain, undefined), "–");
  assert.equal(formatValue({ ...gain, unit: "Hz" }, 433.92e6), "433.92 MHz");
  assert.equal(formatValue({ ...gain, unit: "" }, 7), "7");
  assert.equal(formatValue(window, "hann"), "hann");
  assert.equal(formatValue({ ...gain, type: "bool" }, true), "on");
  assert.equal(formatValue({ ...gain, type: "bool" }, false), "off");
});

test("describes the allowed values", () => {
  assert.equal(describeAllowed(gain), "-12 dB to 61 dB");
  assert.equal(describeAllowed(window), "one of hann, flat_top");
  assert.equal(describeAllowed(unranged), "");
});

test("parses typed numbers and refuses what the descriptor forbids", () => {
  assert.equal(parseSetting(gain, "50"), 50);
  assert.equal(parseSetting(gain, " -3.5 "), -3.5);
  assert.match((parseSetting(gain, "loud") as Error).message, /is no number/);
  assert.match((parseSetting(gain, "62") as Error).message, /must be -12 dB to 61 dB/);
  const count = { ...gain, type: "integer" as const, unit: "", range: { min: 1, max: 64 } };
  assert.equal(parseSetting(count, "8"), 8);
  assert.match((parseSetting(count, "2.5") as Error).message, /whole number/);
  assert.equal(parseSetting({ ...unranged, type: "integer" }, "1k"), 1000);
});

test("names measurements, limit lines and references with the first free number", () => {
  assert.equal(nextLabel("C", []), "C1");
  assert.equal(nextLabel("R", ["R1", "R3"]), "R2");
});

test("reads limit points as people type them", () => {
  assert.deepEqual(parseLimitPoints("88M -60, 108M -40.5"), [
    { frequency_hz: 88e6, level: -60 },
    { frequency_hz: 108e6, level: -40.5 },
  ]);
  assert.deepEqual(parseLimitPoints("1G 0; 2G 0;"), [
    { frequency_hz: 1e9, level: 0 },
    { frequency_hz: 2e9, level: 0 },
  ]);
  for (const text of ["", "88M -60", "88M, 108M -60", "88M -60 1, 108M -60", "x 0, 1G 0"]) {
    assert.ok(parseLimitPoints(text) instanceof Error, text);
  }
});

test("writes measurement values with the trace's unit", () => {
  const power = { name: "C1", type: "channel_power", center_hz: 89.4e6, bandwidth_hz: 200e3 } as const;
  assert.equal(describeMeasurement(power, { name: "C1", power: -40.123, density: -93.1, near_noise_floor: true }, "dbm"), "-40.12 dBm · -93.10 dBm/Hz · near the noise floor");
  assert.equal(describeMeasurement(power, { name: "C1", error: "the band leaves the trace's span" }, "dbm"), "the band leaves the trace's span");
  assert.equal(describeMeasurement(power, undefined, "dbfs"), "– · –");
  const obw = { name: "O1", type: "obw", x_db: 26 } as const;
  assert.equal(describeMeasurement(obw, { name: "O1", bandwidth_hz: 180e3, x_db_bandwidth_hz: 150e3 }, "dbm"), "99 %: 180 kHz · 26 dB: 150 kHz");
  const snr = { name: "S1", type: "snr", noise_hz: 90e6 } as const;
  assert.equal(describeMeasurement(snr, { name: "S1", snr_db: 30, signal: -40, noise: -70 }, "dbfs"), "30.00 dB (-40.00 dBFS over -70.00 dBFS)");
});

test("shades the bands of each measurement", () => {
  assert.deepEqual(measurementBands({ name: "C1", type: "channel_power", center_hz: 100, bandwidth_hz: 20 }, undefined), [{ startHz: 90, stopHz: 110, label: "C1" }]);
  assert.deepEqual(measurementBands({ name: "O1", type: "obw" }, { name: "O1", start_hz: 5, stop_hz: 7 }), [{ startHz: 5, stopHz: 7, label: "O1" }]);
  assert.deepEqual(measurementBands({ name: "O1", type: "obw" }, undefined), []);
  assert.deepEqual(measurementBands({ name: "S1", type: "snr", noise_hz: 200 }, { name: "S1", signal_hz: 100 }, 10), [
    { startHz: 95, stopHz: 105, label: "S1 signal" },
    { startHz: 195, stopHz: 205, label: "S1 noise" },
  ]);
});

test("writes a limit test as pass or fail with the margin", () => {
  assert.equal(describeLimit({ name: "L1", pass: true, margin_db: 3.5, margin_hz: 90e6, failed_points: 0, failures: [] }), "PASS · margin 3.50 dB at 90 MHz");
  assert.equal(describeLimit({ name: "L1", pass: false, margin_db: -2, margin_hz: 1e6, failed_points: 4, failures: [] }), "FAIL (4 points) · margin -2.00 dB at 1 MHz");
  assert.equal(describeLimit({ name: "L1", pass: true, failed_points: 0, failures: [] }), "PASS · no point tested");
});
