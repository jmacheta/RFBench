import { expect, test, type Page } from "@playwright/test";
import { applyPreset as preset, openAndTakeControl, openGroup, pickTileDevice, showRail } from "./helpers";

// The workspace on the sim: presets, tiles that draw, dividers, maximize, close, tabs, focus, persistence and the
// layout file. The presets and the layout actions live in the General card of the rail, which the specs show first.
// Every wait stays within 10 s (playwright.config.ts).

const tiles = (page: Page) => page.locator("section.tile");

/** The width of tile `index` (0-based) in CSS pixels. */
async function widthOf(page: Page, index: number): Promise<number> {
  const box = await tiles(page).nth(index).boundingBox();
  return box?.width ?? 0;
}

/**
 * Opens a second sim device through a WebSocket of the page and returns its id; the address differs by its seed, so the
 * server makes a second device of it.
 */
async function openSecondDevice(page: Page): Promise<string> {
  return page.evaluate(
    () =>
      new Promise<string>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: "device.open", params: { address: "sim:analyzer?seed=2" } }));
          } else if (message.id === 2) {
            socket.close();
            resolve(message.result.device);
          }
        };
      }),
  );
}

/** Closes a device through a WebSocket of the page. */
async function closeDevice(page: Page, device: string): Promise<void> {
  await page.evaluate(
    (id) =>
      new Promise<void>((resolve) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: "device.close", params: { device: id } }));
          } else if (message.id === 2) {
            socket.close();
            resolve();
          }
        };
      }),
    device,
  );
}

