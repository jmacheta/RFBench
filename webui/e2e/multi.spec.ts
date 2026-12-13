import { expect, test as base, type Page } from "@playwright/test";
import { openGroup, OwnServer } from "./helpers";

// Several simulated devices at once (doc/webui.md#workspace): presets on each, mixed tabs, focus, control, Run/Stop,
// stale layouts after a server restart, the order of the lists and the "All devices" button. The specs run their own
// server so that the device ids are known (d1, d2, d3 in the order they are opened). Every test fails on a console
// error, a page error or an error banner.

const addresses = ["sim:analyzer", "sim:analyzer?seed=2", "sim:analyzer?seed=3"];
const server = new OwnServer();

const test = base.extend<{ problems: string[] }>({
  problems: [
    async ({ page }, use) => {
      const seen: string[] = [];
      page.on("console", (message) => {
        if (message.type() === "error") {
          seen.push(`console: ${message.text()}`);
        }
      });
      page.on("pageerror", (error) => seen.push(`page: ${error.message}`));
      await use(seen);
      expect(seen).toEqual([]);
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  // The page leaves first, so that its connection does not see the server go.
  await page.goto("about:blank");
  await server.stop();
});

const tiles = (page: Page) => page.locator("section.tile");
const barId = (page: Page) => page.locator(".device-topbar h2");
const preset = (page: Page, name: string) => page.getByRole("button", { name: `Preset ${name}`, exact: true }).click();
const alerts = (page: Page) => page.locator('[role="alert"]');

/** Points tile `index` (1-based) at a device address through its select. */
async function pointTile(page: Page, index: number, address: string): Promise<void> {
  await page.getByLabel(`Device of tile ${index}`).focus();
  await page.getByLabel(`Device of tile ${index}`).selectOption(address);
}

/** Opens the three sims and the page on the first one. */
async function openThree(page: Page): Promise<string[]> {
  const ids = await server.open(...addresses);
  await page.goto(`/#/device/${ids[0]}`);
  await expect(tiles(page)).toHaveCount(1);
  return ids;
}

/** The value of a parameter read through the protocol (the first id that ends in `name`). */
async function valueOf(device: string, name: string): Promise<unknown> {
  const { values } = await server.rpc("device.read", { device, ids: [], refresh: false });
  return values[Object.keys(values).find((id) => id === name || id.endsWith(`.${name}`)) as string];
}

/** The rows a waterfall tile (0-based among the waterfalls) has drawn. */
const rowsOf = async (page: Page, index: number): Promise<number> => Number((await page.locator('canvas[data-waterfall="spectrum"]').nth(index).getAttribute("data-rows")) ?? 0);

test("every preset builds its tiles on each of three devices and every trace draws", async ({ page }) => {
  const ids = await openThree(page);
  for (const [at, id] of ids.entries()) {
    await page.goto(`/#/device/${id}`);
    await expect(barId(page)).toHaveAttribute("title", id);
    for (const [name, count] of [["2 side by side", 2], ["2 stacked", 2], ["1+2", 3], ["2×2", 4], ["1", 1]] as const) {
      await preset(page, name);
      await expect(tiles(page)).toHaveCount(count);
      for (let tile = 1; tile <= count; ++tile) {
        await expect(page.getByLabel(`Device of tile ${tile}`)).toHaveValue(addresses[at]);
      }
      const plots = page.locator('[data-stream="spectrum"]');
      for (let plot = 0; plot < (await plots.count()); ++plot) {
        await expect(plots.nth(plot)).toHaveAttribute("data-x-min", /./);
      }
      await expect(alerts(page)).toHaveCount(0);
    }
  }
});

test("a mixed tab: focus by click and Alt+1..4, control per device, writes only to the focused device", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[2]);
  const owner = [ids[0], ids[1], ids[2], ids[0]];
  for (const [at, key] of ["Alt+1", "Alt+2", "Alt+3", "Alt+4"].entries()) {
    await page.keyboard.press(key);
    await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
    await expect(barId(page)).toHaveAttribute("title", owner[at]);
    await expect(page.locator("aside.sidebar")).toHaveAttribute("data-device", owner[at]);
  }
  for (const at of [2, 0, 1, 3]) {
    await tiles(page).nth(at).click({ position: { x: 40, y: 120 } });
    await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
    await expect(barId(page)).toHaveAttribute("title", owner[at]);
  }
  // Control of the second and third device; the first stays free.
  for (const [at, id] of [[1, ids[1]], [2, ids[2]]] as const) {
    await page.keyboard.press(`Alt+${at + 1}`);
    await page.getByRole("button", { name: "Take control" }).click();
    await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
    await expect(barId(page)).toHaveAttribute("title", id);
  }
  await expect(page.locator(".in-control")).toHaveCount(2);
  const centers = async () => Promise.all(ids.map((id) => valueOf(id, "center")));
  const before = await centers();
  // A write from the sidebar of tile 3 reaches the third device only.
  await page.keyboard.press("Alt+3");
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("123M");
  await center.press("Enter");
  await expect(center).toHaveValue("123 MHz");
  expect(await centers()).toEqual([before[0], before[1], 123e6]);
  // Tile 4 is the first device, which nobody controls here: the Take control button shows and nothing is written.
  await page.keyboard.press("Alt+4");
  await expect(page.getByRole("button", { name: "Take control" })).toBeVisible();
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Center", { exact: true })).toBeDisabled();
  expect(await centers()).toEqual([before[0], before[1], 123e6]);
  await page.keyboard.press("Alt+3");
  await page.getByRole("button", { name: "Release control" }).click();
  await expect(page.locator(".in-control")).toHaveCount(1);
  await expect(alerts(page)).toHaveCount(0);
});

