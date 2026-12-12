/**
 * The panel model of doc/webui.md#screens: a schema as `device.schema` carries it becomes the sections, controls and
 * actions the panel renders, plus the text → value conversion of an edited field. Pure functions, no Svelte.
 */

import { formatQuantity, parseQuantity } from "./format";

/** A JSON value as doc/protocol.md#json-encoding-of-model-types encodes a device value. */
export type JsonValue = null | boolean | number | string | JsonValue[] | { [key: string]: JsonValue };

/** One entry of a parameter's `ranges`; step 0 means continuous. */
export interface SchemaRange {
  min: number;
  max: number;
  step: number;
}

/** One option of a `choice` parameter. */
export interface SchemaChoice {
  id: string;
  label: string;
  tag_value: string;
}

/** A parameter of a schema; a field the protocol omits keeps its C++ default. */
export interface SchemaParameter {
  id: string;
  label?: string;
  description?: string;
  type?: string;
  access?: string;
  unit?: string;
  ranges?: SchemaRange[];
  allowed?: number[];
  choices?: SchemaChoice[];
  columns?: string[];
  shapes_data?: boolean;
  tag?: string;
  group?: string;
  auto_of?: string;
  log_scale?: boolean;
}

/** An action of a schema; the panel renders one button each and does not edit its arguments. */
export interface SchemaAction {
  id: string;
  label?: string;
  description?: string;
  arguments?: SchemaParameter[];
  results?: SchemaParameter[];
  prompt?: string;
  long_running?: boolean;
  cancellable?: boolean;
  tag?: string;
  group?: string;
}

/** A group of the panel; parent "" is top level. */
export interface SchemaGroup {
  id: string;
  label?: string;
  parent?: string;
}

/** A stream of a schema; Plot.svelte renders one plot per trace stream. */
export interface SchemaStream {
  id: string;
  label?: string;
  kind?: string;
  channels?: string[];
  group?: string;
}

/** A schema as the `device.schema` event carries it (doc/protocol.md). */
export interface SchemaJson {
  device_label?: string;
  groups?: SchemaGroup[];
  parameters?: SchemaParameter[];
  actions?: SchemaAction[];
  streams?: SchemaStream[];
}

/** The control a parameter gets (doc/webui.md#screens). */
export type ControlKind = "switch" | "number" | "select" | "text" | "readonly";

/** The slider of a number parameter whose `ranges` holds exactly one entry. */
export interface SliderModel {
  min: number;
  max: number;
  step: number | null; // null: the schema's step 0, continuous
  log: boolean;
}

/** One option of a select: a choice option or one of the `allowed` values. */
export interface OptionModel {
  value: number | string;
  label: string;
}

/** One parameter of the panel; `auto` is the auto switch attached to it, if it has one. */
export interface ParameterModel {
  id: string;
  label: string;
  description: string;
  unit: string;
  type: string;
  kind: ControlKind;
  slider: SliderModel | null;
  options: OptionModel[];
  auto: ParameterModel | null;
  readOnly: boolean;
}

/** One action of the panel. */
export interface ActionModel {
  id: string;
  label: string;
  description: string;
  prompt: string;
  longRunning: boolean;
  cancellable: boolean;
}

/** One section of the panel: a group, its parameters and actions, and the groups nested in it by `parent`. */
export interface SectionModel {
  id: string;
  label: string;
  children: SectionModel[];
  parameters: ParameterModel[];
  actions: ActionModel[];
}

/** The whole panel: the top-level sections in schema order. */
export interface PanelModel {
  sections: SectionModel[];
}

// The parameter types the panel shows read-only: it has no editor for them before M1 (doc/webui.md#screens).
const readonly_types = new Set(["table", "real_array", "integer_array", "bytes"]);

/**
 * The control kind of one schema parameter: a switch for boolean, a select for choice, a number field for integer and
 * real, a text field for text, and a read-only view for table, arrays, bytes and `read` access.
 *
 * @param parameter the schema parameter
 *
 * @return its control kind; an unknown type is read-only
 */
function controlKind(parameter: SchemaParameter): ControlKind {
  const type = parameter.type ?? "real";
  if (parameter.access === "read" || readonly_types.has(type)) {
    return "readonly";
  }
  if (type === "boolean") {
    return "switch";
  }
  if (type === "choice") {
    return "select";
  }
  if (type === "text") {
    return "text";
  }
  if (type === "integer" || type === "real") {
    return "number";
  }
  return "readonly";
}

/**
 * Builds the model of one schema parameter: its kind, the slider of a single-entry range, the select options from
 * `choices` or from `allowed`, and the read-only flag of `read` access.
 *
 * @param parameter the schema parameter
 *
 * @return the parameter model
 */
