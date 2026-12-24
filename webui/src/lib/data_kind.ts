/**
 * What kind of data a stream delivers, and which settings and actions of the measurement layer apply to each. Every
 * section of the screen asks here, so none offers what the data cannot answer. Decided from the stream and the schema's
 * tags, never from a device name.
 */

import type { SchemaJson, SchemaStream } from "./panel";
import { iqKind } from "./views";
import { isSParameterStream } from "./vna";

/** `demod`: a demodulated signal of IQ or its spectrum; `spectrum`: power against Hz; `zero_span`: power against s; `sparam`: complex S-parameters against Hz (or s). */
export type DataKind = "spectrum" | "zero_span" | "sparam" | "sparam_zero_span" | "iq" | "demod" | "none";

/**
 * The data kind of a stream.
 *
 * @param schema the device schema
 * @param stream the stream, undefined for none
 * @param xUnit the newest frame's x unit, "" before a frame arrived (read as a frequency axis)
 *
 * @return the kind
 */
export function dataKind(schema: SchemaJson | null, stream: SchemaStream | undefined, xUnit: string): DataKind {
  if (schema === null || stream === undefined) {
    return "none";
  }
  if (stream.kind === "iq") {
    return "iq";
  }
  if (stream.channels !== undefined && stream.channels.length === 0) {
    return "none";
  }
  // a demodulated signal is no power level: markers only, none of the spectrum's or the zero span's measurements
  if (iqKind(stream) === "demod" || iqKind(stream) === "audio") {
    return "demod";
  }
  if (isSParameterStream(schema, stream)) {
    return xUnit === "s" ? "sparam_zero_span" : "sparam";
  }
  return xUnit === "s" ? "zero_span" : "spectrum";
}

const real: DataKind[] = ["spectrum", "zero_span"];

/** The settings and actions that do not apply to every plotted kind, by the kinds they apply to. */
export const applies = {
  noise_marker: real,                                   // a noise density needs a power level
  marker_actions: ["spectrum"] as DataKind[],           // the device's marker functions take a frequency
  trace_processing: real,                               // average, max and min hold, trace math: real channels only
  complex_processing: ["sparam", "sparam_zero_span"] as DataKind[], // data math, smoothing, delay, time domain
  transducers: real,                                    // a factor corrects a level
  limit_format: ["sparam", "sparam_zero_span"] as DataKind[], // the format a complex channel is compared in
};