test("the 2×2 preset gives four tiles and every tile draws frames", async ({ page }) => {
  await openAndTakeControl(page);
  await expect(tiles(page)).toHaveCount(1);
  await preset(page, "2×2");
  await expect(tiles(page)).toHaveCount(4);
  // The sim has one stream, so the four tiles are its trace, waterfall, trace and waterfall.
  const plots = page.locator('[data-stream="spectrum"]');
  await expect(plots).toHaveCount(2);
  for (const index of [0, 1]) {
    await expect(plots.nth(index)).toHaveAttribute("data-x-min", /./, { timeout: 10_000 });
    expect(await plots.nth(index).locator("canvas").first().evaluate((el: HTMLCanvasElement) => el.width)).toBeGreaterThan(0);
  }
  const canvases = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvases).toHaveCount(2);
  for (const index of [0, 1]) {
    await expect.poll(async () => Number((await canvases.nth(index).getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(3);
  }
});

test("every preset builds its tile count", async ({ page }) => {
  await openAndTakeControl(page);
  for (const [name, count] of [["2 side by side", 2], ["2 stacked", 2], ["1+2", 3], ["2×2", 4], ["1", 1]] as const) {
    await preset(page, name);
    await expect(tiles(page)).toHaveCount(count);
  }
});

test("dragging a divider changes the tile sizes and stops at the minimum", async ({ page }) => {
  await page.setViewportSize({ width: 1600, height: 900 });
  await openAndTakeControl(page);
  await preset(page, "2 side by side");
  const divider = page.getByRole("separator", { name: "Resize", exact: true });
  const before = await widthOf(page, 0);
  const box = (await divider.boundingBox())!;
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width / 2 + 120, box.y + box.height / 2, { steps: 5 });
  await page.mouse.up();
  expect(Math.abs((await widthOf(page, 0)) - (before + 120))).toBeLessThan(8);
  // A drag far past the edge leaves the other tile its minimum width.
  const moved = (await divider.boundingBox())!;
  await page.mouse.move(moved.x + 2, moved.y + 20);
  await page.mouse.down();
  await page.mouse.move(1590, moved.y + 20, { steps: 5 });
  await page.mouse.up();
  expect(await widthOf(page, 1)).toBeGreaterThanOrEqual(219);
  expect(await widthOf(page, 1)).toBeLessThan(240);
});

test("a focused divider moves with the arrow keys", async ({ page }) => {
  await page.setViewportSize({ width: 1600, height: 900 });
  await openAndTakeControl(page);
  await preset(page, "2 stacked");
  const divider = page.getByRole("separator", { name: "Resize", exact: true });
  await expect(divider).toHaveAttribute("aria-orientation", "horizontal");
  const heightOf = async (index: number) => (await tiles(page).nth(index).boundingBox())!.height;
  const before = await heightOf(0);
  await divider.focus();
  await page.keyboard.press("ArrowDown");
  const after = await heightOf(0);
  expect(after).toBeGreaterThan(before + 2);
  await page.keyboard.press("Shift+ArrowUp");
  expect(await heightOf(0)).toBeLessThan(after - 20);
});

test("maximize shows one tile and restore brings the grid back", async ({ page }) => {
  await openAndTakeControl(page);
  await preset(page, "2×2");
  await expect(tiles(page)).toHaveCount(4);
  await page.getByRole("button", { name: "Maximize tile 2" }).click();
  await expect(tiles(page)).toHaveCount(1);
  await page.getByRole("button", { name: "Restore tile 2" }).click();
  await expect(tiles(page)).toHaveCount(4);
});

test("close removes a tile and the last tile cannot be closed", async ({ page }) => {
  await openAndTakeControl(page);
  await preset(page, "1+2");
  await expect(tiles(page)).toHaveCount(3);
  await page.getByRole("button", { name: "Close tile 3" }).click();
  await expect(tiles(page)).toHaveCount(2);
  await page.getByRole("button", { name: "Close tile 2" }).click();
  await expect(tiles(page)).toHaveCount(1);
  await expect(page.getByRole("button", { name: "Close tile 1" })).toBeDisabled();
});

test("split buttons add a tile beside or under the tile", async ({ page }) => {
  await openAndTakeControl(page);
  await page.getByRole("button", { name: "Split tile 1 side by side" }).click();
  await expect(tiles(page)).toHaveCount(2);
  expect(Math.abs((await tiles(page).nth(0).boundingBox())!.y - (await tiles(page).nth(1).boundingBox())!.y)).toBeLessThan(2);
  await page.getByRole("button", { name: "Split tile 2 stacked" }).click();
  await expect(tiles(page)).toHaveCount(3);
});

test("a reload keeps the layout, its sizes and the tabs", async ({ page }) => {
  await page.setViewportSize({ width: 1600, height: 900 });
  await openAndTakeControl(page);
  await preset(page, "2 side by side");
  const divider = page.getByRole("separator", { name: "Resize", exact: true });
  await divider.focus();
  for (let press = 0; press < 5; ++press) {
    await page.keyboard.press("ArrowLeft");
  }
  const width = await widthOf(page, 0);
  await page.keyboard.press("Escape"); // the rail stands aside: its overlay covers the tabs' left end
  await page.getByRole("button", { name: "New tab" }).click();
  await expect(page.getByRole("tab")).toHaveCount(2);
  await preset(page, "2×2");
  await page.reload();
  await expect(page.getByRole("tab")).toHaveCount(2);
  await expect(tiles(page)).toHaveCount(4);
  await page.getByRole("tab").first().click();
  await expect(tiles(page)).toHaveCount(2);
  expect(Math.abs((await widthOf(page, 0)) - width)).toBeLessThan(3);
});

test("tabs hold whole layouts and a tab can mix two devices", async ({ page }) => {
  await openAndTakeControl(page);
  const second = await openSecondDevice(page);
  try {
    await page.getByRole("button", { name: "New tab" }).click();
    await preset(page, "2 side by side");
    await expect(tiles(page)).toHaveCount(2);
    // Tile 2 shows the second device; the tab then mixes two devices side by side. The second device has no discovery
    // label, so its list entry shows the address.
    await pickTileDevice(page, 2, "sim:analyzer?seed=2");
    await expect(page.getByLabel("View of tile 2")).toHaveValue("spectrum|waterfall", { timeout: 10_000 });
    // The tile keeps its view and draws the second device's frames.
    const canvas = page.locator('canvas[data-waterfall="spectrum"]');
    await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(3);
    // The first tab keeps its own layout.
    await page.getByRole("tab").first().click();
    await expect(tiles(page)).toHaveCount(1);
    await page.getByRole("tab").nth(1).click();
    await expect(tiles(page)).toHaveCount(2);
  } finally {
    await closeDevice(page, second);
  }
});

test("the focused tile rings its card", async ({ page }) => {
  await openAndTakeControl(page);
  const second = await openSecondDevice(page);
  try {
    await preset(page, "2 side by side");
    await pickTileDevice(page, 2, "sim:analyzer?seed=2");
    await expect(page.getByLabel("View of tile 2")).toHaveValue("spectrum|waterfall", { timeout: 10_000 });
    // Two devices in the tab, two cards; the ring sits on the card of the focused tile. The rail shows first: the cards
    // live in it.
    await showRail(page);
    await expect(page.locator(".card")).toHaveCount(3); // the General card and the two device cards
    // Using the device list of tile 2 focused it; Alt+1 returns to tile 1.
    await page.keyboard.press("Alt+1");
    await expect(tiles(page).nth(0)).toHaveAttribute("data-focused", "true");
    const ring = page.locator(".card.rung");
    const first = await ring.getAttribute("data-device");
    expect(first).not.toBe(second);
    await tiles(page).nth(1).click({ position: { x: 40, y: 150 } });
    await expect(tiles(page).nth(1)).toHaveAttribute("data-focused", "true");
    await expect(tiles(page).nth(0)).toHaveAttribute("data-focused", "false");
    await showRail(page); // the tile press hid the rail; the ring sits on its cards
    await expect(ring).toHaveAttribute("data-device", second);
    // The ringed card is the second device's: a chip opens its fields there and only there.
    await openGroup(page, "Frequency", page.locator(`.card[data-device="${second}"]`));
    await expect(page.getByLabel("Center", { exact: true })).toHaveCount(1);
    await expect(page.locator(`.card[data-device="${second}"]`).getByLabel("Center", { exact: true })).toBeVisible();
    await page.keyboard.press("Alt+1");
    await expect(tiles(page).nth(0)).toHaveAttribute("data-focused", "true");
    await expect(ring).toHaveAttribute("data-device", first!);
  } finally {
    await closeDevice(page, second);
  }
});

test("the default of a kind starts new tabs and Reset returns to it", async ({ page }) => {
  await openAndTakeControl(page);
  await preset(page, "1+2");
  await showRail(page);
  await page.getByRole("button", { name: "Save as default for this kind" }).click();
  await expect(page.getByRole("status").filter({ hasText: "Saved as the default" })).toBeVisible();
  await page.keyboard.press("Escape"); // the rail stands aside: its overlay covers the tabs' left end
  await page.getByRole("button", { name: "New tab" }).click();
  await expect(tiles(page)).toHaveCount(3);
  await preset(page, "1");
  await expect(tiles(page)).toHaveCount(1);
  await showRail(page);
  await page.getByRole("button", { name: "Reset", exact: true }).click();
  await expect(tiles(page)).toHaveCount(3);
});

test("a layout file exports and imports, and a wrong file is refused", async ({ page }) => {
  await openAndTakeControl(page);
  await preset(page, "2×2");
  await showRail(page);
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Export", exact: true }).click();
  const file = await download;
  const text = await (await import("node:fs/promises")).readFile((await file.path())!, "utf8");
  const exported = JSON.parse(text);
  expect(exported.version).toBe(3);
  expect(exported.tabs).toHaveLength(1);
  // The same file with a 2 side by side layout replaces the workspace.
  const tile = (view: string) => ({ ...exported.tabs[0].root.kids[0].kids[0], view });
  const edited = { ...exported, tabs: [{ name: "Imported", root: { t: "split", dir: "row", kids: [tile("trace"), tile("waterfall")], sizes: [1, 1] } }] };
  await page.getByLabel("Layout file").setInputFiles({ name: "layout.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(edited)) });
  await expect(tiles(page)).toHaveCount(2);
  await expect(page.getByRole("tab", { name: "Imported" })).toBeVisible();
  await page.getByLabel("Layout file").setInputFiles({ name: "bad.json", mimeType: "application/json", buffer: Buffer.from("{}") });
  await expect(page.getByRole("status").filter({ hasText: "not a layout" })).toBeVisible();
  await expect(tiles(page)).toHaveCount(2);
});

test("a tile whose view its stream does not offer takes a view that does", async ({ page }) => {
  await openAndTakeControl(page);
  await preset(page, "2×2");
  await showRail(page);
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Export", exact: true }).click();
  const exported = JSON.parse(await (await import("node:fs/promises")).readFile((await (await download).path())!, "utf8"));
  const tile = (view: string) => ({ ...exported.tabs[0].root.kids[0].kids[0], view });
  const edited = { ...exported, tabs: [{ name: "Stale", root: { t: "split", dir: "row", kids: [tile("vna_smith"), tile("trace")], sizes: [1, 1] } }] };
  await page.getByLabel("Layout file").setInputFiles({ name: "layout.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(edited)) });
  await expect(tiles(page)).toHaveCount(2);
  await expect(page.getByText(/does not show the stream/)).toHaveCount(0);
  await expect(tiles(page).first().locator("canvas").first()).toBeVisible();
});

test("on a narrow screen tiles keep their minimum size and the grid scrolls", async ({ page }) => {
  await page.setViewportSize({ width: 1366, height: 768 });
  await openAndTakeControl(page);
  for (let step = 1; step <= 5; ++step) {
    await page.getByRole("button", { name: `Split tile ${step} side by side` }).click();
    await expect(tiles(page)).toHaveCount(step + 1);
  }
  const scrolls = await page.locator(".grid-scroll").evaluate((el) => el.scrollWidth > el.clientWidth);
  expect(scrolls).toBe(true);
  for (let index = 0; index < 6; ++index) {
    expect(await widthOf(page, index)).toBeGreaterThanOrEqual(219);
  }
  // The page itself does not scroll.
  expect(await page.evaluate(() => document.documentElement.scrollWidth - window.innerWidth)).toBeLessThanOrEqual(0);
});

for (const [width, height] of [
  [1920, 1080],
  [1366, 768],
] as const) {
  test(`screenshot of two devices in a 2×2 workspace at ${width}×${height}`, async ({ page }) => {
    await page.setViewportSize({ width, height });
    await openAndTakeControl(page);
    const second = await openSecondDevice(page);
    try {
      await preset(page, "2×2");
      await pickTileDevice(page, 2, "sim:analyzer?seed=2");
      await pickTileDevice(page, 4, "sim:analyzer?seed=2");
      await expect(page.getByLabel("View of tile 4")).toHaveValue("spectrum|waterfall", { timeout: 10_000 });
      const canvases = page.locator('canvas[data-waterfall="spectrum"]');
      for (const index of [0, 1]) {
        await expect.poll(async () => Number((await canvases.nth(index).getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(20);
      }
      await page.screenshot({ path: `test-results/workspace-${width}x${height}.png` });
    } finally {
      await closeDevice(page, second);
    }
  });
}
