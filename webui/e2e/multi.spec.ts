import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { applyPreset, card, openGroup, pickTileDevice, ring, showRail, OwnServer } from "./helpers";

// Several simulated devices at once: the rail's one card per device of the tab, presets on each, mixed tabs, the ring
// that follows the focus, control per card, Run/Stop, stale layouts after a server restart, the order of the lists and
// the "All devices" button. The rail is hidden by default and a tile press hides it again, so the specs show it (☰)
// before they touch a card. The specs run their own server so that the device ids are known: sim:analyzer takes its
// serial (sim_sim-1), the other addresses the sim plugin's counter ids (sim_1, sim_2 in the order they are opened).
// Every test fails on a console error, a page error or an error banner.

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
      await expect(page.locator('[role="alert"]')).toHaveCount(0);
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
/** The device cards of the rail, without its General card. */
const cards = (page: Page) => page.locator(".card:not(.general)");
const preset = applyPreset;
const alerts = (page: Page) => page.locator('[role="alert"]');

/** The device list button of a tile; its `data-address` names the device the tile points at. */
const deviceButton = (page: Page, index: number): Locator => page.getByRole("button", { name: `Device of tile ${index}`, exact: true });

/** Points tile `index` (1-based) at a device address through its device list. */
async function pointTile(page: Page, index: number, address: string): Promise<void> {
  await pickTileDevice(page, index, address);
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
    await showRail(page);
    await expect(card(page, addresses[at])).toHaveAttribute("data-device", id);
    await expect(ring(page)).toHaveAttribute("data-device", id);
    for (const [name, count] of [["2 side by side", 2], ["2 stacked", 2], ["1+2", 3], ["2×2", 4], ["1", 1]] as const) {
      await preset(page, name);
      await expect(tiles(page)).toHaveCount(count);
      for (let tile = 1; tile <= count; ++tile) {
        await expect(deviceButton(page, tile)).toHaveAttribute("data-address", addresses[at]);
      }
      const plots = page.locator('[data-stream="spectrum"]');
      for (let plot = 0; plot < (await plots.count()); ++plot) {
        await expect(plots.nth(plot)).toHaveAttribute("data-x-min", /./);
      }
      await expect(alerts(page)).toHaveCount(0);
    }
  }
});

test("every open device has a card, also one no tile shows, and each folds on its own", async ({ page }) => {
  const ids = await openThree(page);
  await showRail(page);
  await expect(cards(page)).toHaveCount(3);
  for (const [at, id] of ids.entries()) {
    await expect(cards(page).nth(at)).toHaveAttribute("data-device", id);
  }
  // The focused tile's device is the ringed one; the card of a device without a tile controls it all the same.
  await expect(page.locator(".card.rung")).toHaveAttribute("data-device", ids[0]);
  await card(page, addresses[2]).getByRole("button", { name: "Take control" }).click();
  await openGroup(page, "Frequency", card(page, addresses[2]));
  await openGroup(page, "Frequency", card(page, addresses[1]));
  await expect(card(page, addresses[1]).getByLabel("Center", { exact: true })).toBeVisible();
  await expect(card(page, addresses[2]).getByLabel("Center", { exact: true })).toBeVisible();
  await card(page, addresses[2]).getByRole("button", { name: /^Collapse/ }).click();
  await expect(card(page, addresses[2]).getByLabel("Center", { exact: true })).toHaveCount(0);
  await page.reload();
  await showRail(page);
  await expect(card(page, addresses[2]).getByRole("button", { name: /^Expand/ })).toBeVisible();
  await expect(card(page, addresses[1]).getByRole("button", { name: /^Collapse/ })).toBeVisible();
  await expect(alerts(page)).toHaveCount(0);
});