test("Run/Stop and Single act on the focused device and keep the last frame drawn", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[1]);
  await pointTile(page, 4, addresses[0]);
  // Waterfalls: tile 2 (second device) and tile 4 (first device); traces: tiles 1 and 3.
  await page.keyboard.press("Alt+2");
  const stop = page.getByRole("button", { name: "Stop", exact: true });
  const run = page.getByRole("button", { name: "Run", exact: true });
  const single = page.getByRole("button", { name: "Single", exact: true });
  // Without control the buttons are disabled and say why.
  await expect(stop).toBeDisabled();
  await expect(single).toBeDisabled();
  await expect(page.locator(".device-topbar span[title*='Take control']")).toHaveCount(2);
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(stop).toBeEnabled();
  await expect.poll(() => rowsOf(page, 0)).toBeGreaterThan(3);
  await stop.click();
  await expect(run).toBeVisible();
  await expect(page.getByLabel("Current settings")).toContainText("armed");
  expect(await valueOf(ids[1], "continuous")).toBe(false);
  expect(await valueOf(ids[0], "continuous")).toBe(true);
  await page.screenshot({ path: "test-results/device-bar-run-stop-1920x1080.png", clip: { x: 0, y: 0, width: 1920, height: 330 } });
  // The frames of the stopped device stop; its tiles keep the last one drawn, not greyed; the other device runs on.
  await page.waitForTimeout(400);
  const frozen = await rowsOf(page, 0);
  const otherBefore = await rowsOf(page, 1);
  await page.waitForTimeout(1000);
  expect(await rowsOf(page, 0)).toBe(frozen);
  await expect.poll(() => rowsOf(page, 1)).toBeGreaterThan(otherBefore);
  await expect(page.locator('[data-stream="spectrum"]').first()).toHaveAttribute("data-stale", "false");
  await expect(page.locator('[data-stream="spectrum"]').first()).toHaveAttribute("data-x-min", /./);
  await expect(page.locator(".waterfall").first()).toHaveAttribute("data-stale", "false");
  // Single draws one more row and stays stopped.
  await single.click();
  await expect.poll(() => rowsOf(page, 0)).toBeGreaterThan(frozen);
  expect(await valueOf(ids[1], "continuous")).toBe(false);
  // The shortcut runs again.
  await page.keyboard.press("Alt+r");
  await expect(stop).toBeVisible();
  expect(await valueOf(ids[1], "continuous")).toBe(true);
  const resumed = await rowsOf(page, 0);
  await expect.poll(() => rowsOf(page, 0)).toBeGreaterThan(resumed + 2);
  // The Alt+R shortcut stops it once more, and Release control disables the buttons again.
  await page.keyboard.press("Alt+r");
  await expect(run).toBeVisible();
  await page.getByRole("button", { name: "Release control" }).click();
  await expect(run).toBeDisabled();
  await expect(alerts(page)).toHaveCount(0);
});

