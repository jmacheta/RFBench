/**
 * The pure logic of the calibration dialog: which devices are a VNA and a calibration module (by their parameters'
 * tags, as the server decides it), the checks that need no request, and the texts. No Svelte.
 */

import { formatQuantity } from "./format";
import type { SchemaJson, SchemaParameter } from "./panel";
import type { JsonValue } from "./panel";

/** A port selector's value: `auto`, `unused` or a module port number as text. */
export type PortChoice = string;

/** The calibration module part of a schema. */
export interface ModuleSchema {
  ports: number;
  set: SchemaParameter;
  stable: SchemaParameter | null;
  temperature: SchemaParameter | null;
}

const tagged = (schema: SchemaJson, tag: string): SchemaParameter | undefined => (schema.parameters ?? []).find((parameter) => parameter.tag === tag);

/**
 * @return the module's ids, or null when the schema is no calibration module's
 */
export function moduleOf(schema: SchemaJson | null): ModuleSchema | null {
  if (schema === null) {
    return null;
  }
  const ports = (schema.parameters ?? []).filter((parameter) => parameter.tag === "ecal.port_standard").length;
  const set = tagged(schema, "ecal.coefficient_set");
  if (ports === 0 || set === undefined || tagged(schema, "ecal.coefficients") === undefined) {
    return null;
  }
  const temperature = (schema.parameters ?? []).find((parameter) => parameter.id === "temperature" && parameter.unit === "°C");
  return { ports, set, stable: tagged(schema, "ecal.stable") ?? null, temperature: temperature ?? null };
}

/**
 * The number of ports of a VNA the server can calibrate: the highest port its S-parameter selections name.
 *
 * @return the count, or 0 when the schema is no such VNA's
 */
export function vnaPorts(schema: SchemaJson | null): number {
  if (schema === null || ["vna.calibration", "spectrum.start", "spectrum.stop", "spectrum.points", "vna.if_bandwidth", "generator.level"].some((tag) => tagged(schema, tag) === undefined)) {
    return 0;
  }
  let ports = 0;
  for (const choice of tagged(schema, "vna.parameters")?.choices ?? []) {
    for (const [, receiving, driven] of (choice.tag_value ?? "").matchAll(/s(\d)(\d)/g)) {
      ports = Math.max(ports, Number(receiving), Number(driven));
    }
  }
  return ports;
}

/**
 * @param choices one selector value per VNA port
 *
 * @return why this assignment cannot be calibrated, or null
 */
export function assignmentProblem(choices: PortChoice[]): string | null {
  if (choices.every((choice) => choice === "unused")) {
    return "Assign at least one VNA port: every port is unused.";
  }
  const taken = choices.filter((choice) => choice !== "auto" && choice !== "unused");
  const twice = taken.find((choice, index) => taken.indexOf(choice) !== index);
  return twice === undefined ? null : `Module port ${twice} is assigned to more than one VNA port.`;
}

/** The `ports` field of `calibration.run`. */
export function requestPorts(choices: PortChoice[]): Record<string, string | number> {
  return Object.fromEntries(choices.map((choice, index) => [String(index + 1), choice === "auto" || choice === "unused" ? choice : Number(choice)]));
}

/**
 * The calibration chip of a card: the label without its span and notes, `uncalibrated` while the shown sweep leaves the
 * calibrated span.
 *
 * @param label the value of the `vna.calibration` parameter
 * @param uncalibrated the flag of the last frame
 */
export function calibrationChipText(label: JsonValue | undefined, uncalibrated: boolean): { text: string; active: boolean } {
  const full = typeof label === "string" ? label.trim() : "";
  if (full === "" || full === "None") {
    return { text: "no calibration", active: false };
  }
  return { text: uncalibrated ? "uncalibrated" : full.split(" · ")[0], active: !uncalibrated };
}

/**
 * The module's temperature in words.
 *
 * @param stable the value of the `ecal.stable` parameter
 * @param celsius the module's temperature, when it has one
 */
export function temperatureText(stable: JsonValue | undefined, celsius: JsonValue | undefined): string {
  const state = stable === true ? "Stable" : stable === false ? "Not stable (heating up)" : "Unknown";
  return typeof celsius === "number" ? `${state}, ${formatQuantity(celsius, "°C", 3)}` : state;
}

/** The `ports` of a detection or run result as one line per VNA port. */
export function detectedPorts(result: Record<string, JsonValue> | undefined): string[] {
  const ports = (result?.ports ?? []) as { port: number; ecal_port: number | null }[];
  return ports.map(({ port, ecal_port }) => `VNA port ${port}: ${ecal_port === null ? "unused" : `module port ${ecal_port}`}`);
}

/**
 * Whether a discovered, unopened device is a calibration module.
 * ponytail: discovery reports no device role, so the module plugins' addresses are listed here; a `role` field in
 * `devices.discover` would replace this.
 *
 * @param address the discovered address
 *
 * @return true for a module's address
 */
export function isModuleAddress(address: string): boolean {
  return address.startsWith("librecal:") || address.startsWith("sim:ecal");
}
