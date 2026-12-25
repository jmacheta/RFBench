/**
 * Where each parameter and action of a schema is drawn. The components choose what to draw with these functions, so the
 * coverage test sees what they do. Pure functions, no Svelte.
 */

import { formatQuantity } from "./format";
import { iqKind } from "./views";
import { chips, drawnByCard } from "./groups";
import { devTraces, detectorParameter, offTraceSwitches } from "./measure";
import type { JsonValue, SchemaAction, SchemaJson, SchemaParameter, SchemaStream } from "./panel";
import { isImage } from "./spectral2d";

/** The chips of a card that have a component of their own instead of the panel. */
export const layer_chips: string[] = ["measure", "traces", "markers"];

/** The streams the Traces, Markers and Measure chips work on. */
export function traceStreams(schema: SchemaJson | null): SchemaStream[] {
  // a constellation has no axis the cards' settings could act on
  return (schema?.streams ?? []).filter(
    (stream) => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0 && !isImage(stream) && iqKind(stream) !== "constellation",
  );
}

/** The spectra the server computes from a stream's IQ, whose FFT the Bandwidth chip sets. */
export function computedSpectra(schema: SchemaJson | null): SchemaStream[] {
  return traceStreams(schema).filter((stream) => stream.id.endsWith(".spectrum") && stream.source !== undefined);
}

/**
 * Whether a parameter is in force: the value its `applies_when` names is one of its values, or not known yet, and the
 * named parameter is in force itself.
 */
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

/**
 * The device parameters of one device trace's section in the Traces chip.
 *
 * @param schema the device schema
 * @param channel the trace's channel id, `trace[n]`
 *
 * @return the parameters the section draws; each undefined when the schema carries none
 */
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

/** The device's marker actions, which run inside a marker's section. */
export function markerActions(schema: SchemaJson | null): SchemaAction[] {
  return (schema?.actions ?? []).filter((action) => action.group === "markers");
}

/**
 * The arguments the Markers chip gives a marker action: the marker's position and, where the action takes it, its
 * distance in dB.
 *
 * @param action the action
 * @param frequency the marker's x
 * @param db the marker's distance
 *
 * @return the arguments the action declares and the chip can give
 */
export function markerArguments(action: SchemaAction, frequency: number, db: number): Record<string, JsonValue> {
  const given: Record<string, number> = { frequency, db };
  return Object.fromEntries((action.arguments ?? []).filter((argument) => argument.id in given).map((argument) => [argument.id, given[argument.id]]));
}

/**
 * The component that draws a parameter or an action on a device card.
 *
 * @param schema the device schema
 * @param id the parameter's or action's id
 *
 * @return the component's name, or null when nothing draws it
 */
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
    // Every trace on, as far as its parameters tell; a trace that is off delivers no channel.
    const channels = [...(stream.channels ?? [])];
    for (const parameter of schema.parameters ?? []) {
      const channel = /^(trace\[\d+\])\./.exec(parameter.id)?.[1];
      if (channel !== undefined && !channels.includes(channel)) {
        channels.push(channel);
      }
    }
    for (const trace of devTraces(channels)) {
      if (Object.values(deviceTraceParameters(schema, trace.channel)).some((parameter) => parameter?.id === id)) {
        return "TracesControls";
      }
    }
  }
  return null;
}

/** Whether an off trace's enable switch is drawn when the stream does not deliver its channel. */
export function drawnWhileOff(schema: SchemaJson, id: string): boolean {
  const channel = id.replace(/\.enabled$/, "");
  return traceStreams(schema).some((stream) => offTraceSwitches(schema, (stream.channels ?? []).filter((entry) => entry !== channel)).some((parameter) => parameter.id === id));
}

/** Whether the device can be recorded now: it delivers IQ whose center or rate can be set (else it is a playback), or records already. */
export function recordable(schema: SchemaJson | null, active: boolean): boolean {
  const iq = (schema?.streams ?? []).some((stream) => stream.kind === "iq");
  const fixed = ["iq.center", "iq.sample_rate"].every((tag) => (schema?.parameters ?? []).some((parameter) => parameter.tag === tag && parameter.access === "read"));
  return active || (iq && !fixed);
}

// The bytes of one recorded sample of one channel.
const recorded_sample_bytes = 8;

/** What a recording of the IQ stream would hold now: the channels, the sample rate of each and the bytes of a second. */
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
