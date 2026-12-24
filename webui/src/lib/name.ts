/**
 * The display name of a device: a readable name instead of the session id. Pure function, no Svelte.
 */

/** The characters of the serial a display name keeps. */
const short_serial_length = 6;

/**
 * Names a device the way every view shows it: its `label` plus the last characters of its `serial`, joined by ` · `;
 * a label that already holds the serial stands alone, and the address or the id stands in when a device has neither.
 *
 * @param label the device's label, undefined or empty when the device has none
 * @param serial the device's serial, undefined or empty when the device has none
 * @param fallback the address, or the session id, shown when there is no label
 *
 * @return the display name
 */
export function displayName(label: string | undefined, serial: string | undefined, fallback: string): string {
  const name = label?.trim() ?? "";
  const whole = serial?.trim() ?? "";
  if (whole !== "" && name.includes(whole)) {
    return name;
  }
  // Cutting `sim-vna-1` leaves `-vna-1`: the leading separator says nothing.
  const short = whole.slice(-short_serial_length).replace(/^[^\p{L}\p{N}]+/u, "");
  if (name !== "" && short !== "") {
    return `${name} · ${short}`;
  }
  if (name !== "" || short !== "") {
    return name !== "" ? name : short;
  }
  return fallback;
}

// The last part of a display name that must stay whole: the short serial after " · ", or a serial the label itself ends in.
const serial_part = /^(.*\S) (· .+|(?=[0-9A-Za-z-]*\d)[0-9A-Za-z-]{8,})$/;

/**
 * Splits a display name so that a heading can keep the serial on one line.
 *
 * @param name the display name
 *
 * @return the model and the serial part; the serial is empty when the name has none
 */
export function nameParts(name: string): [string, string] {
  const found = serial_part.exec(name);
  return found === null ? [name, ""] : [found[1], found[2]];
}
