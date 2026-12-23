import { afterEach, describe, expect, it, vi } from "vitest";
import { tilePngBlob } from "./screenshot";

/** A canvas of the tile, under its waterfall's label when it has one. */
function canvas(label: string | null) {
  const block = label === null ? null : { querySelector: () => ({ textContent: label }) };
  return { width: 100, height: 50, clientWidth: 100, clientHeight: 50, closest: () => block };
}

afterEach(() => vi.unstubAllGlobals());

describe("tilePngBlob", () => {
  it("writes each channel's name above its waterfall", async () => {
    const drawn: [string, number][] = [];
    const context = {
      fillRect: () => undefined,
      measureText: () => ({ width: 1 }),
      fillText: (text: string, _x: number, y: number) => drawn.push([text, y]),
      drawImage: (_image: unknown, _x: number, y: number) => drawn.push(["canvas", y]),
    };
    const out = { width: 0, height: 0, getContext: () => context, toBlob: (done: (blob: Blob | null) => void) => done(null) };
    vi.stubGlobal("window", { devicePixelRatio: 1 });
    vi.stubGlobal("document", { createElement: () => out, documentElement: {} });
    vi.stubGlobal("getComputedStyle", () => ({ getPropertyValue: () => "" }));
    const canvases = [canvas("rx1"), canvas("rx2")];
    const tile = { querySelector: () => null, querySelectorAll: (selector: string) => (selector === "canvas" ? canvases : []) };
    await tilePngBlob(tile as unknown as HTMLElement, { device: "d", stream: "s", time: "t" });
    expect(drawn.map(([text]) => text)).toEqual(["d · s · t", "rx1", "canvas", "rx2", "canvas"]);
    const tops = drawn.slice(1).map(([, y]) => y);
    expect(tops).toEqual([...tops].sort((a, b) => a - b));
    expect(tops[1] - tops[0]).toBeGreaterThanOrEqual(15); // a text line's room
    expect(out.height).toBeGreaterThanOrEqual(tops[3] + 50);
  });
});
