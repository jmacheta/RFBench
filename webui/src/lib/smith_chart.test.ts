import { describe, expect, it } from "vitest";
import { tracePath } from "./smith_chart";

describe("a trace on the Smith or polar plane", () => {
  it("breaks at a missing point instead of joining across it", () => {
    const calls: string[] = [];
    const ctx = { moveTo: (x: number, y: number) => calls.push(`M ${x} ${y}`), lineTo: (x: number, y: number) => calls.push(`L ${x} ${y}`) };
    tracePath(ctx, [NaN, NaN, 1, 0, 2, 0, NaN, 0, 3, 0, 4, 0], 0, 0, 1);
    expect(calls).toEqual(["M 1 0", "L 2 0", "M 3 0", "L 4 0"]);
  });
});
