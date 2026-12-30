import { describe, expect, it } from "vitest";
import type { MeasureHeader, TraceSetting } from "./measure";
import type { SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";
import { baseNumber, drawnMemories, drawnTraces, effectiveTraces, freeNumber, liveTraces, markerTraceNo, mathLabel, nameOf, offTraceSwitches, setMarkerTrace, traceName, apertureIn, traceSummary, unmeasured } from "./traces";

const plain = (id: number, source: string, more: Partial<TraceSetting> = {}): TraceSetting => ({ id, source, mode: "clear_write", count: 10, ...more });
const spectrum = ["trace[1]", "trace[2]"];
const average = plain(5, "s11", { mode: "average", count: 16 });

describe("a trace's number and name", () => {
  it("stays with the channel when others come and go", () => {
    expect(baseNumber("trace[3]", ["trace[3]"])).toBe(3);
    expect(baseNumber("s22", ["s22"])).toBe(4);
    expect(baseNumber("rx[2]", ["rx[1]", "rx[2]"])).toBe(2);
  });
  it("is the S-parameter, with what a derived one makes of it", () => {
    expect(traceName(plain(1, "s11"), ["s11"])).toBe("S11");
    expect(traceName(average, ["s11"])).toBe("S11 avg 16");
    expect(traceName(plain(6, "s11"), ["s11"])).toBe("S11 T6");
    expect(traceName(plain(3, "trace[1]", { mode: "average" }), spectrum)).toBe("T3");
    expect(nameOf(7, [average], ["s11"])).toBe("T7");
  });
});

describe("the traces in force", () => {
  it("are one of every channel and the derived ones", () => {
    const kept = [average, plain(2, "s21", { mode: "max_hold" }), plain(6, "s22")];
    expect(effectiveTraces(kept, ["s11", "s21"])).toEqual([plain(1, "s11"), plain(2, "s21", { mode: "max_hold" }), average]);
  });
  it("leave the numbers of channels that are off alone", () => {
    expect(freeNumber([plain(1, "s11")], ["s11"], [])).toBe(5);
    expect(freeNumber([plain(1, "trace[1]")], ["trace[1]"], [2, 3])).toBe(4);
    const full = Array.from({ length: 12 }, (_, at) => plain(at + 1, "trace[1]"));
    expect(freeNumber(full, ["trace[1]"], [])).toBeNull();
  });
});

describe("the drawn lines", () => {
  const entry = (id: number, source: string, math_reason?: string) => ({ id, source, mode: "clear_write" as const, average_count: 10, count: 1, sweeps: 1, ...(math_reason === undefined ? {} : { math_reason }) });
  const frame = (ids: string[], traces: MeasureHeader["traces"] | null): DecodedFrame =>
    ({ header: { x: { start: 0, stop: 1, count: 2, unit: "Hz" }, ...(traces === null ? {} : { measure: { traces, markers: [] } }) }, channels: ids.map((id) => ({ id, unit: "dBm", complex: false, values: new Float32Array(2) })) }) as unknown as DecodedFrame;

  it("are the processed traces, then the channels passed on", () => {
    const header = { traces: [entry(5, "s11")], markers: [] } as MeasureHeader;
    expect(liveTraces(["s11", "s11", "s21"], header, ["s11", "s21"])).toEqual([
      { id: 1, source: "s11", index: 1 },
      { id: 2, source: "s21", index: 2 },
      { id: 5, source: "s11", index: 0 },
    ]);
    expect(drawnTraces(frame(["s11", "s21"], null), [], [1], ["s11", "s21"])).toEqual([{ id: 2, source: "s21", index: 1, name: "S21" }]);
  });
  it("have the memories that fit the axis and the unit", () => {
    const file = frame(["trace[1]"], null);
    const drawn = (math: string, reason?: string) => drawnMemories([{ trace: 1, slot: 1, name: "", frame: file, shown: true }, { trace: 1, slot: 2, name: "Through", frame: file, shown: true }], frame(["trace[1]"], [entry(1, "trace[1]", reason)]), [plain(1, "trace[1]", { math })], spectrum).map((memory) => memory.name);
    expect(drawn("")).toEqual(["T1 mem 1", "Through"]);
    expect(drawn("-T1M1")).toEqual([]);
    expect(drawn("-T1M1", "the axes differ")).toEqual(["T1 mem 1", "Through"]);
    expect(drawnMemories([{ trace: 1, slot: 1, name: "", frame: file, shown: false }], frame(["trace[1]"], null), [plain(1, "trace[1]")], spectrum)).toEqual([]);
  });
});

it("puts a marker on a trace or its memory", () => {
  const markers = [{ id: "M1", kind: "peak" as const, channel: "s21" }, { id: "M2", kind: "peak" as const }];
  expect(markers.map((marker) => markerTraceNo(marker, ["s11", "s21"]))).toEqual([2, 1]);
  const moved = setMarkerTrace(markers, "M1", 5, 3);
  expect(moved).toEqual([{ id: "M1", kind: "peak", channel: undefined, trace_no: 5, memory: 3 }, markers[1]]);
  expect(setMarkerTrace(moved, "M1", 1, 0)[0].memory).toBeUndefined();
});

it("offers the switch of a device trace that is off, and none where a channel is no trace", () => {
  const schema = { parameters: ["trace[1].enabled", "trace[12].enabled", "trace[2].enabled.x", "xTrace[3].enabled"].map((id) => ({ id })) } as SchemaJson;
  expect(offTraceSwitches(schema, ["trace[1]"]).map((entry) => entry.id)).toEqual(["trace[12].enabled"]);
  expect(offTraceSwitches(schema, ["s11"])).toEqual([]);
  expect(offTraceSwitches(null, ["trace[1]"])).toEqual([]);
});

describe("an S-parameter that is not measured", () => {
  const schema = (access?: string) =>
    ({ parameters: [{ id: "set", tag: "vna.parameters", access, choices: [["r", "s11"], ["fwd", "s11,s21"], ["all", "s11,s21,s12,s22"]].map(([id, tag_value]) => ({ id, label: id, tag_value })) }] }) as SchemaJson;
  it("is measured by the smallest set that keeps the others", () => {
    expect(unmeasured(schema(), ["s11"]).map(({ channel, value }) => [channel, value])).toEqual([["s21", "fwd"], ["s12", "all"], ["s22", "all"]]);
    expect(unmeasured(schema(), ["s11", "s21", "s12", "s22"])).toEqual([]);
    expect(unmeasured(schema("read"), ["s11"])).toEqual([]);
    expect(unmeasured(schema(), ["trace[1]"])).toEqual([]);
  });
});

describe("a trace's summary", () => {
  const schema = {
    parameters: [
      { id: "detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "pos", label: "Positive peak" }] },
      { id: "trace[1].mode", tag: "spectrum.trace_mode", type: "choice", choices: [{ id: "average", label: "Average", tag_value: "average" }, { id: "rms", label: "Avg", tag_value: "average" }] },
      { id: "trace[1].average_count", tag: "spectrum.average_count", type: "integer" },
    ],
  } as SchemaJson;
  it("says the device's settings by their labels, then the server's", () => {
    const values = { detector: "pos", "trace[1].mode": "average", "trace[1].average_count": 5 };
    expect(traceSummary(plain(1, "trace[1]"), [], spectrum, schema, values)).toBe("Average 5, Positive peak");
    expect(traceSummary(plain(3, "trace[1]", { mode: "average", count: 20 }), [], spectrum, schema, values)).toBe("Average 20");
    expect(traceSummary(average, [], ["s11"], null, {})).toBe("");
    expect(traceSummary(plain(1, "s11", { math: "/T1M1", offset: -3, smoothing: 2 }), [plain(1, "s11")], ["s11"], null, {})).toBe("Clear/write, ÷ S11 mem 1, −3 dB, smoothed 2 %");
    expect(traceSummary(plain(1, "trace[1]"), [], spectrum, schema, { ...values, "trace[1].mode": "rms" })).toBe("Avg 5, Positive peak");
  });
  it("names the other side of a math", () => {
    const memories = [{ trace: 2, slot: 3, name: "Filter", frame: {} as DecodedFrame, shown: true }];
    const label = (math: string) => mathLabel(math, [], ["trace[1]", "trace[2]"], memories);
    expect(["", "-T2", "+T2M1", "*T2M3", "/T12", "MEM", "T2", "-T2M"].map(label)).toEqual(["", "− T2", "+ T2 mem 1", "× Filter", "÷ T12", "", "", ""]);
  });
});

describe("the delay aperture's unit", () => {
  it("keeps the width when the unit is switched", () => {
    expect(apertureIn("hz", 2, 1e6, 0)).toBe(4e6); // 2 points either side of 1 MHz
    expect(apertureIn("pts", 4e6, 1e6, 0)).toBe(2);
    expect(apertureIn("pts", 2.5, 1e6, 0)).toBe(1); // a point at least
    expect(apertureIn("hz", 2, 0, 5e8)).toBe(5e6); // without a frame 1 % of the span
    expect(apertureIn("pts", 1e6, 0, 5e8)).toBe(2);
  });
});
