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
  // Discovery runs on its own while the list is shown, so the specs never click a button. An earlier spec may leave the
  // sim open: its row then reads Show.
  const row = page.getByRole("table", { name: "Devices" }).getByRole("row").filter({ hasText: "sim:analyzer" });
  await row.getByRole("button", { name: /^(Open|Show) sim:analyzer$/ }).click();
  await expect(page).toHaveURL(/#\/device\//);
}

/**
 * Shows the device panel when it is collapsed to its strip. The wait covers the moment the device screen is still reading
 * the open devices and shows neither yet.
 *
 * @param page the page to drive
 */
export async function showRail(page: Page): Promise<void> {
  const button = page.getByRole("button", { name: "Show the device rail" });
  await expect(page.locator(".rail").or(button).first()).toBeVisible();
  if (await button.isVisible()) {
    await button.click();
  }
}

/**
 * Opens a chip of a device card, so that a spec can touch its fields; a chip that is already open stays open, because
 * pressing its key again would close it. The rail shows first: it is hidden by default.
 *
 * @param page the page to drive
 * @param name the chip's label, e.g. "Frequency" or "Sweep"
 * @param scope the card the chips belong to; the page's when every device of the tab has one card
 */
export async function openGroup(page: Page, name: string, scope?: Locator): Promise<void> {
  await showRail(page);
  // A card of a device that is not the focused one is folded to its first line.
  if (scope !== undefined) {
    const unfold = scope.getByRole("button", { name: /^Expand / });
    await expect(scope).toBeVisible();
    if (await unfold.isVisible()) {
      await unfold.click();
    }
  }
  const key = (scope ?? page).getByRole("button", { name, exact: true });
  if ((await key.getAttribute("aria-expanded")) !== "true") {
    await key.click();
  }
}

/**
 * The value box and the unit column of one chip field: the box holds the mantissa, the unit column the unit.
 *
 * @param page the page to drive
 * @param name the field's accessible name, e.g. "Center"
 * @param scope the card the field belongs to
 *
 * @return the box's text and the unit column's text
 */
export async function boxOf(page: Page, name: string, scope?: Locator): Promise<{ value: string; unit: string }> {
  const row = (scope ?? page).locator(".prow").filter({ has: page.getByLabel(name, { exact: true }) }).first();
  // The value control is the row's `.box`: an input or a select carries its value, a read-only span its text.
  const value = await row
    .locator(".box")
    .first()
    .evaluate((el) => (el instanceof HTMLInputElement || el instanceof HTMLSelectElement ? el.value : (el.textContent ?? "")));
  return { value, unit: (await row.locator(".unitcol").first().textContent()) ?? "" };
}

/**
 * Picks the device of a tile from its device list: the button opens the popup, the option names the device. The option
 * is found by its address: devices of one plugin can share a display name.
 *
 * @param page the page to drive
 * @param index the tile's 1-based number
 * @param address the device's address in the popup
 */
export async function pickTileDevice(page: Page, index: number, address: string): Promise<void> {
  await page.keyboard.press("Escape"); // an open rail would cover the left tiles' buttons
  await page.getByRole("button", { name: `Device of tile ${index}`, exact: true }).click();
  await page.locator(`.devpop [role="option"][data-address="${address}"]`).click();
}

/** The card of the device rail that names an address. */
export const card = (page: Page, address: string): Locator => page.locator(`.card[data-address="${address}"]`);

/** The card the focused tile rings. */
export const ring = (page: Page): Locator => page.locator(".card.rung");

/**
 * Applies a layout preset from the top bar's Layout menu.
 *
 * @param page the page to drive
 * @param name the preset's label, e.g. "1" or "2 stacked"
 */
export async function applyPreset(page: Page, name: string): Promise<void> {
  await page.getByRole("button", { name: "Layout ▾" }).click();
  await page.getByRole("button", { name: `Preset ${name}`, exact: true }).click();
}

/**
 * Opens a tile's "⋯" menu, or its Export menu where the tile has room for one, and returns the entry of that name.
 *
 * @param page the page to drive
 * @param index the tile's 1-based number
 * @param name the entry's accessible name
 */
