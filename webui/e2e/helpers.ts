import { expect, type Locator, type Page } from "@playwright/test";
import { spawn, type ChildProcess } from "node:child_process";

// Discovery may list real devices too: only the sim rows are asserted.

export async function openSim(page: Page): Promise<void> {
  await page.goto("/");
  // Discovery runs on its own while the list is shown. An earlier spec may leave the sim open: its row then reads Show.
  const row = page.getByRole("table", { name: "Devices" }).getByRole("row").filter({ hasText: "sim:analyzer" });
  await row.getByRole("button", { name: /^(Open|Show) sim:analyzer$/ }).click();
  await expect(page).toHaveURL(/#\/device\//);
}

/** The device screen may still be reading the open devices and show neither the rail nor its strip. */
export async function showRail(page: Page): Promise<void> {
  const button = page.getByRole("button", { name: "Show the device rail" });
  await expect(page.locator(".rail").or(button).first()).toBeVisible();
  if (await button.isVisible()) {
    await button.click();
  }
}

/** An open chip stays open: pressing its key again would close it. */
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

/** The box holds the mantissa, the unit column the unit. */
export async function boxOf(page: Page, name: string, scope?: Locator): Promise<{ value: string; unit: string }> {
  const row = (scope ?? page).locator(".prow").filter({ has: page.getByLabel(name, { exact: true }) }).first();
  // An input or a select carries its value, a read-only span its text.
  const value = await row
    .locator(".box")
    .first()
    .evaluate((el) => (el instanceof HTMLInputElement || el instanceof HTMLSelectElement ? el.value : (el.textContent ?? "")));
  return { value, unit: (await row.locator(".unitcol").first().textContent()) ?? "" };
}

/** By its address: devices of one plugin can share a display name. */
export async function pickTileDevice(page: Page, index: number, address: string): Promise<void> {
  await page.keyboard.press("Escape"); // an open rail would cover the left tiles' buttons
  await page.getByRole("button", { name: `Device of tile ${index}`, exact: true }).click();
  await page.locator(`.devlist .popup button[data-address="${address}"]`).click();
}

export const card = (page: Page, address: string): Locator => page.locator(`.card[data-address="${address}"]`);

export const ring = (page: Page): Locator => page.locator(".card.rung");

export async function applyPreset(page: Page, name: string): Promise<void> {
  await page.getByRole("button", { name: "Layout ▾" }).click();
  await page.getByRole("button", { name: `Preset ${name}`, exact: true }).click();
}

/** From its "⋯" menu, or its Export menu where the tile has room for one. */
export async function tileEntry(page: Page, index: number, name: string | RegExp): Promise<Locator> {
  const tile = page.getByRole("region", { name: `Tile ${index}`, exact: true });
  const entry = tile.getByRole("button", { name });
  // An entry may come only with the device's schema or its first frame.
  await expect(async () => {
    for (const menu of [`Export tile ${index}`, `More for tile ${index}`]) {
      const key = tile.getByRole("button", { name: menu, exact: true });
      if (!(await entry.isVisible()) && (await key.isVisible())) {
        await key.click();
      }
    }
    expect(await entry.isVisible()).toBe(true);
  }).toPass();
  return entry;
}

export async function showWaterfall(page: Page): Promise<void> {
  await applyPreset(page, "2 stacked");
}

export async function hideWaterfall(page: Page): Promise<void> {
  await applyPreset(page, "1");
}

export async function rpc(page: Page, method: string, params: Record<string, unknown>): Promise<any> {
  return page.evaluate(
    ([name, args]) =>
      new Promise<any>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { protocol: 2 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: name, params: args }));
          } else if (message.id === 2) {
            socket.close();
            if (message.error !== undefined) {
              reject(new Error(`${name}: ${message.error.code} ${message.error.message}`));
            }
            resolve(message.result);
          }
        };
      }),
    [method, params] as [string, Record<string, unknown>],
  );
}

/** Runs that set RFBENCH_PORT at least 1000 apart keep every server of their specs apart. */
const port_shift = Number(process.env.RFBENCH_PORT ?? 18080) - 18080;

/** Its sim devices start closed. */
export class OwnServer {
  private process: ChildProcess | null = null;
  readonly port: number;
  readonly base: string;