test("the device popup closes on Escape and returns the focus to the list button", async ({ page }) => {
  const [id] = await server.open(addresses[0]);
  await page.goto(`/#/device/${id}`);
  const button = deviceButton(page, 1);
  await button.click();
  await expect(page.locator(".devpop")).toHaveCount(1);
  await page.keyboard.press("Tab"); // into the popup's options
  await expect(page.getByRole("option").first()).toBeFocused();
  await page.keyboard.press("Escape");
  await expect(page.locator(".devpop")).toHaveCount(0);
  await expect(button).toBeFocused();
  await expect(alerts(page)).toHaveCount(0);
});

test("a write in card B reaches only device B", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  const before = await valueOf(ids[0], "center");
  await showRail(page); // the tile press hid the rail; the card lives in it
  await card(page, addresses[1]).getByRole("button", { name: "Take control" }).click();
  await openGroup(page, "Frequency", card(page, addresses[1]));
  const center = card(page, addresses[1]).getByLabel("Center", { exact: true });
  await center.fill("77M");
  await center.press("Enter");
  await expect(center).toHaveValue("77");
  await expect.poll(() => valueOf(ids[1], "center")).toBe(77e6);
  expect(await valueOf(ids[0], "center")).toBe(before);
  await expect(alerts(page)).toHaveCount(0);
});

test("control per card: the taken card writes, the other stays read-only", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  const free = card(page, addresses[0]);
  const held = card(page, addresses[1]);
  await openGroup(page, "Frequency", free);
  await openGroup(page, "Frequency", held);
  await expect(free.getByLabel("Center", { exact: true })).toBeDisabled();
  await expect(held.getByLabel("Center", { exact: true })).toBeDisabled();
  await held.getByRole("button", { name: "Take control" }).click();
  await expect(held.getByRole("button", { name: "Release control" })).toBeVisible();
  await expect(held.getByLabel("Center", { exact: true })).toBeEnabled();
  await expect(free.getByLabel("Center", { exact: true })).toBeDisabled();
  await held.getByRole("button", { name: "Release control" }).click();
  await expect(free.getByRole("button", { name: "Take control" })).toBeVisible();
  await expect(alerts(page)).toHaveCount(0);
});

test("the ring follows the focused tile", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  // Pointing tile 2 focused it, so the ring sits on its card from the start.
  await pointTile(page, 2, addresses[1]);
  await showRail(page);
  await expect(ring(page)).toHaveAttribute("data-device", ids[1]);
  await page.keyboard.press("Alt+1"); // the keyboard does not hide the rail
  await expect(ring(page)).toHaveAttribute("data-device", ids[0]);
  await tiles(page).nth(1).click({ position: { x: 40, y: 120 } });
  await showRail(page); // the tile press hid the rail
  await expect(ring(page)).toHaveAttribute("data-device", ids[1]);
  await page.keyboard.press("Alt+2");
  await page.keyboard.press("Alt+1");
  await expect(ring(page)).toHaveAttribute("data-device", ids[0]);
  await expect(tiles(page).nth(0)).toHaveAttribute("data-focused", "true");
});

