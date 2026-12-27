import type { DeviceSession } from "./session.svelte";
import type { DecodedFrame } from "./protocol";

/**
 * Hands a view the newest frame of a stream at most once per animation frame: frames that arrive between two draws are
 * dropped, so a stream faster than the display costs the main thread no more than the display's rate.
 *
 * @param session the device session
 * @param stream the stream id
 * @param draw called with the newest frame
 * @param whole leaves out the running sweeps
 *
 * @return the function that stops it
 */
export function latestFrames(session: DeviceSession, stream: string, draw: (frame: DecodedFrame) => void, whole = false): () => void {
  let pending: DecodedFrame | null = null;
  let scheduled = 0;
  const off = session.onFrame(stream, (frame) => {
    if (whole && frame.header.swept !== undefined) {
      return;
    }
    pending = frame; // a faster stream replaces the frame before the next animation frame draws it
    if (scheduled === 0) {
      scheduled = requestAnimationFrame(() => {
        scheduled = 0;
        const next = pending;
        pending = null;
        if (next !== null) {
          draw(next);
        }
      });
    }
  });
  return () => {
    off();
    if (scheduled !== 0) {
      cancelAnimationFrame(scheduled);
      scheduled = 0;
    }
    pending = null;
  };
}
