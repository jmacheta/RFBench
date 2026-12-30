import { measureOfFrame, type MarkerSetting } from "./measure";
import { axisValues, levelsOfChannel } from "./plot";
import { isStale } from "./plot";
import type { DecodedFrame } from "./protocol";
import { writableParameter } from "./rendered";
import type { DeviceSession } from "./session.svelte";

const above_noise = 15; // dB over the median; the highest point of plain noise stands about 10 dB over it

export function findsSignal(marker: MarkerSetting): boolean {
  return ["peak", "next_peak", "peak_left", "peak_right"].includes(marker.kind) && marker.track !== false && marker.memory === undefined;
}

/** The marker's frequency; null while it is within 1 % of the span from the middle or reads noise only. */
export function trackedCentre(frame: DecodedFrame, marker: string): number | null {
  const readout = measureOfFrame(frame)?.markers.find((candidate) => candidate.id === marker);
  const channel = frame.channels.find((candidate) => candidate.id === readout?.channel);
  if (frame.header.x.unit !== "Hz" || channel === undefined || readout?.found !== true || readout.x === undefined) {
    return null;
  }
  const at = readout.x;
  const xs = axisValues(frame.header.x);
  const [start, stop] = [xs[0], xs[xs.length - 1]];
  if (Math.abs(at - (start + stop) / 2) <= Math.max((stop - start) / 100, xs[1] - xs[0])) {
    return null;
  }
  const levels = Float64Array.from(levelsOfChannel(channel));
  const finite = levels.filter(Number.isFinite).sort();
  const median = finite[Math.floor(finite.length / 2)];
  return levels[xs.findIndex((x) => x >= at)] >= median + above_noise ? at : null;
}

/** Writes the centre so that it follows the stream's active marker; returns what ends it. A refused write ends in `onRefusal`. */
export function trackSignal(session: DeviceSession, stream: string, active: () => string, onRefusal: (reason: unknown) => void): () => void {
  let ended = false;
  let busy = false;
  let asked: number | null = null;
  let from: number | null = null; // the centre the last answer left, which may stand at the device's limit
  const off = session.onFrame(stream, (frame) => {
    const parameter = writableParameter(session.schema, "spectrum.center", session.values);
    if (busy || parameter === undefined || frame.header.swept !== undefined || isStale(frame.header.settings_sequence, session.lastWriteSequence)) {
      return;
    }
    const centre = trackedCentre(frame, active());
    const held = session.values[parameter.id];
    if (centre === null || (centre === asked && held === from)) {
      return;
    }
    asked = centre;
    busy = true;
    session
      .write(parameter.id, centre)
      .then(
        () => (from = session.values[parameter.id] as number),
        (reason) => {
          if (!ended) {
            onRefusal(reason);
          }
        },
      )
      .finally(() => (busy = false));
  });
  return () => {
    ended = true;
    off();
  };
}