export async function tileEntry(page: Page, index: number, name: string | RegExp): Promise<Locator> {
  const tile = page.getByRole("region", { name: `Tile ${index}`, exact: true });
  const entry = tile.getByRole("button", { name });
  // An entry may come only with the device's schema or its first frame: the menus are tried until one has it.
  await expect(async () => {
    for (const menu of [`Export tile ${index}`, `More for tile ${index}`]) {
      const key = tile.getByRole("button", { name: menu, exact: true });
      if (!(await entry.isVisible()) && (await key.isVisible())) {
        await key.click();
      }
    }
    expect(await entry.isVisible()).toBe(true);
  }).toPass({ timeout: 10_000 });
  return entry;
}

/**
 * Opens the rows of the empty memory slots in the Traces section, where the line still hides them.
 *
 * @param page the page to drive
 */
export async function openMemories(page: Page): Promise<void> {
  const line = page.locator("[data-memories-empty] .shexpand");
  await expect(line.or(page.locator("[data-memory]")).first()).toBeVisible();
  if ((await line.count()) > 0 && (await line.getAttribute("aria-expanded")) !== "true") {
    await line.click();
  }
}

/**
 * Shows the waterfall: the "2 stacked" preset puts the trace over its waterfall.
 *
 * @param page the page to drive
 */
export async function showWaterfall(page: Page): Promise<void> {
  await applyPreset(page, "2 stacked");
}

/**
 * Hides the waterfall: the "1" preset leaves the single trace tile.
 *
 * @param page the page to drive
 */
export async function hideWaterfall(page: Page): Promise<void> {
  await applyPreset(page, "1");
}

/** Calls a protocol method through a fresh WebSocket of the page and returns its result. */
export async function rpc(page: Page, method: string, params: Record<string, unknown>): Promise<any> {
  return page.evaluate(
    ([name, args]) =>
      new Promise<any>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 2 } }));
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

/**
 * How far this run's ports sit from the default ones: runs that set RFBENCH_PORT at least 1000 apart keep every server
 * of their specs apart.
 */
const port_shift = Number(process.env.RFBENCH_PORT ?? 18080) - 18080;

/** A server of the spec's own, started and stopped (killed by its PID) by the spec; its sim devices start closed. */
export class OwnServer {
  private process: ChildProcess | null = null;
  readonly port: number;
  readonly base: string;

  /** @param port the spec's base port; each Playwright worker takes the next thousand of them, so workers of one spec keep separate ports */
  constructor(port = 18180) {
    this.port = port + port_shift + 1000 * Number(process.env.TEST_PARALLEL_INDEX ?? 0);
    this.base = `http://127.0.0.1:${this.port}`;
  }

  /**
   * Starts `rfb serve` on its port and waits until it says it listens; fails when it ends first, e.g. on a taken port.
   *
   * @param env variables added to the server's environment
   * @param options command line options added to `serve`
   */
  async start(env: Record<string, string> = {}, options: string[] = []): Promise<void> {
    const child = spawn(process.env.RFBENCH_RFB as string, ["serve", "--port", String(this.port), "--webui", process.env.RFBENCH_WEBUI_DIR as string, ...options], { stdio: ["ignore", "ignore", "pipe"], env: { ...process.env, ...env } });
    this.process = child;
    // Another server may answer on the port, so only this child's own line counts. The reading goes on after it: a
    // full pipe would block the server.
    let log = "";
    await new Promise<void>((resolve, reject) => {
      child.stderr!.on("data", (data) => {
        if (log !== "listening") {
          log += String(data);
          if (log.includes("listening on ")) {
            log = "listening";
            resolve();
          }
        }
      });
      child.once("error", reject);
      child.once("exit", (code) => reject(new Error(`the spec's own server ended with ${code} on port ${this.port}: ${log}`)));
    });
  }

  /** Stops the server and waits until its process has ended; fails when it had ended on its own. */
  async stop(): Promise<void> {
    const running = this.process;
    this.process = null;
    if (running === null) {
      return;
    }
    // An `exit` that has passed never fires again.
    if (running.exitCode !== null || running.signalCode !== null) {
      throw new Error(`the spec's own server had already ended: ${running.exitCode ?? running.signalCode}`);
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
      socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 2 } }));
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
 * Writes settings as a client of its own.
 *
 * @param server the spec's own server
 * @param device the device id
 * @param changes the changes
 */
export async function writeSettings(server: OwnServer, device: string, changes: [string, unknown][]): Promise<void> {
  await server.rpc("device.write", { device, changes });
}
