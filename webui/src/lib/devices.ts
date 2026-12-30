/** A layout names a device by its address, which outlives a server run. */

import { displayName } from "./name";
import type { ProtocolClient } from "./protocol";

type Client = Pick<ProtocolClient, "request">;

export interface ListedDevice {
  device: string;
  address: string;
  label?: string;
  serial?: string;
  role?: string;
}

/** What discovery finds, open or not. */
export interface FoundDevice {
  address: string;
  label?: string;
  serial?: string;
  open: boolean;
  in_use: boolean;
  role?: string;
}

export function isModule(found: { role?: string }): boolean {
  return found.role === "calibration_module";
}

export function isRecording(found: { role?: string }): boolean {
  return found.role === "recording";
}

export async function listDevices(client: Client): Promise<ListedDevice[]> {
  return (await client.request<{ devices: ListedDevice[] }>("devices.list")).devices;
}

export async function discoverDevices(client: Client): Promise<FoundDevice[]> {
  return (await client.request<{ devices: FoundDevice[] }>("devices.discover")).devices;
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
