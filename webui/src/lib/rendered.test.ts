import { describe, expect, it } from "vitest";
import type { SchemaParameter } from "./panel";
import { inForce } from "./rendered";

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
