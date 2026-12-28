import { measureOfFrame, type MarkerSetting } from "./measure";
import { levelsOfChannel } from "./menu";
import { axisValues } from "./plot";
import type { DecodedFrame } from "./protocol";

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
