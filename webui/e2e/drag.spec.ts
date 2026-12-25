import { expect, test, type Locator, type Page } from "@playwright/test";
import { applyPreset, openSim, tileEntry } from "./helpers";

// Tiles dragged by their title bar, tab groups, and the same by keyboard, on the sim.

const tiles = (page: Page) => page.locator("section.tile");
const tabs = (page: Page) => page.locator("[data-strip] [role=tab]");
const zone = (page: Page) => page.getByTestId("drop-zone");

/** The views of the tiles in reading order, as their selects show them. */
const viewsOf = (page: Page): Promise<string[]> => page.locator("section.tile .thead select").evaluateAll((selects) => selects.map((select) => (select as HTMLSelectElement).value.split("|")[1]));

/** A point inside an element, as fractions of its size. */
async function pointIn(target: Locator, x: number, y: number): Promise<{ x: number; y: number }> {
  const box = (await target.boundingBox())!;
  return { x: box.x + box.width * x, y: box.y + box.height * y };
}

/** Presses on the title bar of a tile (its number) or on a tab and moves to a point of `over`, still held. */
async function hold(page: Page, from: Locator, over: Locator, x = 0.5, y = 0.5): Promise<void> {
  const start = await pointIn(from, 0.5, 0.5);
  const to = await pointIn(over, x, y);
  await page.mouse.move(start.x, start.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 5 });
}

const handle = (page: Page, index: number) => page.getByRole("button", { name: `Move tile ${index}`, exact: true });

/** Two tiles side by side: the trace and the waterfall, the rail closed. */
async function twoSideBySide(page: Page): Promise<void> {
  await openSim(page);
  await applyPreset(page, "2 side by side");
  await page.keyboard.press("Escape");
  await expect(tiles(page)).toHaveCount(2);
}

test("a drop on a side splits the tile there, and the zone shows before the drop", async ({ page }) => {
  await twoSideBySide(page);
  expect(await viewsOf(page)).toEqual(["trace", "waterfall"]);
  await hold(page, handle(page, 2), tiles(page).first(), 0.5, 0.9);
  await expect(zone(page)).toBeVisible();
  const half = (await zone(page).boundingBox())!;
  const target = (await tiles(page).first().boundingBox())!;
  expect(Math.abs(half.y - (target.y + target.height / 2))).toBeLessThan(3);
  await page.mouse.up();
  await expect(zone(page)).toHaveCount(0);
  await expect(page.locator('[data-split="col"]')).toHaveCount(1);
  await expect(page.locator('[data-split="row"]')).toHaveCount(0);
  // Onto the left of the upper one: side by side again, swapped.
  await hold(page, handle(page, 2), tiles(page).first(), 0.05, 0.5);
  await page.mouse.up();
  expect(await viewsOf(page)).toEqual(["waterfall", "trace"]);
  await expect(page.locator('[data-split="row"]')).toHaveCount(1);
});

