/** The other devices with a generator, for the dialogs that drive one. Only the chosen one gets a session. */

import { listDevices, openDevicesOf, type OpenDevice } from "./devices";
import type { DeviceSession, SessionPool } from "./session.svelte";

export class Generators {
  list = $state.raw<OpenDevice[]>([]);
  chosen = $state.raw<DeviceSession | null>(null);
  private wanted = false;

  async open(session: DeviceSession): Promise<void> {
    this.wanted = true;
    const devices = openDevicesOf(await listDevices(session.client));
    if (this.wanted) {
      this.list = devices.filter((entry) => entry.generator && entry.id !== session.deviceId);
    }
  }

  /** "" or a text that is no listed device: none. */
  use(id: string, pool: SessionPool): void {
    this.chosen = this.list.some((entry) => entry.id === id) ? pool.acquire(id) : null;
  }

  close(): void {
    this.wanted = false;
    this.list = [];
    this.chosen = null;
  }
}
