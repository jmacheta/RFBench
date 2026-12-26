/** A layout names a device by its address, which outlives a server run. */

import { displayName } from "./name";

export interface ListedDevice {
  device: string;
  address: string;
  label?: string;
  serial?: string;
}

export interface OpenDevice {
  id: string;
  address: string;
  name: string;
}

/** The order is the server's. */
export function openDevicesOf(entries: ListedDevice[]): OpenDevice[] {
  return entries.map((entry) => ({ id: entry.device, address: entry.address, name: displayName(entry.label, entry.serial, entry.address) }));
}

/** By address, which outlives a server run. */
export function deviceLink(address: string): string {
  return `#/device/${encodeURIComponent(address)}`;
}

export function idOf(devices: OpenDevice[], address: string): string | null {
  return devices.find((entry) => entry.address === address)?.id ?? null;
}

export function addressOf(devices: OpenDevice[], id: string): string | null {
  return devices.find((entry) => entry.id === id)?.address ?? null;
}
