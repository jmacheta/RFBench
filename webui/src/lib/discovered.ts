/**
 * The devices the last discovery found, kept in `localStorage` so that the device screen can name its device by the
 * same display name as the list (doc/plan.md#p5n). `devices.list` carries no serial, and the screen must not run a
 * discovery of its own.
 */

/** One device of a discovery round, as far as the name needs it. */
export interface DiscoveredDevice {
  address: string;
  label?: string;
  serial?: string;
}

const storage_key = "rfb.discovered";

/**
 * Keeps the devices of one discovery round for the device screen.
 *
 * @param devices the devices `devices.discover` listed
 */
export function rememberDiscovered(devices: DiscoveredDevice[]): void {
  try {
    localStorage.setItem(storage_key, JSON.stringify(devices));
  } catch {
    // A browser that refuses localStorage simply has no cached names.
  }
}

/**
 * The device the last discovery found at an address.
 *
 * @param address the address to look up
 *
 * @return the cached device, or null when nothing is cached for it
 */
export function recallDiscovered(address: string): DiscoveredDevice | null {
  try {
    const stored = localStorage.getItem(storage_key);
    if (stored === null) {
      return null;
    }
    const devices = JSON.parse(stored) as DiscoveredDevice[];
    return devices.find((device) => device.address === address) ?? null;
  } catch {
    return null;
  }
}