/** Every section asks here what a stream's data can answer; decided from the schema, never from a device name. */

import type { SchemaJson, SchemaStream } from "./panel";
import { iqKind } from "./views";
import { isSParameterStream } from "./vna";

/** `zero_span` is power against time, `sparam_power` S-parameters against the stimulus level, `demod` a demodulated signal of IQ or its spectrum. */
export type DataKind = "spectrum" | "zero_span" | "sparam" | "sparam_zero_span" | "sparam_power" | "iq" | "demod" | "none";

/** "" as `xUnit` before a frame arrived reads as a frequency axis. */
export function dataKind(schema: SchemaJson | null, stream: SchemaStream | undefined, xUnit: string): DataKind {
  if (schema === null || stream === undefined) {
    return "none";
  }
  if (stream.kind === "iq") {
    return "iq";
  }
  if (stream.kind === "reading" || stream.channels?.length === 0) {
    return "none";
  }
  // a demodulated signal is no power level
  if (iqKind(stream) === "demod" || iqKind(stream) === "audio") {
    return "demod";
  }
  if (isSParameterStream(schema, stream)) {
    return xUnit === "s" ? "sparam_zero_span" : xUnit === "dBm" ? "sparam_power" : "sparam";
  }
  return xUnit === "s" ? "zero_span" : "spectrum";
}

const real: DataKind[] = ["spectrum", "zero_span"];

export const applies = {
  display_line: real,
  noise_marker: real,                                   // a noise density needs a power level
  marker_actions: ["spectrum"] as DataKind[],           // the device's marker functions take a frequency
  trace_processing: [...real, "sparam", "sparam_zero_span", "sparam_power"] as DataKind[],
  complex_processing: ["sparam", "sparam_zero_span", "sparam_power"] as DataKind[],
  transducers: real,                                    // a factor corrects a level
  s_format: ["sparam", "sparam_zero_span", "sparam_power"] as DataKind[], // of a limit line or a ripple table
};
