import { expect, test, type Page } from "@playwright/test";
import { openGroup, openSim } from "./helpers";

// Control per device session (doc/webui.md#workspace): the top bar and the sidebar act on the focused tile's device.
// Every wait stays within 10 s (playwright.config.ts).

test.use({ viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);

const tiles = (page: Page) => page.locator("section.tile");

/** Calls a protocol method through a fresh WebSocket of the page and returns its result. */
async function rpc(page: Page, method: string, params: Record<string, unknown>): Promise<any> {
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

/** The value of the RBW read through the protocol. */
async function rbwOf(page: Page, device: string): Promise<unknown> {
  const { values } = await rpc(page, "device.read", { device, ids: [], refresh: false });
  return values[Object.keys(values).find((id) => /(^|\.)rbw$/.test(id)) as string];
}

/** The id of the device the top bar names. */
const barDevice = (page: Page) => page.locator(".device-topbar h2").getAttribute("title");

/** Turns RBW auto off and writes an RBW from the sidebar. */
async function writeRbw(page: Page, text: string): Promise<void> {
  await openGroup(page, "Bandwidth");
  const auto = page.getByLabel("RBW auto");
  if (await auto.isChecked()) {
    await auto.click();
  }
  const rbw = page.getByLabel("RBW", { exact: true });
  await rbw.fill(text);
  await rbw.press("Enter");
}

test("two tiles of one device: take control, write RBW from the sidebar, both tiles follow", async ({ page }) => {
  await openSim(page);
  await page.getByRole("button", { name: "Preset 2 side by side" }).click();
  await expect(tiles(page)).toHaveCount(2);
  await tiles(page).nth(1).click();
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
  await expect(page.locator(".in-control")).toHaveCount(2);
  await writeRbw(page, "3000");
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
  await tiles(page).nth(0).click();
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
  // RBW auto goes back on: the sim is shared with the other specs.
  await page.getByLabel("RBW auto").click();
  await expect(page.getByLabel("RBW auto")).toBeChecked();
  await page.getByRole("button", { name: "Release control" }).click();
  await expect(page.locator(".in-control")).toHaveCount(0);
});

test("a mixed tab: control follows the focused tile's device", async ({ page }) => {
  await openSim(page);
  const first = (await barDevice(page)) as string;
  const second = (await rpc(page, "device.open", { address: "sim:analyzer?seed=2" })).device as string;
  try {
    await page.getByRole("button", { name: "Preset 2 side by side" }).click();
    await page.getByLabel("Device of tile 2").focus();
    await page.getByLabel("Device of tile 2").selectOption(second);
    await expect(page.getByLabel("View of tile 2")).toHaveValue("spectrum|waterfall");
    await tiles(page).nth(1).click();
    await expect(page.locator(".device-topbar h2")).toHaveAttribute("title", second);
    await page.getByRole("button", { name: "Take control" }).click();
    await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
    await expect(page.locator("aside.sidebar")).toHaveAttribute("data-device", second);
    await expect(tiles(page).nth(1)).toHaveAttribute("data-focused", "true");
    await expect(tiles(page).nth(1).locator(".in-control")).toHaveCount(1);
    await expect(tiles(page).nth(0).locator(".in-control")).toHaveCount(0);
    const before = await rbwOf(page, first);
    await writeRbw(page, "3000");
    await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
    expect(await rbwOf(page, second)).toBe(3000);
    expect(await rbwOf(page, first)).toBe(before);
    await page.screenshot({ path: "test-results/control-tile2-in-control-1920x1080.png" });
    await page.getByRole("button", { name: "Frequency", exact: true }).click();
    await page.screenshot({ path: "test-results/control-tile2-frequency-1920x1080.png" });
    await tiles(page).nth(0).click();
    await expect(page.locator(".device-topbar h2")).toHaveAttribute("title", first);
    await expect(page.locator("aside.sidebar")).toHaveAttribute("data-device", first);
    await expect(page.getByRole("button", { name: "Take control" })).toBeVisible();
    await page.keyboard.press("Alt+2");
    await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
    await page.getByRole("button", { name: "Release control" }).click();
  } finally {
    await rpc(page, "device.close", { device: second });
  }
});
