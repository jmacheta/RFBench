import { magnitudeDb } from "./plot";
import { addMarker, deleteMarker, nextMarkerId, placeMarker, setReference } from "./markers";
import type { MarkerSetting } from "./measure";
import type { SchemaParameter } from "./panel";
import type { DecodedChannel } from "./protocol";

/** A disabled one carries the reason. */
export interface MenuItem {
  label: string;
  separator?: boolean; // a line above: the first entry of a group
  reason?: string;
  run: () => void;
}

/** x in the frame's x unit, levels in dB */
export interface Levels {
  xs: ArrayLike<number>;
  levels: ArrayLike<number>;
}

export interface Hit {
  id: string;
  x: number | null;          // the x the tile reads it at, in the frame's x unit
  level: number | null;      // the value the reference level takes; null where the reading is no level
  trace: Levels | null;      // what a peak search runs on
}

export interface MenuContext {
  x: number | null;          // the x under the pointer in the frame's x unit; null where the plot has none
  hit: Hit | null;           // the marker under the pointer
  markers: MarkerSetting[] | null; // null: the view draws no markers
  activeId: string;
  excursion: number;         // dB a peak rises above the lowest points beside it
  channel?: string;          // the channel a new or moved marker reads; the trace's when unset
  traceNo?: number;          // the trace a new marker sits on; trace 1 when unset
  xUnit: string;
  center?: SchemaParameter;  // the writable parameters the schema has
  start?: SchemaParameter;
  stop?: SchemaParameter;
  refLevel?: SchemaParameter;
  receiver?: SchemaParameter; // the frequency a receiver measures at between its scans
  addPeak?: (x: number) => void; // to the list a final measurement takes
  setMarkers: (markers: MarkerSetting[]) => void;
  write: (parameter: SchemaParameter, value: number) => void;
  resetZoom?: () => void;    // only while zoomed
  extra?: MenuItem[];        // a view's own entries, as a group of their own
}

/** A complex one's magnitude. */
export function levelsOfChannel(channel: DecodedChannel): ArrayLike<number> {
  if (channel.complex) {
    return magnitudeDb(channel.values);
  }
  const factor = channel.unit === "W" ? 10 : channel.unit === "V" ? 20 : 0;
  return factor === 0 ? channel.values : Float64Array.from(channel.values, (value) => factor * Math.log10(value));
}

/** On each side the level falls the excursion below it before it rises above it again or the trace ends. */
export function nextPeakX(trace: Levels, from: number, excursion: number, left: boolean): number | null {
  const { xs, levels } = trace;
  const falls = (index: number, step: number): boolean => {
    let points = 0;
    for (let other = index + step; other >= 0 && other < levels.length && Number.isFinite(levels[other]); other += step, ++points) {
      if (levels[other] <= levels[index] - excursion) {
        return true;
      }
      if (levels[other] > levels[index]) {
        return false;
      }
    }
    return points === 0;
  };
  const step = left ? -1 : 1;
  for (let count = 0, index = left ? levels.length - 1 : 0; count < levels.length; ++count, index += step) {
    const beside = left ? xs[index] < from : xs[index] > from;
    const level = levels[index];
    const top = (index === 0 || levels[index - 1] <= level) && (index === levels.length - 1 || levels[index + 1] <= level);
    if (beside && top && Number.isFinite(level) && falls(index, -1) && falls(index, 1)) {
      return xs[index];
    }
  }
  return null;
}

/** The server places it at the next free peak. */
export function deltaMarker(markers: MarkerSetting[], id: string): MarkerSetting[] {
  const source = markers.find((marker) => marker.id === id);
  const added: MarkerSetting = { id: nextMarkerId(markers), kind: "peak", reference: id };
  for (const key of ["channel", "trace_no", "memory"] as const) {
    if (source?.[key] !== undefined) {
      Object.assign(added, { [key]: source[key] });
    }
  }
  return [...markers, added];
}

/** An entry that does not apply is not listed. */
export function plotMenu(context: MenuContext): MenuItem[] {
  const { x, hit, markers, activeId, setMarkers } = context;
  const groups: MenuItem[][] = [];
  let group: MenuItem[] = [];
  const next = (): void => void groups.push((group = []));
  const add = (label: string, run: () => void): void => void group.push({ label, run });
  const write = (label: string, parameter: SchemaParameter | undefined, value: number | null, hertz = true): void => {
    if (parameter !== undefined && value !== null && (!hertz || context.xUnit === "Hz")) {
      add(label, () => context.write(parameter, value));
    }
  };
  const marker = hit === null ? undefined : markers?.find((candidate) => candidate.id === hit.id);
  if (markers !== null && hit !== null && marker !== undefined) {
    const id = hit.id;
    const patch = (change: Partial<MarkerSetting>): MarkerSetting[] =>
      markers.map((candidate) => (candidate.id === id ? { ...candidate, ...(context.channel === undefined ? {} : { channel: context.channel }), ...change } : candidate));
    next();
    write("Marker → center", context.center, hit.x);
    write("Marker → reference level", context.refLevel, hit.level, false);
    write("Marker → receiver frequency", context.receiver, hit.x);
    next();
    for (const [label, left] of [["Next peak left", true], ["Next peak right", false]] as const) {
      const to = hit.x === null || hit.trace === null ? null : nextPeakX(hit.trace, hit.x, context.excursion, left);
      if (to !== null) {
        add(label, () => setMarkers(placeMarker(markers, id, to, context.channel)));
      }
    }
    add("Set to peak", () => setMarkers(patch({ kind: "peak", track: true })));
    next();
    add("Delta marker from this one", () => setMarkers(deltaMarker(markers, id)));
    if (marker.reference !== undefined) {
      add("Clear delta", () => setMarkers(setReference(markers, id, "")));
    }
    next();
    add(`Remove ${id}`, () => setMarkers(deleteMarker(markers, id)));
  } else {
    if (markers !== null) {
      next();
      const placed = (): MarkerSetting[] => placeMarker(markers, "", x as number, context.channel, context.traceNo);
      if (x !== null) {
        add("Add marker here", () => setMarkers(placed()));
      }
      add("Add peak marker", () => {
        const list = addMarker(markers, "peak");
        const added = { ...list[list.length - 1], ...(context.channel === undefined ? {} : { channel: context.channel }), ...(context.traceNo === undefined ? {} : { trace_no: context.traceNo }) };
        setMarkers([...markers, added]);
      });
      if (x !== null && markers.some((candidate) => candidate.id === activeId)) {
        add(`Delta marker here from ${activeId}`, () => {
          const list = placed();
          setMarkers(setReference(list, list[list.length - 1].id, activeId));
        });
      }
    }
    next();
    write("Center here", context.center, x);
    write("Set start here", context.start, x);
    write("Set stop here", context.stop, x);
    write("Tune receiver here", context.receiver, x);
    if (context.addPeak !== undefined && x !== null && context.xUnit === "Hz") {
      add("Add to peak list", () => context.addPeak!(x));
    }
    next();
    if (markers !== null && markers.length > 0) {
      add("Remove all markers", () => setMarkers([]));
    }
    if (context.resetZoom !== undefined) {
      add("Reset zoom", context.resetZoom);
    }
    groups.push(context.extra ?? []);
  }
  return groups.filter((entries) => entries.length > 0).flatMap((entries, at) => entries.map((entry, index) => (at > 0 && index === 0 ? { ...entry, separator: true } : entry)));
}