test("a drop on the middle makes a group; a tab drags out, reorders and closes", async ({ page }) => {
  await twoSideBySide(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toHaveAttribute("data-x-min", /./);
  // The waterfall joins the trace and is the one shown: the trace is not mounted while hidden.
  await hold(page, handle(page, 2), tiles(page).first());
  await page.mouse.up();
  await expect(tiles(page)).toHaveCount(1);
  await expect(tabs(page)).toHaveCount(2);
  await expect(tabs(page).nth(1)).toHaveAttribute("aria-selected", "true");
  await expect(plot).toHaveCount(0);
  await tabs(page).first().click();
  await expect(plot).toHaveCount(1);
  expect(await viewsOf(page)).toEqual(["trace"]);
  // Reorder inside the strip.
  await hold(page, tabs(page).first(), tabs(page).nth(1), 0.9, 0.5);
  await page.mouse.up();
  await expect(tabs(page).first()).toContainText("Waterfall");
  await expect(tabs(page).nth(1)).toHaveAttribute("aria-selected", "true");
  // Dragged out to the right of the group: two tiles, no strip.
  await hold(page, tabs(page).nth(1), tiles(page).first(), 0.95, 0.5);
  await page.mouse.up();
  await expect(tiles(page)).toHaveCount(2);
  await expect(tabs(page)).toHaveCount(0);
  expect(await viewsOf(page)).toEqual(["waterfall", "trace"]);
  // Group again and close one from its tab.
  await hold(page, handle(page, 2), tiles(page).first());
  await page.mouse.up();
  await page.locator("[data-strip] .tab-close").first().click();
  await expect(tabs(page)).toHaveCount(0);
  await expect(tiles(page)).toHaveCount(1);
  expect(await viewsOf(page)).toEqual(["trace"]);
});

test("Escape and a drop outside leave the layout, and controls of the bar do not drag", async ({ page }) => {
  await twoSideBySide(page);
  const before = await viewsOf(page);
  const widths = await tiles(page).evaluateAll((all) => all.map((tile) => tile.getBoundingClientRect().width));
  await hold(page, handle(page, 2), tiles(page).first());
  await expect(zone(page)).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(zone(page)).toHaveCount(0);
  await page.mouse.up();
  await hold(page, handle(page, 2), page.locator(".tabs"), 0.9, 0.5); // no tile under the pointer
  await expect(zone(page)).toHaveCount(0);
  await page.mouse.up();
  await hold(page, handle(page, 1), tiles(page).first()); // onto itself
  await expect(zone(page)).toHaveCount(0);
  await page.mouse.up();
  await hold(page, page.getByRole("button", { name: "More for tile 2", exact: true }), tiles(page).first());
  await expect(zone(page)).toHaveCount(0);
  await page.mouse.up();
  await expect(page.getByRole("menu")).toHaveCount(0);
  expect(await viewsOf(page)).toEqual(before);
  expect(await tiles(page).evaluateAll((all) => all.map((tile) => tile.getBoundingClientRect().width))).toEqual(widths);
  // A maximised tile does not drag.
  await (await tileEntry(page, 1, "Maximize tile 1")).click();
  await hold(page, handle(page, 1), page.locator(".grid"), 0.95, 0.5);
  await expect(zone(page)).toHaveCount(0);
  await page.mouse.up();
});

test("a moved tile stays mounted, and the groups survive a reload", async ({ page }) => {
  await twoSideBySide(page);
  await page.locator("canvas[data-waterfall]").evaluate((canvas) => ((window as unknown as { kept: Element }).kept = canvas));
  await hold(page, handle(page, 2), tiles(page).first(), 0.5, 0.05);
  await page.mouse.up();
  await expect(page.locator('[data-split="col"]')).toHaveCount(1);
  expect(await page.locator("canvas[data-waterfall]").evaluate((canvas) => (window as unknown as { kept: Element }).kept === canvas)).toBe(true);
  await hold(page, handle(page, 1), tiles(page).nth(1));
  await page.mouse.up();
  await expect(tabs(page)).toHaveCount(2);
  await page.reload();
  await expect(tabs(page)).toHaveCount(2);
  await expect(tabs(page).nth(1)).toHaveAttribute("aria-selected", "true");
  await expect(tiles(page)).toHaveCount(1);
});

test("a tile dropped on a workspace tab goes there", async ({ page }) => {
  await twoSideBySide(page);
  await page.getByRole("button", { name: "New tab" }).click();
  const workspaceTabs = page.getByRole("tablist", { name: "Layouts" }).getByRole("tab");
  await expect(workspaceTabs).toHaveCount(2);
  await workspaceTabs.first().click();
  const count = await tiles(page).count();
  await hold(page, handle(page, 2), workspaceTabs.nth(1));
  await page.mouse.up();
  await expect(workspaceTabs.nth(1)).toHaveAttribute("aria-selected", "true");
  await expect(page.locator("section.tile.focused .thead select")).toHaveValue(/waterfall/);
  await workspaceTabs.first().click();
  await expect(tiles(page)).toHaveCount(count - 1);
});

test("the keyboard moves, groups and ungroups a tile and keeps the focus on it", async ({ page }) => {
  await twoSideBySide(page);
  const focusedView = page.locator("section.tile.focused .thead select");
  await handle(page, 2).focus();
  await page.keyboard.press("Alt+Shift+ArrowLeft");
  expect(await viewsOf(page)).toEqual(["waterfall", "trace"]);
  await expect(handle(page, 1)).toBeFocused();
  await page.keyboard.press("Alt+Shift+ArrowDown");
  await expect(page.locator('[data-split="col"]')).toHaveCount(1);
  await expect(focusedView).toHaveValue(/waterfall/);
  // The menu from the keyboard: join the other tile.
  await page.keyboard.press("Alt+g");
  const menu = page.getByRole("menu", { name: "Tile actions" });
  await expect(menu.getByRole("menuitem", { name: /Move down/ })).toHaveAttribute("aria-disabled", "true");
  await menu.getByRole("menuitem", { name: /Group with tile 1/ }).press("Enter");
  await expect(tabs(page)).toHaveCount(2);
  await expect(focusedView).toHaveValue(/waterfall/);
  // The arrows step through the strip; a right click on a tab moves it out again.
  await tabs(page).nth(1).focus();
  await page.keyboard.press("ArrowLeft");
  await expect(tabs(page).first()).toBeFocused();
  await expect(tabs(page).first()).toHaveAttribute("aria-selected", "true");
  await tabs(page).first().press("Shift+F10");
  await menu.getByRole("menuitem", { name: "Move tab right" }).press("Enter");
  await expect(tabs(page).nth(1)).toContainText("Trace");
  await tabs(page).nth(1).click({ button: "right" });
  await menu.getByRole("menuitem", { name: "Move right" }).press("Enter");
  await expect(tabs(page)).toHaveCount(0);
  expect(await viewsOf(page)).toEqual(["waterfall", "trace"]);
  // The tile's grip holds the same entries; the plot's menu does not.
  await page.locator('[data-stream="spectrum"] .u-over').first().click({ button: "right" });
  await expect(page.getByRole("menu", { name: "Plot actions" }).getByRole("menuitem", { name: "Move left" })).toHaveCount(0);
  await page.keyboard.press("Escape");
  await page.locator("section.tile").filter({ has: page.locator('[data-stream="spectrum"]') }).getByRole("button", { name: /^Move tile/ }).click();
  await page.getByRole("menuitem", { name: "Move left" }).click();
  expect(await viewsOf(page)).toEqual(["trace", "waterfall"]);
});