test("a mixed tab: focus by click and Alt+1..4, control per device, writes only to the focused device", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[2]);
  await showRail(page);
  await expect(cards(page)).toHaveCount(3);
  for (const [at, key] of ["Alt+1", "Alt+2", "Alt+3", "Alt+4"].entries()) {
    await page.keyboard.press(key);
    await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
    await expect(ring(page)).toHaveAttribute("data-address", addresses[at % 3]);
  }
  for (const at of [2, 0, 1, 3]) {
    await page.keyboard.press("Escape"); // the rail stands aside: its overlay covers the left tiles
    await tiles(page).nth(at).click({ position: { x: 40, y: 120 } });
    await showRail(page); // the tile press hid the rail
    await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
    await expect(ring(page)).toHaveAttribute("data-address", addresses[at % 3]);
  }
  // Control of the second and third device; the first stays free.
  for (const at of [1, 2]) {
    await card(page, addresses[at]).getByRole("button", { name: "Take control" }).click();
    await expect(card(page, addresses[at]).getByRole("button", { name: "Release control" })).toBeVisible();
  }
  await expect(page.locator("section.tile .in-control")).toHaveCount(2);
  const centers = async () => Promise.all(ids.map((id) => valueOf(id, "center")));
  const before = await centers();
  // A write from the card of tile 3 reaches the third device only.
  await openGroup(page, "Frequency", card(page, addresses[2]));
  const center = card(page, addresses[2]).getByLabel("Center", { exact: true });
  await center.fill("123M");
  await center.press("Enter");
  await expect(center).toHaveValue("123");
  await expect.poll(() => centers()).toEqual([before[0], before[1], 123e6]);
  // The first device's card is free: nobody controls it and its fields stay disabled.
  await openGroup(page, "Frequency", card(page, addresses[0]));
  await expect(card(page, addresses[0]).getByLabel("Center", { exact: true })).toBeDisabled();
  expect(await centers()).toEqual([before[0], before[1], 123e6]);
  await card(page, addresses[2]).getByRole("button", { name: "Release control" }).click();
  await expect(page.locator("section.tile .in-control")).toHaveCount(1);
  await expect(alerts(page)).toHaveCount(0);
});

test("Run/Stop and Single act per card and keep the last frame drawn", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[1]);
  await pointTile(page, 4, addresses[0]);
  // Waterfalls: tile 2 (second device) and tile 4 (first device); traces: tiles 1 and 3.
  await showRail(page); // the tile presses hid the rail; the card lives in it
  const held = card(page, addresses[1]);
  const stop = held.getByRole("button", { name: "Stop", exact: true });
  const run = held.getByRole("button", { name: "Run", exact: true });
  const single = held.getByRole("button", { name: "Single" });
  // Without control the buttons are disabled and say why.
  await expect(stop).toBeDisabled();
  await expect(single).toBeDisabled();
  await expect(held.locator("span[title*='Take control']")).toHaveCount(2);
  await held.getByRole("button", { name: "Take control" }).click();
  await expect(stop).toBeEnabled();
  await expect.poll(() => rowsOf(page, 0)).toBeGreaterThan(3);
  await stop.click();
  await expect(run).toBeVisible();
  await expect(held.locator(".chip", { hasText: "armed" })).toBeVisible();
  await expect.poll(() => valueOf(ids[1], "continuous")).toBe(false);
  expect(await valueOf(ids[0], "continuous")).toBe(true);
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
  // The shortcut runs again on the focused device: tile 2 is the second device's.
  await page.keyboard.press("Alt+2");
  await page.keyboard.press("Alt+r");
  await expect(stop).toBeVisible();
  await expect.poll(() => valueOf(ids[1], "continuous")).toBe(true);
  const resumed = await rowsOf(page, 0);
  await expect.poll(() => rowsOf(page, 0)).toBeGreaterThan(resumed + 2);
  // The Alt+R shortcut stops it once more, and Release control disables the buttons again.
  await page.keyboard.press("Alt+r");
  await expect(run).toBeVisible();
  await held.getByRole("button", { name: "Release control" }).click();
  await expect(run).toBeDisabled();
  await expect(alerts(page)).toHaveCount(0);
});

test("a device without the continuous parameter shows no Run/Stop and no Single", async ({ page }) => {
  const [id] = await server.open(addresses[0]);
  await page.goto(`/#/device/${id}`);
  await showRail(page);
  await card(page, addresses[0]).getByRole("button", { name: "Take control" }).click();
  await expect(card(page, addresses[0]).getByRole("button", { name: "Stop", exact: true })).toBeVisible();
  await openGroup(page, "Setup");
  await page.getByLabel("Mode", { exact: true }).selectOption("iq");
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByRole("button", { name: "Stop", exact: true })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Run", exact: true })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Single", exact: true })).toHaveCount(0);
  await expect(page.locator(".chip", { hasText: "streaming" })).toBeVisible();
  await page.getByLabel("Mode", { exact: true }).selectOption("analyzer");
  await expect(card(page, addresses[0]).getByRole("button", { name: "Stop", exact: true })).toBeVisible();
});

