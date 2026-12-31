import { expect, test, type Locator, type Page } from "@playwright/test";
import { hideWaterfall, openSim, openGroup, showWaterfall } from "./helpers";
import { waterfall_min_height } from "../src/lib/waterfall";

/** As a client of its own over the shared server. */
async function writeSettings(page: Page, device: string, changes: [string, unknown][]): Promise<void> {
  await page.evaluate(
    ([dev, ch]) =>
      new Promise<void>((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { protocol: 2 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: "device.write", params: { device: dev, changes: ch } }));
          } else if (message.id === 2) {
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

/** Distinct non-transparent pixels of the top rows. */
async function colorCount(canvas: Locator): Promise<number> {
  return canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 5).data;
    return new Set(Array.from(new Uint32Array(data.buffer)).filter((pixel) => pixel !== 0)).size;
  });
}

test("the waterfall switch shows the canvas, fills it with rows, hides it and is remembered", async ({ page }) => {
  await openSim(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible();
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvas).toHaveCount(0);
  await showWaterfall(page);
  await expect(canvas).toBeVisible();
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(5);
  const colors = await canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 5).data;
    return new Set(new Uint32Array(data.buffer)).size;
  });
  expect(colors).toBeGreaterThan(8);
  const aligned = await page.evaluate(() => {
    const over = document.querySelector('[data-stream="spectrum"] .u-over')!.getBoundingClientRect();
    const box = document.querySelector('canvas[data-waterfall="spectrum"]')!.getBoundingClientRect();
    return [Math.abs(over.left - box.left), Math.abs(over.width - box.width)];
  });
  expect(aligned[0]).toBeLessThanOrEqual(1);
  expect(aligned[1]).toBeLessThanOrEqual(1);
  await page.reload();
  await expect(page.locator('canvas[data-waterfall="spectrum"]')).toBeVisible();
  await hideWaterfall(page);
  await expect(page.locator('canvas[data-waterfall="spectrum"]')).toHaveCount(0);
});

test("a window change clears the waterfall", async ({ page }) => {
  await openSim(page);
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
  await expect(plot).toHaveAttribute("data-x-min", /./);
  await showWaterfall(page);
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(5);
  const clears = Number(await canvas.getAttribute("data-clears"));
  await span.fill("40000000 Hz");
  await span.press("Enter");
  await expect(plot).toHaveAttribute("data-x-min", "78");
  await expect.poll(async () => Number(await canvas.getAttribute("data-clears"))).toBeGreaterThan(clears);
  await hideWaterfall(page);
});

test("screenshots of the plot with the waterfall on, light and dark", async ({ page }) => {
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await openSim(page);
    await page.setViewportSize({ width: 1280, height: 800 });
    await showWaterfall(page);
    await page.keyboard.press("Escape");
    const canvas = page.locator('canvas[data-waterfall="spectrum"]');
    await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(100);
    await page.screenshot({ path: `test-results/waterfall-${scheme}.png` });
    await hideWaterfall(page);
  }
});

test("the Display popup of a waterfall tile sets its rows, palette and scale, and a reload keeps them", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  await page.keyboard.press("Escape"); // the rail's overlay would cover the tile's Display button
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect(canvas).toBeVisible();
  expect(await canvas.evaluate((el: HTMLCanvasElement) => el.height)).toBe(300);
  await page.getByRole("button", { name: "Display" }).click();
  const popup = page.getByRole("group", { name: "Waterfall display settings" });
  // They apply only when the level axis is not followed.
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
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(3);
  const gray = await canvas.evaluate((el: HTMLCanvasElement) => {
    const data = el.getContext("2d")!.getImageData(0, 0, el.width, 1).data;
    return Array.from({ length: el.width }, (_, index) => data[4 * index] === data[4 * index + 1] && data[4 * index] === data[4 * index + 2]).every(Boolean);
  });
  expect(gray).toBe(true);
  await page.reload();
  await expect(canvas).toBeVisible();
  expect(await canvas.evaluate((el: HTMLCanvasElement) => el.height)).toBe(80);
  await page.getByRole("button", { name: "Display" }).click();
  await expect(page.getByLabel("Palette")).toHaveValue("gray");
  await page.keyboard.press("Escape");
  await expect(page.getByRole("group", { name: "Waterfall display settings" })).toBeHidden();
  await hideWaterfall(page);
});

