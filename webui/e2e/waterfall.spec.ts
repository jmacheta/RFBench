import { expect, test } from "@playwright/test";
import { openAndTakeControl, openGroup } from "./helpers";

// The waterfall of doc/webui.md#screens on the sim's spectrum stream. Every wait stays within 10 s.

test("the waterfall switch shows the canvas, fills it with rows, hides it and is remembered", async ({ page }) => {
  await openAndTakeControl(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvas).toHaveCount(0);
  const toggle = page.getByRole("checkbox", { name: "Waterfall" });
  await toggle.check();
  await expect(canvas).toBeVisible();
  // A few rows arrive and the canvas holds more than one colour.
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(5);
  const colors = await canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 5).data;
    return new Set(new Uint32Array(data.buffer)).size;
  });
  expect(colors).toBeGreaterThan(8);
  // The canvas sits under the plot area, same left edge and width.
  const aligned = await page.evaluate(() => {
    const over = document.querySelector('[data-stream="spectrum"] .u-over')!.getBoundingClientRect();
    const box = document.querySelector('canvas[data-waterfall="spectrum"]')!.getBoundingClientRect();
    return [Math.abs(over.left - box.left), Math.abs(over.width - box.width)];
  });
  expect(aligned[0]).toBeLessThanOrEqual(1);
  expect(aligned[1]).toBeLessThanOrEqual(1);
  // The choice survives a reload of the device screen.
  await page.reload();
  await expect(page.locator('canvas[data-waterfall="spectrum"]')).toBeVisible({ timeout: 10_000 });
  await page.getByRole("checkbox", { name: "Waterfall" }).uncheck();
  await expect(page.locator('canvas[data-waterfall="spectrum"]')).toHaveCount(0);
});

test("a window change clears the waterfall", async ({ page }) => {
  await openAndTakeControl(page);
  await openGroup(page, "Bandwidth");
  const rbwAuto = page.getByLabel("RBW auto");
  if (!(await rbwAuto.isChecked())) {
    await rbwAuto.click();
  }
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("98M");
  await center.press("Enter");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("20000000");
  await span.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toHaveAttribute("data-x-min", /./, { timeout: 10_000 });
  const toggle = page.getByRole("checkbox", { name: "Waterfall" });
  await toggle.check();
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(5);
  const clears = Number(await canvas.getAttribute("data-clears"));
  await span.fill("40000000");
  await span.press("Enter");
  await expect(plot).toHaveAttribute("data-x-min", "78", { timeout: 10_000 });
  await expect.poll(async () => Number(await canvas.getAttribute("data-clears")), { timeout: 10_000 }).toBeGreaterThan(clears);
  await toggle.uncheck();
});

test("screenshots of the plot with the waterfall on, light and dark", async ({ page }) => {
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await openAndTakeControl(page);
    await page.setViewportSize({ width: 1280, height: 800 });
    const toggle = page.getByRole("checkbox", { name: "Waterfall" });
    await toggle.check();
    const canvas = page.locator('canvas[data-waterfall="spectrum"]');
    await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(100);
    await page.screenshot({ path: `test-results/waterfall-${scheme}.png` });
    await toggle.uncheck();
  }
});
