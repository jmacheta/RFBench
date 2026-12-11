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