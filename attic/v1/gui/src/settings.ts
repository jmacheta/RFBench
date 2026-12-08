// The device settings panel's logic: what a descriptor allows, how a value is written and how typed text becomes a value.
import { formatFrequency, parseNumber } from "./plot.ts";

export type SettingValue = number | boolean | string;

export interface SettingDescriptor {
  name: string;
  label: string;
  help: string;
  unit: string;
  type: "bool" | "integer" | "number" | "choice" | "text";
  range?: { min: number; max: number };
  choices?: string[];
  read_only: boolean;
  output: boolean;
}

// A setting the GUI lets the controller change; the engine checks an output against its safety limits.
export function isEditable(descriptor: SettingDescriptor, isController: boolean): boolean {
  return isController && !descriptor.read_only;
}

export interface SourceState {
  frequency_hz?: number;
  level_dbm?: number;
  output_on: boolean;
}

// Writes the RF ON indicator's text for the instruments whose output is on, empty when none is.
export function describeOutputs(states: Map<string, SourceState>): string {
  const on = [...states].filter(([, state]) => state.output_on);
  return on
    .map(([id, state]) => {
      const frequency = state.frequency_hz === undefined ? "" : ` ${formatFrequency(state.frequency_hz)}`;
      const level = state.level_dbm === undefined ? "" : ` ${state.level_dbm.toFixed(1)} dBm`;
      return `${id}${frequency}${level}`;
    })
    .join(" · ");
}

// Writes a value with its unit; a value the device does not know is a dash.
export function formatValue(descriptor: SettingDescriptor, value: SettingValue | undefined): string {
  if (value === undefined) {
    return "–";
  }
  if (typeof value === "boolean") {
    return value ? "on" : "off";
  }
  if (typeof value === "string") {
    return value;
  }
  if (descriptor.unit === "Hz") {
    return formatFrequency(value);
  }
  return descriptor.unit === "" ? String(value) : `${value} ${descriptor.unit}`;
}

// Writes the range of a number setting, or the choices of a choice, as a hint for the input.
export function describeAllowed(descriptor: SettingDescriptor): string {
  if (descriptor.range !== undefined) {
    return `${formatValue(descriptor, descriptor.range.min)} to ${formatValue(descriptor, descriptor.range.max)}`;
  }
  return descriptor.choices === undefined ? "" : `one of ${descriptor.choices.join(", ")}`;
}

// Turns typed text into the value of a number or integer setting, or an Error saying what is wrong; the device checks the range again.
export function parseSetting(descriptor: SettingDescriptor, text: string): number | Error {
  const value = parseNumber(text);
  if (Number.isNaN(value)) {
    return new Error(`'${text}' is no number; suffixes k, M and G are allowed`);
  }
  if (descriptor.type === "integer" && !Number.isInteger(value)) {
    return new Error(`${descriptor.label} takes a whole number`);
  }
  if (descriptor.range !== undefined && (value < descriptor.range.min || value > descriptor.range.max)) {
    return new Error(`${descriptor.label} must be ${describeAllowed(descriptor)}`);
  }
  return value;
}