test("a device without the continuous parameter shows no Run/Stop and no Single", async ({ page }) => {
  await server.open(addresses[0]);
  await page.goto("/#/device/d1");
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
  await openGroup(page, "More");
  await page.getByLabel("Mode", { exact: true }).selectOption("iq");
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByRole("button", { name: "Stop", exact: true })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Run", exact: true })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Single", exact: true })).toHaveCount(0);
  await page.getByLabel("Mode", { exact: true }).selectOption("analyzer");
  await expect(page.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
});

test("maximize, restore and close tiles of a mixed tab, then reload", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[2]);
  await page.getByRole("button", { name: "Maximize tile 3" }).click();
  await expect(tiles(page)).toHaveCount(1);
  await expect(barId(page)).toHaveAttribute("title", ids[2]);
  await page.keyboard.press("Alt+m");
  await expect(tiles(page)).toHaveCount(4);
  await page.getByRole("button", { name: "Close tile 4" }).click();
  await expect(tiles(page)).toHaveCount(3);
  await page.reload();
  await expect(tiles(page)).toHaveCount(3);
  for (const [at, address] of addresses.entries()) {
    await expect(page.getByLabel(`Device of tile ${at + 1}`)).toHaveValue(address);
  }
  await page.keyboard.press("Alt+3");
  await expect(barId(page)).toHaveAttribute("title", ids[2]);
  await expect(alerts(page)).toHaveCount(0);
});

test("closing a device turns its tiles into not-open tiles; Open brings it back", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  await page.keyboard.press("Alt+2");
  await expect(barId(page)).toHaveAttribute("title", ids[1]);
  await server.rpc("device.close", { device: ids[1] });
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await expect(tiles(page).nth(1)).toContainText("is not open");
  await expect(alerts(page)).toHaveCount(0);
  // The focused tile's device is gone: the bar keeps only "All devices"; the other tile still draws.
  await expect(page.getByRole("button", { name: "All devices" })).toBeVisible();
  await expect(barId(page)).toHaveCount(0);
  await expect(page.locator('[data-stream="spectrum"]').first()).toHaveAttribute("data-x-min", /./);
  await page.reload();
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await page.screenshot({ path: "test-results/tile-not-open-1920x1080.png" });
  await tiles(page).nth(1).getByRole("button", { name: "Open" }).click();
  await expect(tiles(page).nth(1)).not.toHaveAttribute("data-device-open", "false");
  await page.keyboard.press("Alt+2");
  // The device has a new session id now, found by its address.
  await expect(barId(page)).toHaveAttribute("title", "d4");
  await expect(page.getByLabel("Device of tile 2")).toHaveValue(addresses[1]);
  await expect(alerts(page)).toHaveCount(0);
});