test("maximize, restore and close tiles of a mixed tab, then reload", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2×2");
  await pointTile(page, 2, addresses[1]);
  await pointTile(page, 3, addresses[2]);
  await page.getByRole("button", { name: "Maximize tile 3" }).click();
  await expect(tiles(page)).toHaveCount(1);
  await showRail(page);
  await expect(ring(page)).toHaveAttribute("data-device", ids[2]);
  await page.keyboard.press("Alt+m");
  await expect(tiles(page)).toHaveCount(4);
  await page.getByRole("button", { name: "Close tile 4" }).click();
  await expect(tiles(page)).toHaveCount(3);
  await page.reload();
  await expect(tiles(page)).toHaveCount(3);
  for (const [at, address] of addresses.entries()) {
    await expect(deviceButton(page, at + 1)).toHaveAttribute("data-address", address);
  }
  await page.keyboard.press("Alt+3");
  await showRail(page); // the rail hides again after a reload: it keeps no state
  await expect(ring(page)).toHaveAttribute("data-device", ids[2]);
  await expect(alerts(page)).toHaveCount(0);
});

test("closing a device turns its tiles into not-open tiles; Open brings it back", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  await page.keyboard.press("Alt+2");
  await showRail(page);
  await expect(ring(page)).toHaveAttribute("data-device", ids[1]);
  await server.rpc("device.close", { device: ids[1] });
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await expect(tiles(page).nth(1)).toContainText("is not open");
  // The card of the closed device keeps its place with only its name and an Open button, and the ring follows it.
  await expect(card(page, addresses[1]).getByRole("button", { name: "Open" })).toBeVisible();
  await expect(card(page, addresses[1]).getByRole("button", { name: "Take control" })).toHaveCount(0);
  await expect(ring(page)).toHaveAttribute("data-address", addresses[1]);
  await expect(page.getByRole("button", { name: "All devices" })).toBeVisible();
  await expect(page.locator('[data-stream="spectrum"]').first()).toHaveAttribute("data-x-min", /./);
  await page.reload();
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await page.screenshot({ path: "test-results/tile-not-open-1920x1080.png" });
  await showRail(page); // the rail hides again after a reload
  await card(page, addresses[1]).getByRole("button", { name: "Open" }).click();
  await expect(tiles(page).nth(1)).not.toHaveAttribute("data-device-open", "false");
  await page.keyboard.press("Alt+2");
  // The device has a new session id now (the counter never repeats a number), found by its address.
  const listed = await server.rpc("devices.list");
  const reopened = (listed.devices as { address: string; device: string }[]).find((entry) => entry.address === addresses[1])?.device;
  await expect(ring(page)).toHaveAttribute("data-device", reopened ?? "");
  await expect(deviceButton(page, 2)).toHaveAttribute("data-address", addresses[1]);
  await expect(alerts(page)).toHaveCount(0);
});