  /** Each Playwright worker takes the next thousand, so workers of one spec keep separate ports. */
  constructor(port = 18180) {
    this.port = port + port_shift + 1000 * Number(process.env.TEST_PARALLEL_INDEX ?? 0);
    this.base = `http://127.0.0.1:${this.port}`;
  }

  /** Fails when the server ends first, e.g. on a taken port. */
  async start(env: Record<string, string> = {}, options: string[] = []): Promise<void> {
    const child = spawn(process.env.RFBENCH_RFB as string, ["serve", "--port", String(this.port), "--webui", process.env.RFBENCH_WEBUI_DIR as string, ...options], { stdio: ["ignore", "ignore", "pipe"], env: { ...process.env, ...env } });
    this.process = child;
    // Another server may answer on the port, so only this child's own line counts. The reading goes on after it: a full pipe
    // would block the server.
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

  /** Fails when it had ended on its own. */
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

  /** Over a WebSocket of its own; the devices it opens stay open. A refusal is thrown. */
  rpc(method: string, params: Record<string, unknown> = {}): Promise<any> {
    return new Promise((resolve, reject) => {
      const socket = new WebSocket(`ws://127.0.0.1:${this.port}/ws`);
      socket.onerror = () => reject(new Error("socket"));
      socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { protocol: 2 } }));
      socket.onmessage = (event) => {
        const message = JSON.parse(String(event.data));
        if (message.id === 1) {
          socket.send(JSON.stringify({ id: 2, method, params }));
        } else if (message.id === 2) {
          socket.close();
          if (message.error !== undefined) {
            reject(new Error(`${method}: ${message.error.code} ${message.error.message}`));
          }
          resolve(message.result);
        }
      };
    });
  }

  /** Returns their session ids, in the same order. */
  async open(...addresses: string[]): Promise<string[]> {
    const ids: string[] = [];
    for (const address of addresses) {
      ids.push((await this.rpc("device.open", { address })).device as string);
    }
    return ids;
  }
}

/** As a client of its own. */
export async function writeSettings(server: OwnServer, device: string, changes: [string, unknown][]): Promise<void> {
  await server.rpc("device.write", { device, changes });
}

/** The limit states whose colour shows around a canvas pixel of a plot (`.plot-canvas`). */
export const limitColorsAt = (plot: Locator, at: { x: number; y: number }): Promise<string[]> =>
  plot.locator("canvas").first().evaluate((canvas: HTMLCanvasElement, { x, y }) => {
    const data = canvas.getContext("2d")!.getImageData(Math.round(x) - 10, Math.round(y) - 3, 21, 7).data;
    const style = getComputedStyle(document.documentElement);
    return ["pass", "close", "fail", "none"].filter((state) => {
      const hex = style.getPropertyValue(`--limit-${state}`).trim();
      const want = [1, 3, 5].map((from) => parseInt(hex.slice(from, from + 2), 16));
      let count = 0;
      for (let pixel = 0; pixel < data.length; pixel += 4) {
        count += want.every((value, channel) => Math.abs(data[pixel + channel] - value) < 24) ? 1 : 0;
      }
      return count >= 6;
    });
  }, at);

/** The canvas pixel of a point of the plot; x in the plot's unit. */
export async function pixelOf(plot: Locator, x: number, y: number): Promise<{ x: number; y: number }> {
  let at = { x: NaN, y: NaN };
  // Read at once, and again while a plot just built has no range yet.
  await expect
    .poll(async () => {
      at = await plot.evaluate((element, [px, py]) => {
        const [left, right, bottom, top] = ["x-min", "x-max", "y-min", "y-max"].map((name) => parseFloat(element.getAttribute(`data-${name}`) ?? ""));
        const over = element.querySelector<HTMLElement>(".u-over");
        return over === null
          ? { x: NaN, y: NaN }
          : { x: over.offsetLeft + (over.clientWidth * (px - left)) / (right - left), y: over.offsetTop + (over.clientHeight * (top - py)) / (top - bottom) };
      }, [x, y]);
      return Number.isFinite(at.x) && Number.isFinite(at.y);
    })
    .toBe(true);
  return at;
}
