import { expect, type Locator, type Page } from "@playwright/test";
import { spawn, type ChildProcess } from "node:child_process";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).

/**
 * Opens the sim analyzer from the Devices screen and lands on its device screen.
 *
 * @param page the page to drive
 */
export async function openSim(page: Page): Promise<void> {
  await page.goto("/");
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the specs never click a button.
  // The discovered devices table only: an earlier spec may leave the sim open, and its "Open devices" row would
  // otherwise match the same filter and break the strict mode.
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
}

/**
 * Opens the sim analyzer and takes control of it.
 *
 * @param page the page to drive
 */
export async function openAndTakeControl(page: Page): Promise<void> {
  await openSim(page);
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
}

/**
 * Opens a softkey group (or the Details pane) of a device card, so that a spec can touch its fields; a group that is
 * already open stays open, because pressing its key again would close it.
 *
 * @param page the page to drive
 * @param name the key's label, e.g. "Frequency", "Sweep" or "Details"
 * @param scope the card the keys belong to; the page's when every device of the tab has one card
 */
export async function openGroup(page: Page, name: string, scope?: Locator): Promise<void> {
  const key = (scope ?? page).getByRole("button", { name, exact: true });
  if ((await key.getAttribute("aria-pressed")) !== "true") {
    await key.click();
  }
}

/** The card of the device rail that names an address. */
export const card = (page: Page, address: string): Locator => page.locator(`.card[data-address="${address}"]`);

/** The card the focused tile rings. */
export const ring = (page: Page): Locator => page.locator(".card.rung");

/**
 * Shows the waterfall: the "2 stacked" preset puts the trace over its waterfall.
 *
 * @param page the page to drive
 */
export async function showWaterfall(page: Page): Promise<void> {
  await page.getByRole("button", { name: "Preset 2 stacked" }).click();
}

/**
 * Hides the waterfall: the "1" preset leaves the single trace tile.
 *
 * @param page the page to drive
 */
export async function hideWaterfall(page: Page): Promise<void> {
  await page.getByRole("button", { name: "Preset 1", exact: true }).click();
}

/** Calls a protocol method through a fresh WebSocket of the page and returns its result. */
export async function rpc(page: Page, method: string, params: Record<string, unknown>): Promise<any> {
  return page.evaluate(
    ([name, args]) =>
      new Promise<any>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: name, params: args }));
          } else if (message.id === 2) {
            socket.close();
            resolve(message.result ?? message.error);
          }
        };
      }),
    [method, params] as [string, Record<string, unknown>],
  );
}

/** The port of the specs' own servers: the shared server's port plus 100, clear of the ports of server/tests/ut_rfb.cpp. */
export const own_port = Number(process.env.RFBENCH_PORT ?? 18080) + 100;

/** A server of the spec's own, started and stopped (killed by its PID) by the spec; its sim devices start closed. */
export class OwnServer {
  private process: ChildProcess | null = null;
  readonly port: number;
  readonly base: string;

  /** @param port the spec's base port; each Playwright worker takes the next thousand of them, so workers of one spec keep separate ports */
  constructor(port = own_port) {
    this.port = port + 1000 * Number(process.env.TEST_PARALLEL_INDEX ?? 0);
    this.base = `http://127.0.0.1:${this.port}`;
  }

  /** Starts `rfb serve` on its port and waits until it answers. */
  async start(): Promise<void> {
    this.process = spawn(process.env.RFBENCH_RFB as string, ["serve", "--port", String(this.port), "--webui", process.env.RFBENCH_WEBUI_DIR as string], { stdio: "ignore" });
    for (let attempt = 0; attempt < 100; ++attempt) {
      try {
        if ((await fetch(this.base)).ok) {
          return;
        }
      } catch {
        // not listening yet
      }
      await new Promise((resolve) => setTimeout(resolve, 100));
    }
    throw new Error("the spec's own server did not start");
  }

  /** Stops the server and waits until its process has ended. */
  async stop(): Promise<void> {
    const running = this.process;
    this.process = null;
    if (running === null) {
      return;
    }
    const ended = new Promise<void>((resolve) => running.once("exit", () => resolve()));
    running.kill("SIGTERM");
    await ended;
  }

  /**
   * One request over a WebSocket of its own, without a page; the devices it opens stay open.
   *
   * @param method the protocol method
   * @param params its params
   *
   * @return the result, or the error object
   */
  rpc(method: string, params: Record<string, unknown> = {}): Promise<any> {
    return new Promise((resolve, reject) => {
      const socket = new WebSocket(`ws://127.0.0.1:${this.port}/ws`);
      socket.onerror = () => reject(new Error("socket"));
      socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
      socket.onmessage = (event) => {
        const message = JSON.parse(String(event.data));
        if (message.id === 1) {
          socket.send(JSON.stringify({ id: 2, method, params }));
        } else if (message.id === 2) {
          socket.close();
          resolve(message.result ?? message.error);
        }
      };
    });
  }

  /**
   * Opens sim devices in the given order and returns their session ids.
   *
   * @param addresses the addresses
   *
   * @return the ids, in the same order
   */
  async open(...addresses: string[]): Promise<string[]> {
    const ids: string[] = [];
    for (const address of addresses) {
      ids.push((await this.rpc("device.open", { address })).device as string);
    }
    return ids;
  }
}

/**
 * Writes settings as a controller of its own: take control, write, and leave (which releases the control).
 *
 * @param server the spec's own server
 * @param device the device id
 * @param changes the changes
 */
export async function controlWrite(server: OwnServer, device: string, changes: [string, unknown][]): Promise<void> {
  await new Promise<void>((resolve, reject) => {
    const socket = new WebSocket(`ws://127.0.0.1:${server.port}/ws`);
    socket.onerror = () => reject(new Error("socket"));
    socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
    socket.onmessage = (event) => {
      const message = JSON.parse(String(event.data));
      if (message.id === 1) {
        socket.send(JSON.stringify({ id: 2, method: "device.take_control", params: { device } }));
      } else if (message.id === 2) {
        socket.send(JSON.stringify({ id: 3, method: "device.write", params: { device, changes } }));
      } else if (message.id === 3) {
        socket.close();
        resolve();
      }
    };
  });
}
