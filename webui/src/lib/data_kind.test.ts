import { describe, expect, it } from "vitest";
import { dataKind } from "./data_kind";
import fixture from "./fixtures/methods.json";
import { unsuited } from "./measure";
import { measurementsFor, type MeasurementMethod } from "./measurement";
import type { SchemaJson } from "./panel";

const schema = { parameters: [{ id: "s.select", label: "S", type: "choice", tag: "vna.parameters", choices: [{ id: "full", tag_value: "s11,s21" }] }] } as unknown as SchemaJson;

const methods = fixture.methods as MeasurementMethod[];

describe("dataKind", () => {
  it("reads the kind from the stream and the x unit", () => {
    expect(dataKind(schema, { id: "a", channels: ["trace[1]"] }, "")).toBe("spectrum");
    expect(dataKind(schema, { id: "a", channels: ["trace[1]"] }, "s")).toBe("zero_span");
    expect(dataKind(schema, { id: "a", channels: ["s11", "s21"] }, "Hz")).toBe("sparam");
    expect(dataKind(schema, { id: "a", kind: "iq" }, "s")).toBe("iq");
    expect(dataKind(schema, undefined, "Hz")).toBe("none");
  });
});

describe("unsuited", () => {
  it("drops a measurement and a noise marker the data cannot answer", () => {
    const settings = { measurement: { id: "channel_power", fields: {} }, markers: [{ id: "M1", kind: "noise" as const, x: 1 }] };
    expect(unsuited(methods, settings, "spectrum")).toBeNull();
    expect(unsuited(methods, settings, "zero_span")).toEqual({ measurement: undefined });
    expect(unsuited(methods, settings, "sparam")).toEqual({ measurement: undefined, markers: [{ id: "M1", kind: "x", x: 1 }] });
    expect(unsuited([], settings, "zero_span")).toBeNull(); // before the list is there
    expect(measurementsFor(methods, "iq")).toEqual([]);
  });
});

describe("the kinds of the odd streams", () => {
  it("has none for a stream without channels and its own for S-parameters over time", () => {
    expect(dataKind(schema, { id: "a", channels: [] }, "Hz")).toBe("none");
    expect(dataKind(null, { id: "a" }, "Hz")).toBe("none");
    expect(dataKind(schema, { id: "a", channels: ["s11"] }, "s")).toBe("sparam_zero_span");
    expect(dataKind(schema, { id: "a", channels: ["s21"] }, "dBm")).toBe("sparam_power");
  });
});