test("a multi-channel stream stacks one waterfall per channel, labelled, with a cursor readout", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  // A single channel shows no label strip.
  await expect(page.locator(".wf-label")).toHaveCount(0);
  const device = "sim_sim-1"; // the session id of sim:analyzer
  await writeSettings(page, device, [["trace[2].enabled", true]]);
  try {
    const first = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[1]"]');
    const second = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[2]"]');
    await expect(second).toBeVisible();
    await expect(first).toBeVisible();
    // As the trace legend names them, at equal heights.
    await expect(page.locator(".wf-label")).toHaveText(["Trace 1", "Trace 2"]);
    const boxes = page.locator(".canvas-box");
    const top = (await boxes.nth(0).boundingBox())?.height ?? 0;
    const bottom = (await boxes.nth(1).boundingBox())?.height ?? 0;
    expect(Math.abs(top - bottom)).toBeLessThanOrEqual(1);
    // Too short for both waterfalls: each keeps its minimum height and the tile scrolls.
    await page.setViewportSize({ width: 1280, height: 540 });
    await expect
      .poll(async () => page.locator(".stack").evaluate((el: HTMLElement) => el.scrollHeight - el.clientHeight))
      .toBeGreaterThan(0);
    const blockHeight = await page.locator(".wf-block").first().evaluate((el: HTMLElement) => el.getBoundingClientRect().height);
    expect(blockHeight).toBeGreaterThanOrEqual(waterfall_min_height - 1);
    await page.setViewportSize({ width: 1280, height: 720 });
    await expect.poll(async () => Number((await second.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(30);
    expect(await colorCount(first)).toBeGreaterThan(1);
    expect(await colorCount(second)).toBeGreaterThan(1);
    await second.scrollIntoViewIfNeeded();
    const box = (await second.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    await page.mouse.move(box.x + box.width / 2, box.y + box.height * 0.05);
    const readout = page.locator('[data-testid="waterfall-cursor"]');
    await expect(readout).toBeVisible();
    await expect(readout).toContainText(/^Trace 2 · .+ MHz · \d\d:\d\d:\d\d · .+ dBm$/);
    await first.scrollIntoViewIfNeeded();
    const box1 = (await first.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    await page.mouse.move(box1.x + box1.width / 2, box1.y + box1.height * 0.05);
    await expect(readout).toContainText(/^Trace 1 · /);
    // The readout uses the level and unit the row was drawn with: a palette change leaves it untouched.
    await writeSettings(page, device, [["continuous", false]]);
    await expect
      .poll(async () => {
        const before = Number((await second.getAttribute("data-rows")) ?? -1);
        await page.waitForTimeout(250);
        return Number((await second.getAttribute("data-rows")) ?? -1) === before && before > 0;
      })
      .toBe(true);
    await second.scrollIntoViewIfNeeded();
    const box2 = (await second.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
    const point = { x: box2.x + box2.width / 2, y: box2.y + box2.height * 0.05 };
    await page.mouse.move(point.x, point.y);
    await expect(readout).toBeVisible();
    const levelBefore = (await readout.textContent())?.match(/· (−?[\d.]+) dBm$/)?.[1] ?? "";
    expect(levelBefore).not.toBe("");
    await page.getByRole("button", { name: "Display" }).click();
    const popup = page.getByRole("group", { name: "Waterfall display settings" });
    await popup.getByLabel("Palette").selectOption("gray");
    await page.getByRole("button", { name: "Display" }).click();
    await page.mouse.move(point.x, point.y);
    await expect(readout).toBeVisible();
    const levelAfter = (await readout.textContent())?.match(/· (−?[\d.]+) dBm$/)?.[1] ?? "";
    expect(levelAfter).toBe(levelBefore);
    await writeSettings(page, device, [["continuous", true]]);
    await writeSettings(page, device, [["trace[2].enabled", false]]);
    await expect(second).toHaveCount(0);
    await expect(page.locator(".wf-label")).toHaveCount(0);
    await hideWaterfall(page);
  } finally {
    // A failed check must not leave the shared sim stopped or with its second trace on.
    await writeSettings(page, device, [["continuous", true]]).catch(() => {});
    await writeSettings(page, device, [["trace[2].enabled", false]]).catch(() => {});
  }
});

test("the cursor readout names the true level of a pixel clamped outside the scale", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  await page.keyboard.press("Escape"); // the rail's overlay would cover the tile's Display button
  const canvas = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(30);
  await page.getByRole("button", { name: "Display" }).click();
  const popup = page.getByRole("group", { name: "Waterfall display settings" });
  await popup.getByLabel("Follow level axis").uncheck();
  await popup.getByLabel("Floor").fill("-90");
  await popup.getByLabel("Floor").press("Tab");
  await popup.getByLabel("Ceiling").fill("-80");
  await popup.getByLabel("Ceiling").press("Tab");
  // The row under the cursor was then drawn with the fixed scale, where the noise stands below the floor.
  const rowsAtCeiling = Number((await canvas.getAttribute("data-rows")) ?? 0);
  if (rowsAtCeiling <= 297) {
    await expect
      .poll(async () => Number((await canvas.getAttribute("data-rows")) ?? 0) >= rowsAtCeiling + 3)
      .toBe(true);
  }
  // The true level of that pixel, not the floor's.
  const box = (await canvas.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.move(box.x + box.width * 0.1, box.y + box.height * 0.004);
  const readout = page.locator('[data-testid="waterfall-cursor"]');
  await expect(readout).toBeVisible();
  const level = Number((await readout.textContent())?.match(/· (−?[\d.]+) dBm$/)?.[1]?.replace("−", "-") ?? Number.NaN);
  expect(level).toBeLessThan(-105);
  await hideWaterfall(page);
});

test("screenshots of the multi-channel waterfall, light and dark", async ({ page }) => {
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await openSim(page);
    await page.setViewportSize({ width: 1280, height: 800 });
    await showWaterfall(page);
    const device = "sim_sim-1"; // the session id of sim:analyzer
    await writeSettings(page, device, [["trace[2].enabled", true]]);
    try {
      await page.keyboard.press("Escape");
      const second = page.locator('canvas[data-waterfall="spectrum"][data-channel="trace[2]"]');
      await expect.poll(async () => Number((await second.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(100);
      await page.screenshot({ path: `test-results/waterfall-channels-${scheme}.png` });
    } finally {
      await hideWaterfall(page).catch(() => {});
      await writeSettings(page, device, [["trace[2].enabled", false]]).catch(() => {});
    }
  }
});

test("a drag of the colour bar moves the scale and opens nothing, a right drag moves nothing", async ({ page }) => {
  await openSim(page);
  await showWaterfall(page);
  await page.keyboard.press("Escape");
  const bar = page.getByRole("button", { name: "Colour scale" }).first();
  const lowest = page.locator("section.tile .bar span").first();
  await expect(lowest).toHaveText(/\d/);
  const settings = page.getByRole("group", { name: "Waterfall display settings" });
  const box = (await bar.boundingBox())!;
  const y = box.y + box.height / 2;
  const drag = async (button: "left" | "right"): Promise<void> => {
    await page.mouse.move(box.x + box.width * 0.4, y);
    await page.mouse.down({ button });
    await page.mouse.move(box.x + box.width * 0.7, y, { steps: 3 });
    await page.mouse.up({ button });
  };
  const before = (await lowest.textContent())!;
  await drag("left");
  await expect(lowest).not.toHaveText(before);
  await expect(settings).toBeHidden();
  const moved = (await lowest.textContent())!;
  await page.getByRole("button", { name: "Colour scale" }).first().dispatchEvent("pointerdown", { button: 2, clientX: box.x, pointerId: 1 });
  await page.mouse.move(box.x + box.width * 0.2, y, { steps: 3 });
  await expect(lowest).toHaveText(moved);
  await bar.click();
  await expect(settings).toBeVisible();
});