function parameterModel(parameter: SchemaParameter): ParameterModel {
  const kind = controlKind(parameter);
  const model: ParameterModel = {
    id: parameter.id,
    label: parameter.label === undefined || parameter.label === "" ? parameter.id : parameter.label,
    description: parameter.description ?? "",
    unit: parameter.unit ?? "",
    type: parameter.type ?? "real",
    kind,
    slider: null,
    options: [],
    auto: null,
    readOnly: parameter.access === "read",
  };
  if (kind === "number") {
    const ranges = parameter.ranges ?? [];
    if (ranges.length === 1) {
      model.slider = {
        min: ranges[0].min ?? 0,
        max: ranges[0].max ?? 0,
        step: (ranges[0].step ?? 0) > 0 ? ranges[0].step : null,
        log: parameter.log_scale ?? false,
      };
    }
    // The allowed values become a select beside the field; the field stays typeable so the device can coerce a value
    // outside them (the sim coerces RBW this way).
    for (const value of parameter.allowed ?? []) {
      model.options.push({ value, label: formatQuantity(value, parameter.unit ?? "") });
    }
  } else if (kind === "select") {
    for (const choice of parameter.choices ?? []) {
      model.options.push({ value: choice.id, label: choice.label === "" ? choice.id : choice.label });
    }
  }
  return model;
}

/**
 * Builds the model of one schema action.
 *
 * @param action the schema action
 *
 * @return the action model
 */
function actionModel(action: SchemaAction): ActionModel {
  return {
    id: action.id,
    label: action.label === undefined || action.label === "" ? action.id : action.label,
    description: action.description ?? "",
    prompt: action.prompt ?? "",
    longRunning: action.long_running ?? false,
    cancellable: action.cancellable ?? false,
  };
}

/**
 * Builds the panel model of a schema: one section per group nested by `parent`, in schema order, with the parameters
 * and actions of group "" in a top-level section; an `auto_of` parameter attaches as the auto switch of its target
 * instead of a row of its own.
 *
 * @param schema the schema as `device.schema` carries it
 *
 * @return the panel model
 */
export function buildPanel(schema: SchemaJson): PanelModel {
  const sections = new Map<string, SectionModel>();
  const top: SectionModel = { id: "", label: "", children: [], parameters: [], actions: [] };
  sections.set("", top);
  for (const group of schema.groups ?? []) {
    sections.set(group.id, {
      id: group.id,
      label: group.label === undefined || group.label === "" ? group.id : group.label,
      children: [],
      parameters: [],
      actions: [],
    });
  }
  const topLevel: SectionModel[] = [];
  for (const group of schema.groups ?? []) {
    const section = sections.get(group.id);
    if (section === undefined) {
      continue;
    }
    const parent = group.parent === undefined || group.parent === "" ? undefined : sections.get(group.parent);
    // A group whose parent is missing or itself becomes a top-level section rather than vanishing.
    if (parent !== undefined && parent.id !== section.id) {
      parent.children.push(section);
    } else {
      topLevel.push(section);
    }
  }
  for (const action of schema.actions ?? []) {
    const section = sections.get(action.group ?? "") ?? top;
    section.actions.push(actionModel(action));
  }
  const models = new Map<string, ParameterModel>();
  for (const parameter of schema.parameters ?? []) {
    models.set(parameter.id, parameterModel(parameter));
  }
  for (const parameter of schema.parameters ?? []) {
    const model = models.get(parameter.id);
    if (model === undefined) {
      continue;
    }
    const target = parameter.auto_of === undefined || parameter.auto_of === "" ? undefined : models.get(parameter.auto_of);
    if (target !== undefined) {
      target.auto = model;
      continue;
    }
    const section = sections.get(parameter.group ?? "") ?? top;
    section.parameters.push(model);
  }
  // The implicit section holds what no group names; it comes first, and only when it holds something.
  const ordered: SectionModel[] = [];
  if (top.parameters.length > 0 || top.actions.length > 0) {
    ordered.push(top);
  }
  ordered.push(...topLevel);
  return { sections: ordered };
}

/** The result of converting a field's text: the value to send, or the reason the text is no value of the parameter. */
export type TextResult = { ok: true; value: JsonValue } | { ok: false; reason: string };

/**
 * Converts the text of an edited field to the value the protocol sends for the parameter's type. A number field takes
 * an SI prefix and an optional unit (doc/webui.md#screens) through {@link parseQuantity}.
 *
 * @param parameter the parameter whose field was edited
 * @param text the text of the field
 *
 * @return the JSON value, or the reason the text is no value of the type: no write, the field shows the reason
 */
export function convertText(parameter: ParameterModel, text: string): TextResult {
  const trimmed = text.trim();
  switch (parameter.kind) {
    case "switch":
      if (trimmed === "true") {
        return { ok: true, value: true };
      }
      return trimmed === "false" ? { ok: true, value: false } : { ok: false, reason: "not true or false" };
    case "number": {
      const parsed = parseQuantity(trimmed, parameter.unit);
      if (!parsed.ok) {
        return parsed;
      }
      if (parameter.type === "integer") {
        // The protocol sends an integer as a JSON integer; a fraction, even after the prefix, is invalid text.
        return Number.isSafeInteger(parsed.value) ? { ok: true, value: parsed.value } : { ok: false, reason: "not a whole number" };
      }
      return { ok: true, value: parsed.value };
    }
    case "select":
    case "text":
      return trimmed === "" ? { ok: false, reason: "empty" } : { ok: true, value: trimmed };
    case "readonly":
      return { ok: false, reason: "read-only" };
  }
}