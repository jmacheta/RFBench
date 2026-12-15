import { expect, test } from "@playwright/test";
import { card, openAndTakeControl, openGroup, showRail } from "./helpers";

// The device rail and the chips of doc/webui.md#workspace: the rail is hidden by default and the one ☰ brings it as
// an overlay over the plots; a chip's fields open inside its card, one chip at a time, and the card scrolls instead of
// the page. The viewport is the 1280×800 of the requirement; every wait stays within 10 s (playwright.config.ts).

test.use({ viewport: { width: 1280, height: 800 } });

test("the rail is hidden by default and the ☰ brings it as an overlay", async ({ page }) => {
  await openAndTakeControl(page);
  // Hidden by default: the workspace uses the full width and only the ☰ shows.
  await expect(page.locator(".rail")).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Show the device rail" })).toBeVisible();
  const zone = await page.locator(".plot-zone").boundingBox();
  expect(zone!.width).toBeGreaterThan(1200); // the plots keep the width the rail would have taken
  await page.getByRole("button", { name: "Show the device rail" }).click();
  await expect(page.locator(".rail")).toBeVisible();
  // An overlay over the plots: the grid still spans the zone.
  const grid = await page.locator(".grid-scroll").boundingBox();
  expect(grid!.width).toBeGreaterThan(1200);
});

test("an outside click and Escape hide the rail again", async ({ page }) => {
  await openAndTakeControl(page);
  await showRail(page);
  await page.keyboard.press("Escape");
  await expect(page.locator(".rail")).toHaveCount(0);
  await showRail(page);
  await page.locator(".plot-canvas").first().click({ position: { x: 300, y: 100 } });
  await expect(page.locator(".rail")).toHaveCount(0);
});

test("a chip opens its fields and another chip replaces them with its own", async ({ page }) => {
  await openAndTakeControl(page);
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  // The fields of the closed chips are not rendered (doc/plan.md#p5l).
  await expect(page.getByLabel("RBW", { exact: true })).toHaveCount(0);
  await expect(page.getByLabel("Sweep time", { exact: true })).toHaveCount(0);
  await openGroup(page, "Bandwidth");
  await expect(page.getByLabel("RBW", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Frequency", exact: true })).toHaveAttribute("aria-expanded", "false");
});

test("the same chip again and Escape close the open fields", async ({ page }) => {
  await openAndTakeControl(page);
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Center", { exact: true })).toBeVisible();
  await page.getByRole("button", { name: "Frequency", exact: true }).click();
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  await openGroup(page, "Sweep");
  await openGroup(page, "Frequency");
  await page.keyboard.press("Escape");
  await expect(page.getByLabel("Sweep time", { exact: true })).toHaveCount(0);
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  // Escape closed the chip first; the rail still stands over the plots.
  await expect(page.locator(".rail")).toBeVisible();
});

test("one chip of a card is open at a time: schema chips, Measure and Traces replace each other", async ({ page }) => {
  await openAndTakeControl(page);
  const key = (name: string) => card(page, "sim:analyzer").getByRole("button", { name, exact: true });
  await openGroup(page, "Frequency");
  await key("Measure").click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  await expect(page.getByLabel("Center", { exact: true })).toHaveCount(0);
  await expect(key("Frequency")).toHaveAttribute("aria-expanded", "false");
  await key("Traces").click();
  await expect(page.getByRole("group", { name: "Traces" })).toBeVisible();
  await expect(page.getByRole("group", { name: "Measure" })).toHaveCount(0);
  await expect(key("Measure")).toHaveAttribute("aria-expanded", "false");
  await page.keyboard.press("Escape");
  await expect(key("Traces")).toHaveAttribute("aria-expanded", "false");
  await key("Traces").click();
  await key("Traces").click();
  await expect(page.getByRole("group", { name: "Traces" })).toHaveCount(0);
});

test("the Details chip is gone", async ({ page }) => {
  await openAndTakeControl(page);
  await showRail(page);
  await expect(page.getByRole("button", { name: "Details" })).toHaveCount(0);
});

test("the device view has no vertical scroll at 1280x800", async ({ page }) => {
  await openAndTakeControl(page);
  // The layout is final once uPlot has built the canvas: the plot fills the space the view leaves it.
  await page.waitForFunction(() => {
    const canvas = document.querySelector('[data-stream="spectrum"] canvas') as HTMLCanvasElement | null;
    return canvas !== null && canvas.width > 0;
  });
  // The page never scrolls and nothing is clipped: the document, the screen and the plot zone all fit their box
  // (the rail is the one region allowed to scroll, doc/webui.md#workspace).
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
  await openAndTakeControl(page);
  // Self test carries no tag, so the Setup chip holds it (doc/webui.md#screens).
  await openGroup(page, "Setup");
  await page.getByRole("button", { name: "Self test" }).click();
  // The chip closes again, and the strip in the card keeps showing the operation (doc/plan.md#p5l).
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
  await openAndTakeControl(page);
  await openGroup(page, "Setup");
  const rail = page.locator(".rail-cards");
  expect(await rail.evaluate((el) => el.scrollHeight > el.clientHeight)).toBe(true);
  const overflow = await page.evaluate(() => document.documentElement.scrollHeight - window.innerHeight);
  expect(overflow).toBeLessThanOrEqual(0);
});