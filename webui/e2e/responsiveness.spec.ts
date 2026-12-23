import { expect, test, type Page } from "@playwright/test";
import { boxOf, openAndTakeControl, openGroup } from "./helpers";

// The UI stays responsive while a fast stream runs. The sim's sweeps reach their 10 ms floor at sweep time 0.01, so the
// spectrum stream runs at ~100 frames/s. Every wait stays within 10 s.

// Each test holds fixed measurement windows of seconds on top of its setup, on a page that draws ~100 frames/s.
test.describe.configure({ timeout: 30_000 });

/** The page globals the tests read: the app's debug marks and the test's own rAF counter. */
interface MarkedWindow {
  __rfb_perf?: Record<string, { count: number; total: number; max: number }>;
  __rafCount?: number;
}

/**
 * Puts the sim into its fastest stream: the sweep time field is read-only while its auto switch is on, and the write
 * turns the auto switch off on its own.
 *
 * @param page the page to drive
 */
async function makeStreamFast(page: Page): Promise<void> {
  // The sweep time controls live in the Sweep group.
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  if (await auto.isChecked()) {
    await auto.click();
  }
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("0.01 s");
  await sweepTime.press("Enter");
  // The field splits into mantissa and unit column: 0.01 s reads back as 10 ms.
  await expect
    .poll(async () => boxOf(page, "Sweep time"), { timeout: 10_000 })
    .toEqual({ value: "10", unit: "ms" });
}

/**
 * Puts the sweep time auto switch back on, so the device keeps its fast auto sweeps for the tests that follow.
 *
 * @param page the page to drive
 */
async function restoreAuto(page: Page): Promise<void> {
  // The other test may have left another group open; openGroup keeps the open one open.
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  if (!(await auto.isChecked())) {
    await auto.click();
  }
}

test("a Center write shows its value within 200 ms while a fast stream runs", async ({ page }) => {
  // The frames that reach the browser, to show the stream runs while the write is measured; the listener goes before
  // the page connects, as the specs of sim.spec.ts do.
  let frames = 0;
  page.on("websocket", (ws) => {
    ws.on("framereceived", (frame) => {
      if (typeof frame.payload !== "string") {
        frames += 1;
      }
    });
  });
  await openAndTakeControl(page);
  await makeStreamFast(page);
  await page.waitForTimeout(300);
  // A setup write to a known value: the measured write must differ from what the field shows; Center lives in
  // Frequency.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("98M");
  await center.press("Enter");
  await expect
    .poll(async () => boxOf(page, "Center"), { timeout: 10_000 })
    .toEqual({ value: "98", unit: "MHz" });
  await center.fill("101M");
  // The page times itself, from the key to the frame that shows the read-back: the mantissa "101" in the box, "MHz" in
  // the unit column. A clock in the test's process would add its own round trips to the figure.
  await center.evaluate((input: HTMLInputElement) => {
    const unit = input.closest(".prow")?.querySelector(".unitcol");
    (window as unknown as { __shown: Promise<number> }).__shown = new Promise((resolve) => {
      const pressed = (): void => {
        const begin = performance.now();
        const look = (): void => {
          if (input.value === "101" && unit?.textContent === "MHz") {
            resolve(performance.now() - begin);
          } else {
            requestAnimationFrame(look);
          }
        };
        requestAnimationFrame(look);
      };
      input.addEventListener("keydown", pressed, { capture: true, once: true });
    });
  });
  await center.press("Enter");
  const shownMs = await page.evaluate(() => (window as unknown as { __shown: Promise<number> }).__shown);
  expect(shownMs).toBeLessThan(200); // the 200 ms target
  // The stream kept running at its fast rate while and after the write.
  await page.waitForTimeout(200);
  expect(frames).toBeGreaterThanOrEqual(5);
  await restoreAuto(page);
});

test("the plot redraws at most once per animation frame and only with the latest frame", async ({ page }) => {
  await page.addInitScript(() => {
    const w = window as unknown as MarkedWindow;
    w.__rfb_perf = {};
    w.__rafCount = 0;
    const tick = () => {
      w.__rafCount = (w.__rafCount ?? 0) + 1;
      requestAnimationFrame(tick);
    };
    requestAnimationFrame(tick);
  });
  await openAndTakeControl(page);
  await makeStreamFast(page);
  await page.waitForTimeout(1_000); // the stream runs at ~100 frames/s
  await page.evaluate(() => {
    const w = window as unknown as MarkedWindow;
    w.__rfb_perf = {};
    w.__rafCount = 0;
  });
  await page.waitForTimeout(3_000);
  const counts = await page.evaluate(() => {
    const w = window as unknown as MarkedWindow;
    return {
      decode: w.__rfb_perf?.decode?.count ?? 0,
      plot: w.__rfb_perf?.plot?.count ?? 0,
      raf: w.__rafCount ?? 0,
    };
  });
  // The plot mark counts the effect runs that reach the data, one per redraw; the rAF counter the animation frames.
  expect(counts.decode).toBeGreaterThan(100); // the stream is fast: ~100 frames/s over 3 s
  expect(counts.plot).toBeLessThanOrEqual(counts.raf + 20); // at most one redraw per animation frame
  expect(counts.plot).toBeLessThan(counts.decode); // frames between two redraws are dropped, the newest drawn only
  expect(counts.plot).toBeGreaterThan(100); // and the plot does draw
  await restoreAuto(page);
});