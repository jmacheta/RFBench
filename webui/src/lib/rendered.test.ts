import { describe, expect, it } from "vitest";
import type { SchemaJson, SchemaParameter } from "./panel";
import { inForce, recordedText, writableParameter } from "./rendered";

const parameter = (id: string, on?: string, values: string[] = []): SchemaParameter =>
  ({ id, label: id, type: "choice", ...(on === undefined ? {} : { applies_when: { id: on, values } }) }) as SchemaParameter;

describe("a parameter that applies only with some value of another", () => {
  const all = [parameter("mode"), parameter("source", "mode", ["normal"]), parameter("level", "source", ["video"])];
  const level = all[2];

  it("is in force for the named values only", () => {
    expect(inForce(all[1], { mode: "normal" }, all)).toBe(true);
    expect(inForce(all[1], { mode: "auto" }, all)).toBe(false);
    expect(inForce(all[1], {}, all)).toBe(true); // the named value is not read yet
  });

  it("is out of force when the named parameter is", () => {
    expect(inForce(level, { mode: "normal", source: "video" }, all)).toBe(true);
    expect(inForce(level, { mode: "auto", source: "video" }, all)).toBe(false);
  });

  it("compares a boolean by its word and survives a cycle of conditions", () => {
    const cycle = [parameter("a", "b", ["true"]), parameter("b", "a", ["true"])];
    expect(inForce(cycle[0], { a: true, b: true }, cycle)).toBe(true);
    expect(inForce(cycle[0], { a: true, b: false }, cycle)).toBe(false);
  });
});

describe("what a recording would hold", () => {
  const schema = (channels: string[]) =>
    ({ parameters: [{ id: "fs", label: "Rate", type: "real", tag: "iq.sample_rate" }], streams: [{ id: "iq", kind: "iq", channels }] }) as unknown as SchemaJson;

  it("says the channels, the rate of each and the bytes of a second", () => {
    expect(recordedText(schema(["rx[1]", "rx[2]"]), { fs: 10e6 })).toBe("2 channels, 2 x 10 MS/s, 160 MB/s");
    expect(recordedText(schema(["rx[1]"]), { fs: 10e6 })).toBe("1 channel, 10 MS/s, 80 MB/s");
    expect(recordedText(schema(["rx[1]", "rx[2]"]), {})).toBe("2 channels");
  });
});

it("finds a tag's parameter while a write of it does something", () => {
  const schema = {
    parameters: [
      { id: "type" },
      { id: "centre", tag: "spectrum.center", applies_when: { id: "type", values: ["window"] } },
      { id: "ref", tag: "spectrum.ref_level", access: "read" },
    ],
  } as SchemaJson;
  expect(writableParameter(schema, "spectrum.center", { type: "window" })?.id).toBe("centre");
  expect(writableParameter(schema, "spectrum.center", { type: "segments" })).toBeUndefined();
  expect(writableParameter(schema, "spectrum.ref_level", {})).toBeUndefined();
  expect(writableParameter(schema, "spectrum.detector", {})).toBeUndefined();
});
