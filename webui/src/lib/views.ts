/**
 * The view registry: which views exist and which of them a stream offers, decided from the stream's shape and the
 * schema's tags, never from a device name. The Svelte component of each view is bound to its id in
 * `src/view_components.ts`, so these pure parts load without the browser.
 */

import type { Offer } from "./layout";
import type { SchemaJson, SchemaStream } from "./panel";
import { isImage } from "./spectral2d";
import { isSParameterStream } from "./vna";

/** One view: its id (kept in layout files), its label and the test for a stream it can show. */
export interface ViewDef {
  id: string;
  label: string;
  accepts: (schema: SchemaJson, stream: SchemaStream) => boolean;
}

/**
 * Whether a stream is a trace stream with something to draw: kind `trace` (the default) and not a channel list that is
 * empty. Its frames may be one- or two-dimensional.
 *
 * @param _schema the schema the stream belongs to
 * @param stream the stream
 *
 * @return true for a trace stream
 */
function isTrace(_schema: SchemaJson, stream: SchemaStream): boolean {
  return (stream.kind ?? "trace") === "trace" && (stream.channels === undefined || stream.channels.length > 0);
}

/** The computed streams of an IQ stream, by the end of their ids. */
const iq_kinds = ["time", "constellation", "demod", "audio"] as const;

/**
 * Which of the server's views of IQ a stream is: the values over time, the constellation, the demodulated signal or its
 * spectrum; "" for any other stream.
 *
 * @param stream the stream
 *
 * @return "time", "constellation", "demod", "audio" or ""
 */
export function iqKind(stream: SchemaStream): (typeof iq_kinds)[number] | "" {
  return (stream.source === undefined ? undefined : iq_kinds.find((kind) => stream.id === `${stream.source}.${kind}`)) ?? "";
}

/** A one-dimensional trace stream that is no S-parameter stream and no view of IQ: those have their own views. */
const isSpectrum = (schema: SchemaJson, stream: SchemaStream): boolean =>
  isTrace(schema, stream) && !isImage(stream) && !isSParameterStream(schema, stream) && iqKind(stream) === "";

/** A view of the values of IQ over time. */
const isIqTime = (_schema: SchemaJson, stream: SchemaStream): boolean => iqKind(stream) === "time";

/**
 * The views, in the order a preset fills its tiles with them; for an S-parameter stream the 2×2 preset gives S11 log
 * magnitude, S11 Smith, S21 magnitude and phase and S11 VSWR.
 */
export const views: ViewDef[] = [
  { id: "persistence", label: "Persistence", accepts: (schema, stream) => isTrace(schema, stream) && isImage(stream) && stream.y_unit !== "s" },
  { id: "spectrogram", label: "Spectrogram", accepts: (schema, stream) => isTrace(schema, stream) && stream.y_unit === "s" },
  { id: "trace", label: "Trace", accepts: isSpectrum },
  { id: "waterfall", label: "Waterfall", accepts: isSpectrum },
  { id: "iq_iq", label: "I/Q", accepts: isIqTime },
  { id: "iq_amplitude", label: "Amplitude", accepts: isIqTime },
  { id: "iq_frequency", label: "Frequency", accepts: isIqTime },
  { id: "iq_phase", label: "Phase vs time", accepts: isIqTime },
  { id: "iq_constellation", label: "Constellation", accepts: (_schema, stream) => iqKind(stream) === "constellation" },
  { id: "iq_demod", label: "Demodulated", accepts: (_schema, stream) => iqKind(stream) === "demod" },
  { id: "iq_audio", label: "Audio spectrum", accepts: (_schema, stream) => iqKind(stream) === "audio" },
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
];

/**
 * The views that can show a stream.
 *
 * @param schema the device schema
 * @param stream the stream
 *
 * @return the accepting views
 */
export function viewsFor(schema: SchemaJson, stream: SchemaStream): ViewDef[] {
  return views.filter((view) => view.accepts(schema, stream));
}

/**
 * Everything a schema can show, most useful first: every stream through the first view, then through the next one, so a
 * preset of four tiles shows four different things when the device has them.
 *
 * @param schema the device schema
 *
 * @return the (stream, view) pairs
 */
export function offersOf(schema: SchemaJson): Offer[] {
  const streams = schema.streams ?? [];
  return views.flatMap((view) => streams.filter((stream) => view.accepts(schema, stream)).map((stream) => ({ stream: stream.id, view: view.id })));
}

/**
 * The preset a device kind with no saved default starts from: 2×2 when the schema has an S-parameter stream, so a
 * network analyzer opens on S11 log mag, S11 Smith, S21 mag + phase and S11 VSWR; two stacked when it has a stream of
 * rows over time, which then stands under the persistence or the trace; one tile otherwise.
 *
 * @param schema the device schema
 *
 * @return the preset id
 */
export function startPreset(schema: SchemaJson): string {
  const streams = schema.streams ?? [];
  if (streams.some((stream) => isSParameterStream(schema, stream))) {
    return "2x2";
  }
  return streams.some((stream) => stream.y_unit === "s") ? "2v" : "1";
}

/**
 * The kind of a device: its capability signature, the stream kinds (`image` for two-dimensional frames) and the tag namespaces of its schema
 * (`trace:correction+spectrum`). Devices with equal signatures share a saved default layout.
 *
 * @param schema the device schema
 *
 * @return the signature
 */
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

/**
 * Why a plot shows no current data: the run state, the sweep's progress or what the device waits for.
 *
 * @param shown whether an outdated frame stands in the plot; false when the plot is empty
 * @param continuous whether the device sweeps on its own, null when it has no such switch
 * @param progress the running sweep's progress, or null
 * @param waiting the note of a wait with no end in sight (a trigger), or ""
 *
 * @return the text
 */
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

/** What a channel of a stream is called: the schema's label of it, else its id. */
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
