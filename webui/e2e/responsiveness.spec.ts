import { expect, test, type Page } from "@playwright/test";
import { boxOf, openSim, openGroup } from "./helpers";

// The sim's sweeps reach their 10 ms floor at sweep time 0.01: ~100 frames/s.

// Each test holds fixed measurement windows of seconds on top of its setup.
test.describe.configure({ timeout: 30_000 });

interface MarkedWindow {
  __rfb_perf?: Record<string, { count: number; total: number; max: number }>;
  __rafCount?: number;
}

/** The write turns the auto switch off on its own. */
async function makeStreamFast(page: Page): Promise<void> {
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  if (await auto.isChecked()) {
    await auto.click();
  }
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("0.01 s");
  await sweepTime.press("Enter");
  await expect
    .poll(async () => boxOf(page, "Sweep time"), { timeout: 10_000 })
    .toEqual({ value: "10", unit: "ms" });
}

/** For the tests that follow. */
async function restoreAuto(page: Page): Promise<void> {
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  if (!(await auto.isChecked())) {
    await auto.click();
  }
}

test("a Center write shows its value within 200 ms while a fast stream runs", async ({ page }) => {
  let frames = 0;
  page.on("websocket", (ws) => {
    ws.on("framereceived", (frame) => {
      if (typeof frame.payload !== "string") {
        frames += 1;
      }
    });
  });
  await openSim(page);
  await makeStreamFast(page);
  await page.waitForTimeout(300);
  // The measured write must differ from what the field shows.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("98M");
  await center.press("Enter");
  await expect
    .poll(async () => boxOf(page, "Center"), { timeout: 10_000 })
    .toEqual({ value: "98", unit: "MHz" });
  await center.fill("101M");
  // The page times itself: a clock in the test's process would add its own round trips.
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
  await openSim(page);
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
  // The plot mark counts one per redraw, the rAF counter the animation frames.
  expect(counts.decode).toBeGreaterThan(100); // ~100 frames/s over 3 s
  expect(counts.plot).toBeLessThanOrEqual(counts.raf + 20); // at most one redraw per animation frame
  expect(counts.plot).toBeLessThan(counts.decode); // frames between two redraws are dropped
  expect(counts.plot).toBeGreaterThan(100); // and the plot does draw
  await restoreAuto(page);
});