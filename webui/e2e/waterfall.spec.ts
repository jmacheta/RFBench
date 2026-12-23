import { expect, test, type Locator, type Page } from "@playwright/test";
import { hideWaterfall, openAndTakeControl, openGroup, openSim, showWaterfall } from "./helpers";
import { waterfall_min_height } from "../src/lib/waterfall";

/**
 * Writes settings as a controller of its own over the shared server: take control, write, and leave, which releases
 * the control again. The sim's second trace has no switch of its own until the channel is on, so the specs enable it
 * this way.
 *
 * @param page the page to drive
 * @param device the device's session id
 * @param changes the changes
 */
async function controlWrite(page: Page, device: string, changes: [string, unknown][]): Promise<void> {
  await page.evaluate(
    ([dev, ch]) =>
      new Promise<void>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: "device.take_control", params: { device: dev } }));
          } else if (message.id === 2) {
            socket.send(JSON.stringify({ id: 3, method: "device.write", params: { device: dev, changes: ch } }));
          } else if (message.id === 3) {
            socket.close();
            if (message.error !== undefined) {
              reject(new Error(JSON.stringify(message.error)));
            } else {
              resolve();
            }
          }
        };
      }),
    [device, changes] as [string, [string, unknown][]],
  );
}

/** The session id of the device the page stands on. */
function deviceId(page: Page): string {
  return new URL(page.url()).hash.slice("#/device/".length);
}

/** The number of distinct non-transparent packed pixels of a canvas's top rows. */
async function colorCount(canvas: Locator): Promise<number> {
  return canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 5).data;
    return new Set(Array.from(new Uint32Array(data.buffer)).filter((pixel) => pixel !== 0)).size;
  });
}

// The waterfall on the sim's spectrum stream. Every wait stays within 10 s.

test("the waterfall switch shows the canvas, fills it with rows, hides it and is remembered", async ({ page }) => {
  await openAndTakeControl(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvas).toHaveCount(0);
  await showWaterfall(page);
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
  await hideWaterfall(page);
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
  await span.fill("20000000 Hz");
  await span.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toHaveAttribute("data-x-min", /./, { timeout: 10_000 });
  await showWaterfall(page);
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(5);
  const clears = Number(await canvas.getAttribute("data-clears"));
  await span.fill("40000000 Hz");
  await span.press("Enter");
  await expect(plot).toHaveAttribute("data-x-min", "78", { timeout: 10_000 });
  await expect.poll(async () => Number(await canvas.getAttribute("data-clears")), { timeout: 10_000 }).toBeGreaterThan(clears);
  await hideWaterfall(page);
});

test("screenshots of the plot with the waterfall on, light and dark", async ({ page }) => {
  test.setTimeout(30_000); // two schemes, each waiting for more than 100 sweeps to arrive
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await openAndTakeControl(page);
    await page.setViewportSize({ width: 1280, height: 800 });
    await showWaterfall(page);
    await page.keyboard.press("Escape"); // the rail stands aside: the screenshot shows the plots
    const canvas = page.locator('canvas[data-waterfall="spectrum"]');
    await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(100);
    await page.screenshot({ path: `test-results/waterfall-${scheme}.png` });
    await hideWaterfall(page);
  }
});

