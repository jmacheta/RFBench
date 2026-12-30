import { numberText, formatQuantity } from "./format";
import type { Jobs, SchemaJson, SchemaParameter } from "./panel";
import type { JsonValue } from "./panel";

/** `auto`, `unused` or a module port number */
export type PortChoice = string;

export interface ModuleSchema {
  ports: number;
  set: SchemaParameter;
  stable: SchemaParameter | null;
  temperature: SchemaParameter | null;
}

const tagged = (schema: SchemaJson, tag: string): SchemaParameter | undefined => (schema.parameters ?? []).find((parameter) => parameter.tag === tag);

/** The parameters the dialog shows of a module; null for a device that is none. */
export function moduleOf(schema: SchemaJson | null, jobs: Jobs): ModuleSchema | null {
  const set = schema === null ? undefined : tagged(schema, "ecal.coefficient_set");
  if (schema === null || jobs.ecal === undefined || set === undefined) {
    return null;
  }
  return { ports: jobs.ecal.ports, set, stable: tagged(schema, "ecal.stable") ?? null, temperature: tagged(schema, "ecal.temperature") ?? null };
}

export function assignmentProblem(choices: PortChoice[]): string | null {
  if (choices.every((choice) => choice === "unused")) {
    return "Assign at least one VNA port: every port is unused.";
  }
  const taken = choices.filter((choice) => choice !== "auto" && choice !== "unused");
  const twice = taken.find((choice, index) => taken.indexOf(choice) !== index);
  return twice === undefined ? null : `Module port ${twice} is assigned to more than one VNA port.`;
}

export function requestPorts(choices: PortChoice[]): Record<string, string | number> {
  return Object.fromEntries(choices.map((choice, index) => [String(index + 1), choice === "auto" || choice === "unused" ? choice : Number(choice)]));
}

/** `uncalibrated` while the shown sweep leaves the calibrated span. */
export function calibrationChipText(label: JsonValue | undefined, uncalibrated: boolean): { text: string; active: boolean } {
  const full = typeof label === "string" ? label.trim() : "";
  if (full === "" || full === "None") {
    return { text: "no calibration", active: false };
  }
  return { text: uncalibrated ? "uncalibrated" : full.split(" · ")[0], active: !uncalibrated };
}

export function temperatureText(stable: JsonValue | undefined, celsius: JsonValue | undefined): string {
  const state = stable === true ? "Stable" : stable === false ? "Not stable (heating up)" : "Unknown";
  return typeof celsius === "number" ? `${state}, ${formatQuantity(celsius, "°C", 3)}` : state;
}

export function detectedPorts(result: Record<string, JsonValue> | undefined): string[] {
  const ports = (result?.ports ?? []) as { port: number; ecal_port: number | null }[];
  return ports.map(({ port, ecal_port }) => `VNA port ${port}: ${ecal_port === null ? "unused" : `module port ${ecal_port}`}`);
}

/** How far each port's reading is from each module port. */
export function deviationLines(result: Record<string, JsonValue> | undefined): string[] {
  return Object.entries((result?.deviations ?? {}) as Record<string, (number | string)[]>).map(
    ([port, values]) =>
      `VNA port ${port} deviation per module port: ${values.map((value, index) => `${index + 1}: ${typeof value === "number" ? numberText(value.toFixed(3)) : value}`).join(" · ")}`,
  );
}

export function isModule(found: { role?: string }): boolean {
  return found.role === "calibration_module";
}

export function isRecording(found: { role?: string }): boolean {
  return found.role === "recording";
}

export interface ManualStep {
  step: string;
  standard: "open" | "short" | "load" | "through" | "line";
  ports: number[];
  done: boolean;
}

export interface ManualSession {
  ports: number[];
  /** Per port; "" is the ideal kit. */
  kits: string[];
  unknown_through: boolean;
  /** Of a TRL calibration, else null. */
  line_delay_ps: number | null;
  steps: ManualStep[];
}

export function stepTitle({ standard, ports }: ManualStep): string {
  const name = standard[0].toUpperCase() + standard.slice(1);
  return ports.length === 1 ? `${name} on port ${ports[0]}` : `${name} between ports ${ports.join(" and ")}`;
}

export function stepInstruction({ standard, ports }: ManualStep): string {
  return ports.length === 1 ? `Connect the ${standard} standard to VNA port ${ports[0]}.` : `Connect the ${standard} between VNA ports ${ports.join(" and ")}.`;
}