test("after a server restart the stored layout finds its devices by address, whatever their ids are", async ({ page }) => {
  const ids = await openThree(page);
  expect(ids).toEqual(["d1", "d2", "d3"]);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[2]);
  await page.getByRole("button", { name: "New tab" }).click();
  await preset(page, "2×2");
  await expect(page.getByRole("tab")).toHaveCount(2);
  const stored = await page.evaluate(() => localStorage.getItem("rfb:workspace"));
  // Leave the page, restart the server and open the devices in the reverse order: d1 now is the third address.
  await page.goto("about:blank");
  await server.stop();
  await server.start();
  const again = await server.open(...[...addresses].reverse());
  expect(again).toEqual(["d1", "d2", "d3"]);
  await page.goto(`${server.base}/#/device/d1`);
  await expect(barId(page)).toHaveAttribute("title", "d1");
  expect(await page.evaluate(() => localStorage.getItem("rfb:workspace"))).not.toBeNull();
  // The page's device is on the stored first tab, so no tab is added and that tab is shown.
  await expect(page.getByRole("tab")).toHaveCount(2);
  // The first tab of the stored layout shows the first and third address, wherever their ids moved.
  await page.getByRole("tab").first().click();
  await expect(page.getByLabel("Device of tile 1")).toHaveValue(addresses[0]);
  await expect(page.getByLabel("Device of tile 2")).toHaveValue(addresses[2]);
  await page.keyboard.press("Alt+1");
  await expect(barId(page)).toHaveAttribute("title", "d3");
  await page.keyboard.press("Alt+2");
  await expect(barId(page)).toHaveAttribute("title", "d1");
  await expect(alerts(page)).toHaveCount(0);
  expect(stored).not.toBeNull();
});

test("a server restart with no device open: the route says so, the list opens it, the layout comes back", async ({ page }) => {
  await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  await page.goto("about:blank");
  await server.stop();
  await server.start();
  // The old address of the page: no device d1 in this run.
  await page.goto(`${server.base}/#/device/d1`);
  await expect(page.getByText("Device d1 is not open")).toBeVisible();
  await expect(alerts(page)).toHaveCount(0);
  await page.getByRole("button", { name: "All devices" }).click();
  await expect(page).toHaveURL(/#\/$/);
  const row = page.getByRole("table").filter({ hasText: "Discovered devices" }).getByRole("row").filter({ hasText: "sim:analyzer" }).first();
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\/d1/);
  // The stored tab shows the opened device; the second address is not open and says so, with Open.
  await expect(page.getByLabel("Device of tile 1")).toHaveValue("sim:analyzer");
  await expect(tiles(page)).toHaveCount(2);
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await tiles(page).nth(1).getByRole("button", { name: "Open" }).click();
  await expect(tiles(page).nth(1)).not.toHaveAttribute("data-device-open", "false");
  await expect(alerts(page)).toHaveCount(0);
});

test("a version 1 layout with session ids is dropped without an error", async ({ page }) => {
  await server.open(addresses[0]);
  await page.goto("/");
  const tile = (device: string) => ({ t: "tile", id: "x", device, stream: "spectrum", view: "trace", settings: {} });
  await page.evaluate((text) => localStorage.setItem("rfb:workspace", text), JSON.stringify({ version: 1, active: 0, defaults: {}, tabs: [{ name: "", root: { t: "split", dir: "row", kids: [tile("d1"), tile("d2")], sizes: [1, 1] } }] }));
  await page.goto("/#/device/d1");
  await page.reload();
  await expect(tiles(page)).toHaveCount(1);
  await expect(page.getByLabel("Device of tile 1")).toHaveValue("sim:analyzer");
  expect(JSON.parse((await page.evaluate(() => localStorage.getItem("rfb:workspace"))) as string).version).toBe(2);
  await expect(alerts(page)).toHaveCount(0);
});