test("after a server restart the stored layout finds its devices by address, whatever their ids are", async ({ page }) => {
  const ids = await openThree(page);
  expect(ids).toEqual(["sim_sim-1", "sim_1", "sim_2"]); // the serial of sim:analyzer is known without a discovery round
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[2]);
  await page.getByRole("button", { name: "New tab" }).click();
  await preset(page, "2×2");
  await expect(page.getByRole("tab")).toHaveCount(2);
  const stored = await page.evaluate(() => localStorage.getItem("rfb:workspace"));
  // Leave the page, restart the server and open the devices in the reverse order: sim_1 now is the third address, and the sim:analyzer id stays by its serial.
  await page.goto("about:blank");
  await server.stop();
  await server.start();
  const again = await server.open(...[...addresses].reverse());
  expect(again).toEqual(["sim_1", "sim_2", "sim_sim-1"]);
  await page.goto(`${server.base}/#/device/${again[0]}`);
  await showRail(page);
  await expect(ring(page)).toHaveAttribute("data-device", again[0]);
  expect(await page.evaluate(() => localStorage.getItem("rfb:workspace"))).not.toBeNull();
  // The page's device is on the stored first tab, so no tab is added and that tab is shown.
  await expect(page.getByRole("tab")).toHaveCount(2);
  // The first tab of the stored layout shows the first and third address, wherever their ids moved. The rail stands
  // aside first: its overlay covers the tab's left end.
  await page.keyboard.press("Escape");
  await page.getByRole("tab").first().click();
  await expect(deviceButton(page, 1)).toHaveAttribute("data-address", addresses[0]);
  await expect(deviceButton(page, 2)).toHaveAttribute("data-address", addresses[2]);
  await showRail(page); // the tab press hid the rail; the ring shows on its cards
  await page.keyboard.press("Alt+1");
  await expect(ring(page)).toHaveAttribute("data-device", again[2]);
  await page.keyboard.press("Alt+2");
  await expect(ring(page)).toHaveAttribute("data-device", again[0]);
  await expect(alerts(page)).toHaveCount(0);
  expect(stored).not.toBeNull();
});