test("the Display popup of a waterfall tile sets its rows, palette and scale, and a reload keeps them", async ({ page }) => {
  await openAndTakeControl(page);
  await showWaterfall(page);
  await page.keyboard.press("Escape"); // the rail stands aside: its overlay would cover the tile's Display button
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvas).toBeVisible();
  expect(await canvas.evaluate((el: HTMLCanvasElement) => el.height)).toBe(300);
  await page.getByRole("button", { name: "Display" }).click();
  const popup = page.getByRole("group", { name: "Waterfall display settings" });
  // The floor and ceiling apply only when the level axis is not followed.
  await expect(popup.getByLabel("Floor")).toBeDisabled();
  await popup.getByLabel("Follow level axis").uncheck();
  await popup.getByLabel("Floor").fill("-90");
  await popup.getByLabel("Floor").press("Tab");
  await popup.getByLabel("Ceiling").fill("-30");
  await popup.getByLabel("Ceiling").press("Tab");
  await popup.getByLabel("Palette").selectOption("gray");
  await popup.getByLabel("Rows").fill("80");
  await popup.getByLabel("Rows").press("Tab");
  await expect.poll(() => canvas.evaluate((el: HTMLCanvasElement) => el.height)).toBe(80);
  await expect(page.locator("section.tile .bar").first()).toContainText("−90");
  // Gray rows: every pixel has equal red, green and blue.
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(3);
  const gray = await canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 1).data;
    return Array.from({ length: el.width }, (_, index) => data[4 * index] === data[4 * index + 1] && data[4 * index] === data[4 * index + 2]).every(Boolean);
  });
  expect(gray).toBe(true);
  await page.reload();
  await expect(canvas).toBeVisible({ timeout: 10_000 });
  expect(await canvas.evaluate((el: HTMLCanvasElement) => el.height)).toBe(80);
  await page.getByRole("button", { name: "Display" }).click();
  await expect(page.getByLabel("Palette")).toHaveValue("gray");
  await hideWaterfall(page);
});

