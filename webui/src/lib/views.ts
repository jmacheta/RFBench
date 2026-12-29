/** Decided from the stream's shape and the schema's tags, never from a device name. */

import type { Offer } from "./layout";
import type { SchemaJson, SchemaStream } from "./panel";
import { isImage } from "./spectral2d";
import { isSParameterStream } from "./vna";

/** The id is kept in layout files. */
export interface ViewDef {
  id: string;
  label: string;
  accepts: (schema: SchemaJson, stream: SchemaStream) => boolean;
}

const suffix = ".run";

/** The stream a result stream belongs to; `id` itself for any other. */
export function baseStream(schema: SchemaJson | null, id: string): string {
  const base = id.slice(0, -suffix.length);
  return id.endsWith(suffix) && (schema?.streams ?? []).some((stream) => stream.id === base) ? base : id;
}

export const isRunStream = (schema: SchemaJson | null, id: string): boolean => baseStream(schema, id) !== id;

/** The result stream of `id` or of its base, "" where it cannot run. */
export function runStream(schema: SchemaJson | null, id: string): string {
  const result = `${baseStream(schema, id)}${suffix}`;
  return (schema?.streams ?? []).some((stream) => stream.id === result) ? result : "";
}

/** A channel list that is empty has nothing to draw; the frames may be two-dimensional. */
function isTrace(_schema: SchemaJson, stream: SchemaStream): boolean {
  return (stream.kind ?? "trace") === "trace" && (stream.channels === undefined || stream.channels.length > 0);
}

/** By the end of the computed streams' ids. */
const iq_kinds = ["time", "constellation", "demod", "audio", "ccdf"] as const;

/** "" for any other stream */
export function iqKind(stream: SchemaStream): (typeof iq_kinds)[number] | "" {
  return (stream.source === undefined ? undefined : iq_kinds.find((kind) => stream.id === `${stream.source}.${kind}`)) ?? "";
}

/** S-parameters and IQ have their own views. */
const isSpectrum = (schema: SchemaJson, stream: SchemaStream): boolean =>
  isTrace(schema, stream) && !isImage(stream) && !isSParameterStream(schema, stream) && iqKind(stream) === "";

const isIqTime = (_schema: SchemaJson, stream: SchemaStream): boolean => iqKind(stream) === "time";

const isReading = (_schema: SchemaJson, stream: SchemaStream): boolean => stream.kind === "reading" && (stream.channels?.length ?? 0) > 0;

/** In the order a preset fills its tiles with them. */
export const views: ViewDef[] = [
  { id: "persistence", label: "Persistence", accepts: (schema, stream) => isTrace(schema, stream) && isImage(stream) && stream.y_unit !== "s" },
  { id: "spectrogram", label: "Spectrogram", accepts: (schema, stream) => isTrace(schema, stream) && stream.y_unit === "s" },
  { id: "trace", label: "Trace", accepts: isSpectrum },
  { id: "level", label: "Level", accepts: isReading },
  { id: "level_trend", label: "Level trend", accepts: isReading },
  { id: "waterfall", label: "Waterfall", accepts: isSpectrum },
  { id: "iq_iq", label: "I/Q", accepts: isIqTime },
  { id: "iq_amplitude", label: "Amplitude", accepts: isIqTime },
  { id: "iq_frequency", label: "Frequency", accepts: isIqTime },
  { id: "iq_phase", label: "Phase vs time", accepts: isIqTime },
  { id: "iq_constellation", label: "Constellation", accepts: (_schema, stream) => iqKind(stream) === "constellation" },
  { id: "iq_demod", label: "Demodulated", accepts: (_schema, stream) => iqKind(stream) === "demod" },
  { id: "iq_audio", label: "Audio spectrum", accepts: (_schema, stream) => iqKind(stream) === "audio" },
  { id: "iq_ccdf", label: "CCDF", accepts: (_schema, stream) => iqKind(stream) === "ccdf" },
  { id: "vna_logmag", label: "Log mag", accepts: isSParameterStream },
  { id: "vna_smith", label: "Smith", accepts: isSParameterStream },
  { id: "vna_magphase", label: "Mag + phase", accepts: isSParameterStream },
  { id: "vna_vswr", label: "VSWR", accepts: isSParameterStream },
  { id: "vna_returnloss", label: "Return loss", accepts: isSParameterStream },
  { id: "vna_phase", label: "Phase", accepts: isSParameterStream },
  { id: "vna_polar", label: "Polar", accepts: isSParameterStream },
  { id: "vna_delay", label: "Group delay", accepts: isSParameterStream },
  { id: "vna_time", label: "Time domain", accepts: isSParameterStream },
  { id: "phase_noise", label: "Phase noise", accepts: isSpectrum },
  { id: "trend", label: "Marker trend", accepts: isSpectrum },
  { id: "vna_trend", label: "Marker trend", accepts: isSParameterStream },
];

