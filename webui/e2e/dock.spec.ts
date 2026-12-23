import { expect, test, type Page } from "@playwright/test";
import { applyPreset, openAndTakeControl, showRail } from "./helpers";

// The pinned device panel beside the plots, its width and the dividers' double click.

test.use({ viewport: { width: 1600, height: 900 } });
test.setTimeout(30_000);

const widthOf = async (page: Page, selector: string, at = 0): Promise<number> => (await page.locator(selector).nth(at).boundingBox())!.width;

test("a pinned panel lies beside the plots, keeps open and keeps its width over a reload", async ({ page }) => {
  await openAndTakeControl(page);
  await showRail(page);
  await page.getByRole("button", { name: "Pin", exact: true }).click();
  const rail = await widthOf(page, ".rail");
  expect(await widthOf(page, ".plot-zone")).toBeLessThanOrEqual(1600 - rail);
  // The plots shrink with their tiles: nothing is cut off.
  await expect.poll(async () => (await widthOf(page, ".uplot")) - (await widthOf(page, "section.tile"))).toBeLessThanOrEqual(0);
  await page.locator(".plot-canvas").first().click({ position: { x: 300, y: 100 } });
  await page.keyboard.press("Escape");
  await expect(page.locator(".rail")).toBeVisible();

  const divider = page.getByRole("separator", { name: "Resize the device panel" });
  const box = (await divider.boundingBox())!;
  await page.mouse.move(box.x + 3, box.y + 200);
  await page.mouse.down();
  await page.mouse.move(box.x + 103, box.y + 200, { steps: 4 });
  await page.mouse.up();
  expect(Math.abs((await widthOf(page, ".rail")) - (rail + 100))).toBeLessThan(8);
  await divider.focus();
  await page.keyboard.press("ArrowLeft");
  expect(await widthOf(page, ".rail")).toBeLessThan(rail + 90);
  await page.keyboard.press("Shift+ArrowLeft");
  await page.keyboard.press("Shift+ArrowLeft");
  await page.keyboard.press("Shift+ArrowLeft");
  expect(await widthOf(page, ".rail")).toBeGreaterThanOrEqual(255); // the minimum
  const width = await widthOf(page, ".rail");
  await page.reload();
  await expect(page.locator(".rail")).toBeVisible();
  expect(Math.abs((await widthOf(page, ".rail")) - width)).toBeLessThan(3);
  await divider.dblclick();
  expect(Math.abs((await widthOf(page, ".rail")) - 304)).toBeLessThan(3);
  await page.getByRole("button", { name: "Pin", exact: true }).click(); // unpinned again, a press on a plot closes it
  await page.locator(".plot-canvas").first().click({ position: { x: 600, y: 100 } });
  await expect(page.locator(".rail")).toHaveCount(0);
});

test("a double click on a divider makes the parts equal, nested and between split traces too", async ({ page }) => {
  await openAndTakeControl(page);
  await applyPreset(page, "1+2");
  await page.getByRole("button", { name: "Hide the device rail" }).click();
  const tiles = page.locator("section.tile");
  const heightOf = async (at: number): Promise<number> => (await tiles.nth(at).boundingBox())!.height;
  const nested = page.locator('.split.col > [role="separator"]');
  await nested.focus();
  await page.keyboard.press("Shift+ArrowDown");
  expect(await heightOf(1)).toBeGreaterThan((await heightOf(2)) + 60);
  await nested.dblclick();
  expect(Math.abs((await heightOf(1)) - (await heightOf(2)))).toBeLessThan(3);
  // The outer split of the preset is 1.4 : 1.
  await page.locator('.split.row > [role="separator"]').dblclick();
  expect(Math.abs((await widthOf(page, "section.tile")) - (await widthOf(page, "section.tile", 1)))).toBeLessThan(3);

  await applyPreset(page, "1");
  await showRail(page);
  await page.getByRole("button", { name: "Traces", exact: true }).click();
  await page.getByRole("button", { name: "Add trace" }).click();
  await page.getByRole("button", { name: "Hide the device rail" }).click();
  await page.getByLabel("Trace layout").selectOption("split");
  const plots = tiles.first().locator(".part");
  await expect(plots).toHaveCount(2);
  const between = page.getByRole("separator", { name: "Resize the plots" });
  await between.focus();
  await page.keyboard.press("Shift+ArrowDown");
  const part = async (at: number): Promise<number> => (await plots.nth(at).boundingBox())!.height;
  expect(await part(0)).toBeGreaterThan((await part(1)) + 60);
  // The sizes are kept with the tile's settings.
  const stored = await page.evaluate(() => JSON.parse(localStorage.getItem("rfb:workspace")!) as { tabs: { root: { settings: { sizes: number[] } } }[] });
  expect(stored.tabs[0].root.settings.sizes[0]).toBeGreaterThan(stored.tabs[0].root.settings.sizes[1]);
  await between.dblclick();
  expect(Math.abs((await part(0)) - (await part(1)))).toBeLessThan(3);
});