test("a multi-channel stream stacks one waterfall per channel, labelled, with a cursor readout", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  // A single channel shows no label strip.
  await expect(page.locator(".wf-label")).toHaveCount(0);
  const device = deviceId(page);
  // The sim's second trace joins the stream.
  await controlWrite(page, device, [["trace[2].enabled", true]]);
  try {
    const first = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[1]"]');
    const second = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[2]"]');
    await expect(second).toBeVisible({ timeout: 10_000 });
    await expect(first).toBeVisible();
    // One waterfall per channel, each labelled with the channel's name as the trace legend names it, at equal heights.
    await expect(page.locator(".wf-label")).toHaveText(["trace[1]", "trace[2]"]);
    const boxes = page.locator(".canvas-box");
    const top = (await boxes.nth(0).boundingBox())?.height ?? 0;
    const bottom = (await boxes.nth(1).boundingBox())?.height ?? 0;
    expect(Math.abs(top - bottom)).toBeLessThanOrEqual(1);
    // A tile too short for both waterfalls keeps the minimum height per waterfall and scrolls.
    await page.setViewportSize({ width: 1280, height: 540 });
    await expect
      .poll(async () => page.locator(".stack").evaluate((el: HTMLElement) => el.scrollHeight - el.clientHeight), { timeout: 5_000 })
      .toBeGreaterThan(0);
    const blockHeight = await page.locator(".wf-block").first().evaluate((el: HTMLElement) => el.getBoundingClientRect().height);
    expect(blockHeight).toBeGreaterThanOrEqual(waterfall_min_height - 1);
    await page.setViewportSize({ width: 1280, height: 720 });
    // Both fill with rows of more than one colour.
    await expect.poll(async () => Number((await second.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(30);
    expect(await colorCount(first)).toBeGreaterThan(1);
    expect(await colorCount(second)).toBeGreaterThan(1);
    // The cursor readout names the channel, the frequency, the time and the level of the row under the pointer.
    await second.scrollIntoViewIfNeeded();
    const box = (await second.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    await page.mouse.move(box.x + box.width / 2, box.y + box.height * 0.05);
    const readout = page.locator('[data-testid="waterfall-cursor"]');
    await expect(readout).toBeVisible();
    await expect(readout).toContainText(/^trace\[2\] · .+ MHz · \d\d:\d\d:\d\d · .+ dBm$/);
    await first.scrollIntoViewIfNeeded();
    const box1 = (await first.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    await page.mouse.move(box1.x + box1.width / 2, box1.y + box1.height * 0.05);
    await expect(readout).toContainText(/^trace\[1\] · /);
    // The readout reads a row with the level and the unit the row was drawn with: with the device stopped the rows
    // stand still, and a palette change leaves the readout's level untouched.
    await controlWrite(page, device, [["continuous", false]]);
    // The rows stand still: two reads of data-rows agree.
    await expect
      .poll(async () => {
        const before = Number((await second.getAttribute("data-rows")) ?? -1);
        await page.waitForTimeout(250);
        return Number((await second.getAttribute("data-rows")) ?? -1) === before && before > 0;
      }, { timeout: 10_000 })
      .toBe(true);
    await second.scrollIntoViewIfNeeded();
    const box2 = (await second.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    const point = { x: box2.x + box2.width / 2, y: box2.y + box2.height * 0.05 };
    await page.mouse.move(point.x, point.y);
    await expect(readout).toBeVisible();
    const levelBefore = (await readout.textContent())?.match(/· (−?[\d,]+) dBm$/)?.[1] ?? "";
    expect(levelBefore).not.toBe("");
    await page.getByRole("button", { name: "Display" }).click();
    const popup = page.getByRole("group", { name: "Waterfall display settings" });
    await popup.getByLabel("Palette").selectOption("gray");
    await page.getByRole("button", { name: "Display" }).click(); // the popup closes
    await page.mouse.move(point.x, point.y);
    await expect(readout).toBeVisible();
    const levelAfter = (await readout.textContent())?.match(/· (−?[\d,]+) dBm$/)?.[1] ?? "";
    expect(levelAfter).toBe(levelBefore);
    await controlWrite(page, device, [["continuous", true]]);
    // The sim goes back to its single channel.
    await controlWrite(page, device, [["trace[2].enabled", false]]);
    await expect(second).toHaveCount(0, { timeout: 10_000 });
    await expect(page.locator(".wf-label")).toHaveCount(0);
    await hideWaterfall(page);
  } finally {
    // A failed check must not leave the shared sim stopped or with its second trace on for the next test.
    await controlWrite(page, device, [["continuous", true]]).catch(() => {});
    await controlWrite(page, device, [["trace[2].enabled", false]]).catch(() => {});
  }
});

test("the cursor readout names the true level of a pixel clamped outside the scale", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  await page.keyboard.press("Escape"); // the rail stands aside: its overlay would cover the tile's Display button
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(30);
  await page.getByRole("button", { name: "Display" }).click();
  const popup = page.getByRole("group", { name: "Waterfall display settings" });
  await popup.getByLabel("Follow level axis").uncheck();
  await popup.getByLabel("Floor").fill("-90");
  await popup.getByLabel("Floor").press("Tab");
  await popup.getByLabel("Ceiling").fill("-80");
  await popup.getByLabel("Ceiling").press("Tab");
  // Three more rows: the row under the cursor was then drawn with the fixed scale, where the noise stands below the
  // floor and its pixel takes the first colour.
  const rowsAtCeiling = Number((await canvas.getAttribute("data-rows")) ?? 0);
  if (rowsAtCeiling <= 297) {
    await expect
      .poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0) >= rowsAtCeiling + 3, { timeout: 5_000 })
      .toBe(true);
  }
  // The readout names the true level of that pixel, not the floor's.
  const box = (await canvas.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.move(box.x + box.width * 0.1, box.y + box.height * 0.004);
  const readout = page.locator('[data-testid="waterfall-cursor"]');
  await expect(readout).toBeVisible();
  const level = Number((await readout.textContent())?.match(/· (−?[\d,]+) dBm$/)?.[1]?.replace(",", ".").replace("−", "-") ?? Number.NaN);
  expect(level).toBeLessThan(-105);
  await hideWaterfall(page);
});

test("screenshots of the multi-channel waterfall, light and dark", async ({ page }) => {
  test.setTimeout(30_000); // two schemes, each waiting for more than 100 sweeps to arrive
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await openSim(page);
    await page.setViewportSize({ width: 1280, height: 800 });
    await showWaterfall(page);
    const device = deviceId(page);
    await controlWrite(page, device, [["trace[2].enabled", true]]);
    try {
      await page.keyboard.press("Escape"); // the rail stands aside: the screenshot shows the plots
      const second = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[2]"]');
      await expect.poll(async () => Number((await second.getAttribute("data-rows")) ?? 0), { timeout: 10_000 }).toBeGreaterThan(100);
      await page.screenshot({ path: `test-results/waterfall-channels-${scheme}.png` });
    } finally {
      await hideWaterfall(page).catch(() => {});
      // The sim goes back to its single channel for the next run.
      await controlWrite(page, device, [["trace[2].enabled", false]]).catch(() => {});
    }
  }
});