/** What a tile shows, before how: a spectrum device in its IQ mode has both. */
export const dataOf = (view: string): "spectrum" | "iq" => (view.startsWith("iq_") ? "iq" : "spectrum");

export function viewsFor(schema: SchemaJson, stream: SchemaStream): ViewDef[] {
  // A run's result is a plain trace; it has no other view.
  const result = isRunStream(schema, stream.id);
  return views.filter((view) => view.accepts(schema, stream) && (!result || view.id === "trace"));
}

/** Every stream through the first view, then through the next one, so four tiles show four different things. */
export function offersOf(schema: SchemaJson): Offer[] {
  // A result is reached by the tile's Live | Result.
  const streams = (schema.streams ?? []).filter((stream) => !isRunStream(schema, stream.id));
  return views.flatMap((view) => streams.filter((stream) => view.accepts(schema, stream)).map((stream) => ({ stream: stream.id, view: view.id })));
}

/** 2×2 for S-parameters: S11 log mag, S11 Smith, S21 mag + phase and S11 VSWR. */
export function startPreset(schema: SchemaJson): string {
  const streams = schema.streams ?? [];
  if (streams.some((stream) => isSParameterStream(schema, stream))) {
    return "2x2";
  }
  return streams.some((stream) => stream.y_unit === "s" || stream.kind === "reading") ? "2v" : "1";
}

/** `trace:correction+spectrum`: the stream kinds and the tag namespaces. Devices with equal signatures share a saved default. */
export function kindSignature(schema: SchemaJson): string {
  const kinds = new Set((schema.streams ?? []).map((stream) => isImage(stream) ? "image" : (stream.kind ?? "trace")));
  const spaces = new Set<string>();
  for (const entry of [...(schema.parameters ?? []), ...(schema.actions ?? [])]) {
    const tag = (entry as { tag?: string }).tag;
    if (tag !== undefined && tag !== "") {
      spaces.add(tag.split(".")[0]);
    }
  }
  const sorted = (set: Set<string>): string => [...set].sort().join("+");
  return `${sorted(kinds) || "none"}:${sorted(spaces) || "none"}`;
}

/** `shown`: an outdated frame stands in the plot. */
export function noDataText(shown: boolean, continuous: boolean | null, progress: { fraction: number | null; note: string } | null, waiting: string): string {
  if (progress !== null) {
    const percent = progress.fraction === null ? "" : ` ${Math.round(progress.fraction * 100)} %`;
    return `Sweeping…${percent}${progress.note === "" ? "" : ` — ${progress.note}`}`;
  }
  if (waiting !== "") {
    return waiting;
  }
  if (continuous === false) {
    return shown ? "Stopped: the plot shows data from before the last change." : "Stopped: press Run or Single for a sweep.";
  }
  return shown ? "Waiting for a sweep with the new settings…" : "Waiting for the first sweep…";
}

/** The schema's label, else the id. */
export function channelLabel(stream: SchemaStream | undefined, channel: string): string {
  const own = stream?.channel_labels?.[(stream.channels ?? []).indexOf(channel)];
  if (own !== undefined) {
    return own;
  }
  const [, word, number] = /^([a-z]+)\[(\d+)\]$/.exec(channel) ?? [];
  if (word !== undefined) {
    return word.length > 2 ? `${word[0].toUpperCase()}${word.slice(1)} ${number}` : `${word.toUpperCase()}${number}`; // trace[1], rx[1]
  }
  return /^s\d\d$/.test(channel) ? channel.toUpperCase() : channel;
}
