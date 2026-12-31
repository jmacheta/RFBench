const short_serial_length = 6;

/** The last characters of a serial, whole words only: `sim-receiver-1` gives `1`, not `iver-1`. */
function shortSerial(serial: string): string {
  let cut = Math.max(0, serial.length - short_serial_length);
  const before = /[\p{L}\p{N}]*$/u.exec(serial.slice(0, cut))![0];
  const after = /^[\p{L}\p{N}]*/u.exec(serial.slice(cut))![0];
  if (before !== "" && /^\p{L}+$/u.test(before + after)) {
    // past the word, or all of it where it ends the serial
    cut = cut + after.length < serial.length ? cut + after.length : cut - before.length;
  }
  // Cutting `sim-vna-1` leaves `-vna-1`: the leading separator says nothing.
  return serial.slice(cut).replace(/^[^\p{L}\p{N}]+/u, "");
}

/** `label · serial`; a label that already holds the serial stands alone, the address or the id stands in for neither. */
export function displayName(label: string | undefined, serial: string | undefined, fallback: string): string {
  const name = label?.trim() ?? "";
  const whole = serial?.trim() ?? "";
  if (whole !== "" && name.includes(whole)) {
    return name;
  }
  const short = shortSerial(whole);
  if (name !== "" && short !== "") {
    return `${name} · ${short}`;
  }
  if (name !== "" || short !== "") {
    return name !== "" ? name : short;
  }
  return fallback;
}

// The short serial after " · ", or a serial the label itself ends in.
const serial_part = /^(.*\S) (· .+|(?=[0-9A-Za-z-]*\d)[0-9A-Za-z-]{8,})$/;

/** So that a heading can keep the serial on one line. */
export function nameParts(name: string): [string, string] {
  const found = serial_part.exec(name);
  return found === null ? [name, ""] : [found[1], found[2]];
}

/** The device of `#/device/…`; null for another page and for a broken link. */
export function deviceOf(hash: string): string | null {
  if (!hash.startsWith("#/device/")) {
    return null;
  }
  try {
    return decodeURIComponent(hash.slice("#/device/".length));
  } catch {
    return null;
  }
}
