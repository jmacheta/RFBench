/**
 * The display name of a device (doc/plan.md#p5n): a readable name instead of the session id. Pure function, no Svelte.
 */

/** The characters of the serial a display name keeps. */
const short_serial_length = 6;

/**
 * Names a device the way every view shows it: its `label` plus the last characters of its `serial`, joined by ` · `;
 * the address or the id stands in when a device has no label.
 *
 * @param label the device's label, undefined or empty when the device has none
 * @param serial the device's serial, undefined or empty when the device has none
 * @param fallback the address, or the session id, shown when there is no label
 *
 * @return the display name
 */
export function displayName(label: string | undefined, serial: string | undefined, fallback: string): string {
  const name = label?.trim() ?? "";
  const short = serial?.trim().slice(-short_serial_length) ?? "";
  if (name !== "" && short !== "") {
    return `${name} · ${short}`;
  }
  if (name !== "" || short !== "") {
    return name !== "" ? name : short;
  }
  return fallback;
}

/** The colours of the device dots; a device keeps one for as long as it keeps its id. */
const dot_colors = ["#0f62fe", "#d12771", "#198038", "#b28600", "#8a3ffc", "#007d79"];

/**
 * The colour of a device's dot and of its rail card's edge and ring, shown by its tiles and its card.
 *
 * @param deviceId the device id the server assigns (doc/protocol.md)
 *
 * @return a CSS colour
 */
export function deviceColor(deviceId: string): string {
  let sum = 0;
  for (const char of deviceId) {
    sum += char.charCodeAt(0);
  }
  return dot_colors[sum % dot_colors.length];
}
