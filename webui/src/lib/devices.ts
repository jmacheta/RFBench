/**
 * The open devices as the screens know them: a layout names a device by its address, which outlives a server run, and
 * the session id of the current run is looked up here. Pure functions, no Svelte.
 */

import { displayName } from "./name";

/** One entry of `devices.list`. */
export interface ListedDevice {
  device: string;
  address: string;
  label?: string;
  serial?: string;
}

/** An open device: its session id of this server run, its address and its display name. */
export interface OpenDevice {
  id: string;
  address: string;
  name: string;
}

/**
 * Turns the answer of `devices.list` into open devices. The order is the server's (sorted by plugin, label and
 * address); nothing here reorders it.
 *
 * @param entries the `devices` of the answer
 *
 * @return the open devices in the answer's order
 */
export function openDevicesOf(entries: ListedDevice[]): OpenDevice[] {
  return entries.map((entry) => ({ id: entry.device, address: entry.address, name: displayName(entry.label, entry.serial, entry.address) }));
}

/**
 * The link to a device's screen. It names the address, which outlives a server run.
 *
 * @param address the device's address
 *
 * @return the hash of the page
 */
export function deviceLink(address: string): string {
  return `#/device/${encodeURIComponent(address)}`;
}

/**
 * The session id that a device address has in this server run.
 *
 * @param devices the open devices
 * @param address the address a layout names
 *
 * @return the id, or null when the device is not open
 */
export function idOf(devices: OpenDevice[], address: string): string | null {
  return devices.find((entry) => entry.address === address)?.id ?? null;
}

/**
 * The address of the device a session id names in this server run.
 *
 * @param devices the open devices
 * @param id the session id
 *
 * @return the address, or null when no open device has the id
 */
export function addressOf(devices: OpenDevice[], id: string): string | null {
  return devices.find((entry) => entry.id === id)?.address ?? null;
}
