/** The components choose what to draw with these functions, so the coverage test sees what they do. */

import { formatQuantity } from "./format";
import { iqKind } from "./views";
import { chips, drawnByCard } from "./groups";
import { detectorParameter } from "./measure";
import type { JsonValue, SchemaAction, SchemaJson, SchemaParameter, SchemaStream } from "./panel";
import { isImage } from "./spectral2d";
import { offTraceSwitches } from "./traces";

/** They have a component of their own instead of the panel. */
export const layer_chips: string[] = ["measure", "traces", "markers"];

export function traceStreams(schema: SchemaJson | null): SchemaStream[] {
  // a constellation and a CCDF have no axis the cards' settings could act on
  return (schema?.streams ?? []).filter(
    (stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0 && !isImage(stream) && !["constellation", "ccdf"].includes(iqKind(stream)),
  );
}

/** Demodulated signals only of the sources that demodulate now. */
export function streamsWithData(schema: SchemaJson | null, demodulates: (source: string) => boolean): SchemaStream[] {
  return traceStreams(schema).filter((stream) => !["demod", "audio"].includes(iqKind(stream)) || demodulates(stream.source!));
}

export function computedSpectra(schema: SchemaJson | null): SchemaStream[] {
  return traceStreams(schema).filter((stream) => stream.id.endsWith(".spectrum") && stream.source !== undefined);
}

/** A named parameter not known yet counts as met, and has to be in force itself. */
export function inForce(parameter: SchemaParameter | undefined, values: Record<string, JsonValue>, parameters: SchemaParameter[]): boolean {
  const condition = parameter?.applies_when;
  if (condition === undefined) {
    return true;
  }
  const value = values[condition.id];
  if (value !== undefined && value !== null && !condition.values.includes(String(value))) {
    return false;
  }
  // Without `parameter` in the list the walk ends even on a cycle of conditions.
  const rest = parameters.filter((other) => other !== parameter);
  return inForce(rest.find((other) => other.id === condition.id), values, rest);
}

/** Of a tag, while a write of it does something. */
export function writableParameter(schema: SchemaJson | null, tag: string, values: Record<string, JsonValue>): SchemaParameter | undefined {
  const parameters = schema?.parameters ?? [];
  return parameters.find((parameter) => parameter.tag === tag && parameter.access !== "read" && inForce(parameter, values, parameters));
}

/** `channel` is `trace[n]`. */
export function deviceTraceParameters(
  schema: SchemaJson | null,
  channel: string,
): { mode?: SchemaParameter; detector?: SchemaParameter; count?: SchemaParameter; enable?: SchemaParameter } {
  const find = (id: string): SchemaParameter | undefined => (schema?.parameters ?? []).find((parameter) => parameter.id === id);
  return {
    mode: find(`${channel}.mode`),
    detector: detectorParameter(schema, channel),
    count: find(`${channel}.average_count`),
    enable: (schema?.parameters ?? []).find((parameter) => parameter.tag === "spectrum.trace_enabled" && parameter.id === `${channel}.enabled`),
  };
}

export function markerActions(schema: SchemaJson | null): SchemaAction[] {
  return (schema?.actions ?? []).filter((action) => action.group === "markers");
}

/** The marker's x and, where the action takes it, its distance in dB. */
export function markerArguments(action: SchemaAction, frequency: number, db: number): Record<string, JsonValue> {
  const given: Record<string, number> = { frequency, db };
  return Object.fromEntries((action.arguments ?? []).filter((argument) => argument.id in given).map((argument) => [argument.id, given[argument.id]]));
}

/** null when nothing draws it */
export function renderedIn(schema: SchemaJson, id: string): "Panel" | "TracesControls" | "MarkersControls" | "DeviceCard" | null {
  if (drawnByCard(schema, id)) {
    return "DeviceCard";
  }
  // An auto switch is drawn by its target.
  const target = (schema.parameters ?? []).find((parameter) => parameter.id === id)?.auto_of;
  if (target !== undefined && target !== "" && (schema.parameters ?? []).some((parameter) => parameter.id === target)) {
    return renderedIn(schema, target);
  }
  const chip = chips(schema).find((entry) => entry.parameterIds.includes(id) || entry.actionIds.includes(id));
  if (chip === undefined) {
    return null;
  }
  if (!layer_chips.includes(chip.id)) {
    return "Panel";
  }
  const streams = traceStreams(schema);
  if (chip.id === "markers" && streams.length > 0 && markerActions(schema).some((action) => action.id === id)) {
    return "MarkersControls";
  }
  if (chip.id !== "traces") {
    return null;
  }
  for (const stream of streams) {
    // A trace that is off delivers no channel.
    const channels = [...(stream.channels ?? [])];
    for (const parameter of schema.parameters ?? []) {
      const channel = /^(trace\[\d+\])\./.exec(parameter.id)?.[1];
      if (channel !== undefined && !channels.includes(channel)) {
        channels.push(channel);
      }
    }
    for (const trace of channels) {
      if (Object.values(deviceTraceParameters(schema, trace)).some((parameter) => parameter?.id === id)) {
        return "TracesControls";
      }
    }
  }
  return null;
}

export function drawnWhileOff(schema: SchemaJson, id: string): boolean {
  const channel = id.replace(/\.enabled$/, "");
  return traceStreams(schema).some((stream) => offTraceSwitches(schema, (stream.channels ?? []).filter((entry) => entry !== channel)).some((parameter) => parameter.id === id));
}

/** IQ whose center and rate cannot be set is a playback. */
export function recordable(schema: SchemaJson | null, active: boolean): boolean {
  const iq = (schema?.streams ?? []).some((stream) => stream.kind === "iq");
  const fixed = ["iq.center", "iq.sample_rate"].every((tag) => (schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access === "read"));
  return active || (iq && !fixed);
}

const recorded_sample_bytes = 8;

export function recordedText(schema: SchemaJson | null, values: Record<string, JsonValue>): string {
  const channels = (schema?.streams ?? []).find((stream) => stream.kind === "iq")?.channels?.length ?? 0;
  const count = channels === 1 ? "1 channel" : `${channels} channels`;
  const parameter = (schema?.parameters ?? []).find((candidate) => candidate.tag === "iq.sample_rate");
  const rate = parameter === undefined ? undefined : values[parameter.id];
  if (typeof rate !== "number") {
    return count;
  }
  const each = formatQuantity(rate, "S/s", 4);
  return `${count}, ${channels > 1 ? `${channels} x ` : ""}${each}, ${formatQuantity(rate * channels * recorded_sample_bytes, "B/s", 4)}`;
}