test("the discovery and open lists keep one order over several refreshes", async ({ page }) => {
  // Opened in reverse order of their addresses, so that the ids and the addresses disagree.
  await server.open(...[...addresses].reverse());
  const keyOf = (entry: { address: string; label: string }) => [entry.address.split(":")[0], entry.label, entry.address].join("\u0000");
  const found = ((await server.rpc("devices.discover")).devices as { address: string; label: string }[]).map(keyOf);
  expect(found).toEqual([...found].sort());
  const listed = ((await server.rpc("devices.list")).devices as { address: string; label: string }[]).map(keyOf);
  expect(listed).toEqual([...listed].sort());
  const discoveredRows = () => page.getByRole("table").filter({ hasText: "Discovered devices" }).locator("tbody tr .device-detail").allTextContents();
  const openRows = () => page.getByRole("table").filter({ hasText: "Open devices" }).locator("tbody tr .device-detail").allTextContents();
  await page.goto("/");
  await expect.poll(async () => (await discoveredRows()).length).toBeGreaterThan(0);
  const first = [await discoveredRows(), await openRows()];
  expect(first[1]).toEqual(addresses);
  for (let refresh = 0; refresh < 4; ++refresh) {
    // A reload, then two discovery rounds of the running page (discover_interval_ms is 2 s).
    await page.reload();
    await expect.poll(async () => (await discoveredRows()).length).toBeGreaterThan(0);
    expect([await discoveredRows(), await openRows()]).toEqual(first);
  }
  await page.waitForTimeout(4500);
  expect([await discoveredRows(), await openRows()]).toEqual(first);
});

test("the All devices button goes to the list and the device link comes back to the layout", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 stacked");
  const button = page.getByRole("button", { name: "All devices" });
  // Same keyboard behaviour as the other bar buttons: it takes the focus and Enter presses it.
  await button.focus();
  await expect(button).toBeFocused();
  await page.keyboard.press("Enter");
  await expect(page).toHaveURL(/#\/$/);
  await expect(page.getByRole("heading", { name: "Devices", exact: true })).toBeVisible();
  await page.getByRole("link", { name: "Simulated analyzer" }).first().click();
  await expect(page).toHaveURL(new RegExp(`#/device/${ids[0]}$`));
  await expect(tiles(page)).toHaveCount(2);
  await page.getByRole("button", { name: "All devices" }).click();
  await page.goBack();
  await expect(tiles(page)).toHaveCount(2);
  await expect(alerts(page)).toHaveCount(0);
});

test("the whole switching scenario three times in a row stays stable", async ({ page }) => {
  const ids = await openThree(page);
  for (let round = 0; round < 3; ++round) {
    await preset(page, "2×2");
    for (const [at, address] of [addresses[0], addresses[1], addresses[2], addresses[0]].entries()) {
      await pointTile(page, at + 1, address);
    }
    const owner = [ids[0], ids[1], ids[2], ids[0]];
    for (const at of [0, 1, 2, 3, 2, 1, 0]) {
      await page.keyboard.press(`Alt+${at + 1}`);
      await expect(barId(page)).toHaveAttribute("title", owner[at]);
      await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
    }
    for (const at of [1, 2, 0]) {
      await tiles(page).nth(at).click({ position: { x: 40, y: 120 } });
      await page.getByRole("button", { name: "Take control" }).click();
      await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
      await page.getByRole("button", { name: "Stop", exact: true }).click();
      await expect(page.getByRole("button", { name: "Run", exact: true })).toBeVisible();
      await page.getByRole("button", { name: "Run", exact: true }).click();
      await expect(page.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
      await page.getByRole("button", { name: "Release control" }).click();
      await expect(page.getByRole("button", { name: "Take control" })).toBeVisible();
    }
    await page.getByRole("button", { name: "Maximize tile 2" }).click();
    await expect(tiles(page)).toHaveCount(1);
    await page.getByRole("button", { name: "Restore tile 2" }).click();
    await expect(tiles(page)).toHaveCount(4);
    await preset(page, "1");
    await expect(tiles(page)).toHaveCount(1);
    await expect(alerts(page)).toHaveCount(0);
    // The next round starts from another device's route.
    await page.goto(`/#/device/${ids[(round + 1) % 3]}`);
    await expect(barId(page)).toHaveAttribute("title", ids[(round + 1) % 3]);
  }
});
