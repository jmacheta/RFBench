import { expect, test } from "@playwright/test";
import { card, openSim, openGroup, showRail } from "./helpers";

// The device panel and its sections: the panel is docked beside the plots and collapses to a strip; a
// section's fields open inside their card, and the card scrolls instead of the page. The viewport is the
// 1280×800 of the requirement; every wait stays within 10 s (playwright.config.ts).

test.use({ viewport: { width: 1280, height: 800 } });

test("the panel lies beside the plots, and « collapses it to a strip that stays over a reload", async ({ page }) => {
  await openSim(page);
  await expect(page.locator(".rail")).toBeVisible();
  const zone = (await page.locator(".plot-zone").boundingBox())!;
  const rail = (await page.locator(".rail").boundingBox())!;
  expect(zone.x).toBeGreaterThanOrEqual(rail.x + rail.width); // never over the plots
  await page.getByRole("button", { name: "Hide the device rail" }).press("Enter");
  await expect(page.locator(".rail")).toHaveCount(0);
  expect((await page.locator(".plot-zone").boundingBox())!.width).toBeGreaterThan(1200);
  await page.reload();
  await expect(page.getByRole("button", { name: "Show the device rail" })).toBeVisible();
  await page.getByRole("button", { name: "Show the device rail" }).press("Enter");
  await expect(page.locator(".rail")).toBeVisible();
});

test("an outside click and Escape leave the panel standing", async ({ page }) => {
  await openSim(page);
  await showRail(page);
  await page.keyboard.press("Escape");
  await page.locator(".plot-canvas").first().click({ position: { x: 300, y: 100 } });
  await expect(page.locator(".rail")).toBeVisible();
});

test("several chips of a card stay open side by side", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  // The fields of the closed chips are not rendered.
  await expect(page.getByLabel("RBW", { exact: true })).toHaveCount(0);
  await openGroup(page, "Bandwidth");
  await expect(page.getByLabel("RBW", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  await expect(page.getByRole("button", { name: "Frequency", exact: true })).toHaveAttribute("aria-expanded", "true");
});

test("the same chip again and Escape close the open fields", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  await page.getByRole("button", { name: "Frequency", exact: true }).click();
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  await openGroup(page, "Sweep");
  await openGroup(page, "Frequency");
  // Escape closes the chip opened last, then the next one.
  await page.keyboard.press("Escape");
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  await expect(page.getByLabel("Sweep time", { exact: true })).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(page.getByLabel("Sweep time", { exact: true })).toHaveCount(0);
  // Escape closed the chips first; the rail still stands over the plots.
  await expect(page.locator(".rail")).toBeVisible();
});

test("schema chips, Measure and Traces open together and close one by one", async ({ page }) => {
  await openSim(page);
  const key = (name: string) => card(page, "sim:analyzer").getByRole("button", { name, exact: true });
  await openGroup(page, "Frequency");
  await key("Measure").click();
  await key("Traces").click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  await expect(page.getByRole("group", { name: "Traces" })).toBeVisible();
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(key("Traces")).toHaveAttribute("aria-expanded", "false");
  await expect(key("Measure")).toHaveAttribute("aria-expanded", "true");
  await key("Measure").click();
  await expect(page.getByRole("group", { name: "Measure" })).toHaveCount(0);
});

test("the Details chip is gone", async ({ page }) => {
  await openSim(page);
  await showRail(page);
  await expect(page.getByRole("button", { name: "Details" })).toHaveCount(0);
});

test("the device view has no vertical scroll at 1280x800", async ({ page }) => {
  await openSim(page);
  // The layout is final once uPlot has built the canvas: the plot fills the space the view leaves it.
  await page.waitForFunction(() => {
    const canvas = document.querySelector('[data-stream="spectrum"] canvas') as HTMLCanvasElement | null;
    return canvas !== null && canvas.width > 0;
  });
  // The page never scrolls and nothing is clipped: the document, the screen and the plot zone all fit their box (the
  // rail is the one region allowed to scroll).
  const overflow = await page.evaluate(() => {
    const screen = document.querySelector(".device-screen") as HTMLElement;
    const plot = document.querySelector(".plot-zone") as HTMLElement;
    return [
      document.documentElement.scrollHeight - window.innerHeight,
      screen.scrollHeight - screen.clientHeight,
      plot.scrollHeight - plot.clientHeight,
    ];
  });
  for (const value of overflow) {
    expect(value).toBeLessThanOrEqual(0);
  }
});

test("the status strip shows a running operation with every chip closed", async ({ page }) => {
  await openSim(page);
  // Self test carries no tag, so the Setup chip holds it.
  await openGroup(page, "Setup");
  await page.getByRole("button", { name: "Self test" }).click();
  // The chip closes again, and the strip in the card keeps showing the operation.
  await page.keyboard.press("Escape");
  await expect(page.getByRole("button", { name: "Self test", exact: true })).toHaveCount(0);
  const strip = page.getByRole("status", { name: "Operation status" });
  await expect(strip).toBeVisible();
  await expect(strip.getByRole("progressbar")).toBeVisible();
  await expect(strip.getByRole("button", { name: "Cancel" })).toBeVisible();
  await strip.getByRole("button", { name: "Cancel" }).click();
});

test("a chip with more fields than fit scrolls in the rail, not on the page", async ({ page }) => {
  // A viewport too short for the open chip's fields: the rail's card column is the scroller.
  await page.setViewportSize({ width: 1280, height: 300 });
  await openSim(page);
  await openGroup(page, "Setup");
  const rail = page.locator(".rail-cards");
  expect(await rail.evaluate((el) => el.scrollHeight > el.clientHeight)).toBe(true);
  const overflow = await page.evaluate(() => document.documentElement.scrollHeight - window.innerHeight);
  expect(overflow).toBeLessThanOrEqual(0);
});
test("sections and menus work from the keyboard", async ({ page }) => {
  await openSim(page);
  await showRail(page);
  const frequency = page.getByRole("button", { name: "Frequency", exact: true });
  await frequency.press("Enter");
  await expect(frequency).toHaveAttribute("aria-expanded", "true");
  await frequency.press("Space");
  await expect(frequency).toHaveAttribute("aria-expanded", "false");
  const menu = page.getByRole("button", { name: "More for tile 1", exact: true });
  await menu.press("Enter");
  const entry = page.getByRole("button", { name: "Split tile 1 side by side" });
  await expect(entry).toBeVisible();
  await page.keyboard.press("Tab");
  expect(await page.evaluate(() => document.activeElement?.closest("[popover]") !== null)).toBe(true);
  await page.keyboard.press("Escape");
  await expect(entry).toBeHidden();
  await expect(menu).toBeFocused();
});
