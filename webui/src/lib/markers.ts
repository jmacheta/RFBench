/** Editing and naming the markers. */

import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";
import type { MarkerKind, MarkerSetting, DetectorChange, AnswerMarker } from "./measure";

/** The one picked while it exists, otherwise the newest; "" when there is none. */
export function activeMarker(markers: MarkerSetting[], picked: string): string {
  return markers.some((marker) => marker.id === picked) ? picked : (markers.at(-1)?.id ?? "");
}

export function nextMarkerId(markers: MarkerSetting[]): string {
  let highest = 0;
  for (const marker of markers) {
    const number = Number.parseInt(marker.id.slice(1), 10);
    if (Number.isFinite(number)) {
      highest = Math.max(highest, number);
    }
  }
  return `M${highest + 1}`;
}

/** Placed from an earlier marker, which `of` names. */
export const isRelative = (kind: MarkerKind): boolean => kind === "next_peak" || kind === "peak_left" || kind === "peak_right" || kind === "ndb";

/** A relative kind needs a marker (the newest by default) and inherits its trace and channel, so both resolve on the same one. */
export function addMarker(markers: MarkerSetting[], kind: MarkerKind, value?: number, of = markers.at(-1)?.id): MarkerSetting[] {
  const id = nextMarkerId(markers);
  const source = markers.find((marker) => marker.id === of);
  const known = source !== undefined;
  const inherited: Pick<MarkerSetting, "channel" | "trace_no"> = {};
  if (source?.channel !== undefined) {
    inherited.channel = source.channel;
  }
  if (source?.trace_no !== undefined) {
    inherited.trace_no = source.trace_no;
  }
  switch (kind) {
    case "peak":
    case "min":
      return [...markers, { id, kind }];
    case "x":
    case "noise":
      return [...markers, { id, kind, x: value ?? 0 }];
    case "next_peak":
    case "peak_left":
    case "peak_right":
      return known ? [...markers, { id, kind, ...inherited, of }] : markers;
    case "ndb":
      return known ? [...markers, { id, kind, ...inherited, of, db: value ?? 3 }] : markers;
  }
}

/** Switched off, its search runs once more and it stays there. */
export function setTrack(markers: MarkerSetting[], id: string, track: boolean): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, track: track ? undefined : false } : marker));
}

/** Also the markers placed relative to it (and theirs), and the deltas to them. */
export function deleteMarker(markers: MarkerSetting[], id: string): MarkerSetting[] {
  const gone = new Set([id]);
  const kept: MarkerSetting[] = [];
  for (const marker of markers) {
    if (gone.has(marker.id) || (marker.of !== undefined && gone.has(marker.of))) {
      gone.add(marker.id);
      continue;
    }
    kept.push(marker);
  }
  return kept.map((marker) => (marker.reference !== undefined && gone.has(marker.reference) ? { ...marker, reference: undefined } : marker));
}

/** `reference` is an earlier marker's id, or "" for none. */
export function setReference(markers: MarkerSetting[], id: string, reference: string): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, reference: reference === "" ? undefined : reference } : marker));
}

/** Tagged `spectrum.detector` with the id `<id>.detector`, else the stream's `detector` for `trace[1]`. */
export function detectorParameter(schema: SchemaJson | null, channel: string): SchemaParameter | undefined {
  const parameters = schema?.parameters ?? [];
  const own = parameters.find((parameter) => parameter.tag === "spectrum.detector" && parameter.id === `${channel}.detector`);
  if (own !== undefined) {
    return own;
  }
  return channel === "trace[1]" ? parameters.find((parameter) => parameter.tag === "spectrum.detector") : undefined;
}

/** The RMS detector first; null when the detector is one already or the device offers none. */
export function noiseDetector(schema: SchemaJson | null, channel: string, values: Record<string, JsonValue>): DetectorChange | null {
  const parameter = detectorParameter(schema, channel);
  const suited = ["rms", "sample"].flatMap((name) => (parameter?.choices ?? []).filter((choice) => (choice.tag_value || choice.id) === name));
  if (parameter === undefined || parameter.access === "read" || suited.length === 0 || suited.some((choice) => choice.id === values[parameter.id])) {
    return null;
  }
  return { id: parameter.id, value: suited[0].id, label: suited[0].label || suited[0].id };
}

export const marker_kinds: MarkerKind[] = ["peak", "min", "next_peak", "peak_left", "peak_right", "x", "noise", "ndb"];

export function markerKindLabel(kind: MarkerKind): string {
  switch (kind) {
    case "x":
      return "Fixed";
    case "peak":
      return "Peak";
    case "min":
      return "Min";
    case "next_peak":
      return "Next peak";
    case "peak_left":
      return "Peak left";
    case "peak_right":
      return "Peak right";
    case "ndb":
      return "N dB down";
    case "noise":
      return "Noise";
  }
}

export function markerSummary(marker: MarkerSetting, place = ""): string {
  const parts = [markerKindLabel(marker.kind), ...(place === "" ? [] : [place])];
  if (marker.reference !== undefined && marker.reference !== "") {
    parts.push(`Δ ${marker.reference}`);
  }
  if (marker.enabled === false) {
    parts.push("off");
  }
  return parts.join(" · ");
}

/** The server's effective list after the chain rule. */
export function adoptMarkers(answer: AnswerMarker[] | undefined): MarkerSetting[] {
  return (answer ?? []).map((marker) => {
    const out: MarkerSetting = { id: marker.id, kind: marker.kind };
    if (marker.channel !== undefined) {
      out.channel = marker.channel;
    }
    if (marker.memory !== undefined) {
      out.memory = marker.memory;
    }
    if (marker.trace_no !== undefined) {
      out.trace_no = marker.trace_no;
    }
    if (marker.x !== undefined) {
      out.x = marker.x;
    }
    if (marker.of !== undefined) {
      out.of = marker.of;
    }
    if (marker.db !== undefined) {
      out.db = marker.db;
    }
    if (marker.reference !== undefined) {
      out.reference = marker.reference;
    }
    if (marker.track !== undefined) {
      out.track = marker.track;
    }
    if (marker.enabled !== undefined) {
      out.enabled = marker.enabled;
    }
    return out;
  });
}

/** A tracking marker becomes a fixed one there; without a marker a new one is added. */
export function placeMarker(markers: MarkerSetting[], activeId: string, x: number, channel?: string, traceNo?: number): MarkerSetting[] {
  const placed = channel === undefined ? {} : { channel };
  if (activeId === "") {
    const onTrace = traceNo === undefined ? {} : { trace_no: traceNo };
    return [...markers, { id: nextMarkerId(markers), kind: "x", ...placed, ...onTrace, x }];
  }
  return markers.map((marker) => {
    if (marker.id !== activeId) {
      return marker;
    }
    if (marker.kind === "x" || marker.kind === "noise") {
      return { ...marker, ...placed, x };
    }
    return { id: marker.id, kind: "x", ...placed, x, reference: marker.reference, trace_no: marker.trace_no, ...(marker.memory === undefined ? {} : { memory: marker.memory }) };
  });
}
