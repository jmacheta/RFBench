/** The other devices with a generator, for the dialogs that drive one. */

import type { DeviceSession, SessionPool } from "./session.svelte";

export class Generators {
  private others = $state.raw<DeviceSession[]>([]);
  private wanted = false;
  readonly list = $derived(this.others.filter((other) => other.jobs.generator === true));

  /** Opens the sessions of every other open device. */
  async open(session: DeviceSession, pool: SessionPool): Promise<void> {
    this.wanted = true;
    const { devices } = await session.client.request<{ devices: { device: string }[] }>("devices.list");
    if (this.wanted) {
      this.others = devices.filter((entry) => entry.device !== session.deviceId).map((entry) => pool.acquire(entry.device));
    }
  }

  close(): void {
    this.wanted = false;
    this.others = [];
  }
}
