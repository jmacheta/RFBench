const short_serial_length = 6;

/** `label · serial`; a label that already holds the serial stands alone, the address or the id stands in for neither. */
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
