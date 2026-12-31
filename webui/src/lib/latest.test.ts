import { afterEach, expect, it, vi } from "vitest";
import { latestFrames } from "./latest";
import type { DecodedFrame } from "./protocol";
import type { DeviceSession } from "./session.svelte";

afterEach(() => vi.unstubAllGlobals());

it("only the newest frame is drawn, and none after the stop", () => {
  let next: (() => void) | null = null;
  vi.stubGlobal("requestAnimationFrame", (run: () => void) => ((next = run), 1));
  vi.stubGlobal("cancelAnimationFrame", () => (next = null));
  let send = (_: DecodedFrame): void => {};
  const session = { onFrame: (_: string, listener: typeof send) => ((send = listener), () => {}) } as unknown as DeviceSession;
  const frame = (seq: number) => ({ header: { seq } }) as unknown as DecodedFrame;
  const drawn: DecodedFrame[] = [];
  const stop = latestFrames(session, "s", (one) => drawn.push(one));
  const animate = () => (next as (() => void) | null)?.();
  send(frame(1));
  send(frame(2));
  animate();
  expect(drawn).toEqual([frame(2)]);
  send(frame(3));
  stop();
  animate();
  expect(drawn).toHaveLength(1);
});
