/** The message of a caught reason, for display. */
export function errorMessage(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/**
 * One device value as doc/protocol.md#json-encoding-of-model-types encodes it, for the plain list.
 *
 * @param value the JSON value of one parameter
 *
 * @return the value as text; null shows as an em dash, anything else as JSON
 */
export function formatValue(value: unknown): string {
  if (value === null || value === undefined) {
    return "—";
  }
  if (typeof value === "boolean") {
    return value ? "true" : "false";
  }
  if (typeof value === "number" || typeof value === "string") {
    return String(value);
  }
  return JSON.stringify(value);
}