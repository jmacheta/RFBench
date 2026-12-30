import { expect, test, type Page } from "@playwright/test";
import { applyPreset, openSim, showRail, tileEntry } from "./helpers";

test.use({ viewport: { width: 1600, height: 900 } });

const widthOf = async (page: Page, selector: string, at = 0): Promise<number> => (await page.locator(selector).nth(at).boundingBox())!.width;

test("the panel lies beside the plots and keeps its width over a reload", async ({ page }) => {
  await openSim(page);
  await showRail(page);
  const rail = await widthOf(page, ".rail");
  expect(await widthOf(page, ".plot-zone")).toBeLessThanOrEqual(1600 - rail);
  await expect.poll(async () => (await widthOf(page, ".uplot")) - (await widthOf(page, "section.tile"))).toBeLessThanOrEqual(0);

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
  expect(Math.abs((await widthOf(page, ".rail")) - 320)).toBeLessThan(3);
});

test("a double click on a divider makes the parts equal, nested and between split traces too", async ({ page }) => {
  await openSim(page);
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
  await (await tileEntry(page, 1, "One plot per trace")).click();
  const plots = tiles.first().locator(".part");
  await expect(plots).toHaveCount(2);
  const between = page.getByRole("separator", { name: "Resize the plots" });
  await between.focus();
  await page.keyboard.press("Shift+ArrowDown");
  const part = async (at: number): Promise<number> => (await plots.nth(at).boundingBox())!.height;
  expect(await part(0)).toBeGreaterThan((await part(1)) + 60);
  await expect
    .poll(() => page.evaluate(() => {
      const [first, second] = (JSON.parse(sessionStorage.getItem("rfb:workspace")!) as { tabs: { root: { settings?: { sizes: number[] } } }[] }).tabs[0].root.settings?.sizes ?? [0, 0];
      return first > second;
    }))
    .toBe(true);
  await between.dblclick();
  expect(Math.abs((await part(0)) - (await part(1)))).toBeLessThan(3);
});

test("the panel's divider says where it stands and what a double click sets", async ({ page }) => {
  await openSim(page);
  await showRail(page);
  const divider = page.getByRole("separator", { name: "Resize the device panel" });
  await expect(divider).toHaveAttribute("title", "Drag to resize, double click for the default width");
  await expect(divider).toHaveAttribute("aria-valuenow", /^\d+$/);
});

test("a broken link and a first connection that fails still come up", async ({ page }) => {
  let refused = false;
  await page.routeWebSocket(/\/ws$/, (socket) => {
    if (refused) {
      socket.connectToServer();
    } else {
      refused = true;
      void socket.close();
    }
  });
  await page.goto("/#/device/%");
  await expect(page.getByRole("alert")).toContainText("Could not connect");
  await expect(page.getByRole("alert")).toHaveCount(0);
  await expect(page.locator("main")).not.toBeEmpty();
});
