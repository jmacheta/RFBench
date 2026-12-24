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

/**
 * Names the client that controls a device: "this window" for the viewer's own client, else "another client"; the
 * protocol gives no client's name to the others, and a client id never shows.
 *
 * @param controller the controlling client's id, or null/undefined when nobody controls
 * @param own the id `hello` gave this client
 *
 * @return the text, or an em dash when nobody controls
 */
export function controllerName(controller: string | null | undefined, own: string): string {
  if (controller === null || controller === undefined) {
    return "—";
  }
  return controller === own ? "this window" : "another client";
}

/** The colours of the device dots; a device keeps one for as long as it is open. */
const dot_colors = ["#0f62fe", "#d12771", "#198038", "#b28600", "#8a3ffc", "#007d79"];

/** Where the colour indexes are kept, so a reload and a second tab give every open device the colour it had. */
const colors_key = "rfb:device-colors";

/** The colour index each device holds, by id; the copy that serves where storage is not available. */
let memory: Record<string, number> = {};

function heldColors(): Record<string, number> {
  try {
    return (JSON.parse(window.localStorage.getItem(colors_key) ?? "null") as Record<string, number> | null) ?? memory;
  } catch {
    return memory;
  }
}

function holdColors(held: Record<string, number>): void {
  memory = held;
  try {
    window.localStorage.setItem(colors_key, JSON.stringify(held));
  } catch {
    // no storage: the colours last as long as the page
  }
}

/**
 * The colour of a device's dot and of its rail card's edge and ring, shown by its tiles and its card: the first one no
 * other device holds, so open devices differ while there are no more of them than colours.
 *
 * @param deviceId the device id the server assigns
 *
 * @return a CSS colour
 */
export function deviceColor(deviceId: string): string {
  const held = heldColors();
  let index: number | undefined = held[deviceId];
  if (index === undefined) {
    const used = new Set(Object.values(held));
    index = dot_colors.findIndex((_color, at) => !used.has(at));
    index = index < 0 ? Object.keys(held).length % dot_colors.length : index;
    holdColors({ ...held, [deviceId]: index });
  }
  return dot_colors[index % dot_colors.length];
}

/**
 * Gives back the colours of the devices that are no longer open.
 *
 * @param open the ids of the open devices
 */
export function keepColors(open: string[]): void {
  holdColors(Object.fromEntries(Object.entries(heldColors()).filter(([id]) => open.includes(id))));
}