test("a server restart with no device open: the route says so, the list opens it, the layout comes back", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  await page.goto("about:blank");
  await server.stop();
  await server.start();
  // The old id of the page: no device with it in this run.
  await page.goto(`${server.base}/#/device/${ids[0]}`);
  await expect(page.getByText(`Device ${ids[0]} is not open`)).toBeVisible();
  await expect(alerts(page)).toHaveCount(0);
  await page.getByRole("button", { name: "All devices" }).click();
  await expect(page).toHaveURL(/#\/$/);
  const row = page.getByRole("table").filter({ hasText: "Discovered devices" }).getByRole("row").filter({ hasText: "sim:analyzer" }).first();
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  // The list ran a discovery, so the device's id carries its serial.
  await expect(page).toHaveURL(/#\/device\/sim_sim-1/);
  // The stored tab shows the opened device; the second address is not open and says so, with Open.
  await expect(deviceButton(page, 1)).toHaveAttribute("data-address", addresses[0]);
  await expect(tiles(page)).toHaveCount(2);
  await expect(tiles(page).nth(1)).toHaveAttribute("data-device-open", "false");
  await showRail(page);
  await card(page, addresses[1]).getByRole("button", { name: "Open" }).click();
  await expect(tiles(page).nth(1)).not.toHaveAttribute("data-device-open", "false");
  await expect(alerts(page)).toHaveCount(0);
});

test("a version 1 layout with session ids is dropped without an error", async ({ page }) => {
  const [id] = await server.open(addresses[0]);
  await page.goto("/");
  const tile = (device: string) => ({ t: "tile", id: "x", device, stream: "spectrum", view: "trace", settings: {} });
  await page.evaluate((text) => localStorage.setItem("rfb:workspace", text), JSON.stringify({ version: 1, active: 0, defaults: {}, tabs: [{ name: "", root: { t: "split", dir: "row", kids: [tile(id), tile("sim_2")], sizes: [1, 1] } }] }));
  await page.goto(`/#/device/${id}`);
  await page.reload();
  await expect(tiles(page)).toHaveCount(1);
  await expect(deviceButton(page, 1)).toHaveAttribute("data-address", addresses[0]);
  expect(JSON.parse((await page.evaluate(() => localStorage.getItem("rfb:workspace"))) as string).version).toBe(3);
  await expect(alerts(page)).toHaveCount(0);
});

test("the discovery and open lists keep one order over several refreshes", async ({ page }) => {
  // Opened in reverse order of their addresses, so that the ids and the addresses disagree.
  await server.open(...[...addresses].reverse());
  // The server's order: plugin, then label, then address, each compared as text.
  const keyOf = (entry: { address: string; label: string }) => [entry.address.split(":")[0], entry.label, entry.address];
  const byKey = (left: string[], right: string[]) => {
    const at = left.findIndex((part, index) => part !== right[index]);
    return at < 0 ? 0 : left[at] < right[at] ? -1 : 1;
  };
  const found = ((await server.rpc("devices.discover")).devices as { address: string; label: string }[]).map(keyOf);
  expect(found).toEqual([...found].sort(byKey));
  const listed = ((await server.rpc("devices.list")).devices as { address: string; label: string }[]).map(keyOf);
  expect(listed).toEqual([...listed].sort(byKey));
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
  const button = page.getByRole("button", { name: "All devices" }); // in the rail's General card row, which the preset showed
  // Same keyboard behaviour as the other buttons: it takes the focus and Enter presses it.
  await button.focus();
  await expect(button).toBeFocused();
  await page.keyboard.press("Enter");
  await expect(page).toHaveURL(/#\/$/);
  await expect(page.getByRole("heading", { name: "Devices", exact: true })).toBeVisible();
  await page.getByRole("link", { name: "Simulated analyzer" }).first().click();
  await expect(page).toHaveURL(new RegExp(`#/device/${ids[0]}$`));
  await expect(tiles(page)).toHaveCount(2);
  await showRail(page); // the rail hides on the way back: it keeps no state
  await page.getByRole("button", { name: "All devices" }).click();
  await page.goBack();
  await expect(tiles(page)).toHaveCount(2);
  await expect(alerts(page)).toHaveCount(0);
});

test("the rail stays hidden over a reload and the ☰ brings it back as an overlay", async ({ page }) => {
  const ids = await openThree(page);
  await preset(page, "2 side by side");
  await pointTile(page, 2, addresses[1]);
  await showRail(page);
  await expect(cards(page)).toHaveCount(3);
  await expect(cards(page).nth(0)).toHaveAttribute("data-device", ids[0]);
  await expect(cards(page).nth(1)).toHaveAttribute("data-device", ids[1]);
  // Hidden by default and no state kept: a reload shows the plots at the full width again.
  await page.reload();
  await expect(page.locator(".rail")).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Show the device rail" })).toBeVisible();
  await page.keyboard.press("Escape"); // Escape with the rail hidden changes nothing
  await expect(page.locator(".rail")).toHaveCount(0);
  await showRail(page);
  await expect(cards(page)).toHaveCount(3);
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
    await showRail(page); // the ring shows on the rail's cards; the Alt keys do not hide it
    for (const at of [0, 1, 2, 3, 2, 1, 0]) {
      await page.keyboard.press(`Alt+${at + 1}`);
      await expect(tiles(page).nth(at)).toHaveAttribute("data-focused", "true");
      await expect(ring(page)).toHaveAttribute("data-device", owner[at]);
    }
    for (const at of [1, 2, 0]) {
      const held = card(page, addresses[at]);
      await page.keyboard.press("Escape"); // the rail stands aside: its overlay covers the left tiles
      await tiles(page).nth(at).click({ position: { x: 40, y: 120 } });
      await showRail(page); // the tile press hid the rail
      await held.getByRole("button", { name: "Take control" }).click();
      await expect(held.getByRole("button", { name: "Release control" })).toBeVisible();
      await held.getByRole("button", { name: "Stop", exact: true }).click();
      await expect(held.getByRole("button", { name: "Run", exact: true })).toBeVisible();
      await held.getByRole("button", { name: "Run", exact: true }).click();
      await expect(held.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
      await held.getByRole("button", { name: "Release control" }).click();
      await expect(held.getByRole("button", { name: "Take control" })).toBeVisible();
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
    await showRail(page);
    await expect(ring(page)).toHaveAttribute("data-device", ids[(round + 1) % 3]);
  }
});