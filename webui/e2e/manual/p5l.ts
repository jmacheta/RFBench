// The P5l final screenshots (doc/plan.md#p5l): the device list, the device panel with no group open and the panel
// with the Frequency group open, in both colour schemes and at both viewports of the requirement (1280×800 and
// 1920×1080), in build/p5l/. The six names without a size suffix are the 1280×800 shots; the 1920×1080 shots carry
// the `-1920x1080` suffix. Not part of CTest: run it with `node webui/e2e/manual/p5l.ts` from the repository root.
// The script starts `rfb serve` on 18093 itself and stops it by its PID, because one shell command cannot reach a
// server started by another. No hardware: the sim plugin only.
import { chromium } from "playwright";
import { spawn, type ChildProcess } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18093";
const shots = fileURLToPath(new URL("../../../build/p5l/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5l_serve.log", import.meta.url)), "w");

// The annotation keeps `server` a plain ChildProcess: the mixed stdio overloads intersect to never.
const server: ChildProcess = spawn(
  `${repoRoot}build/native-linux/Debug/rfb`,
  ["serve", "--port", "18093", "--webui", `${repoRoot}build/native-linux/Debug/webui`],
  { cwd: repoRoot, stdio: ["ignore", log, log] },
);

/**
 * Waits until the server answers on its port or the deadline passes.
 *
 * @param seconds the time limit of the wait
 */
async function waitServer(seconds: number): Promise<void> {
  const deadline = Date.now() + seconds * 1000;
  while (Date.now() < deadline) {
    const answer = await fetch(base).catch(() => null);
    if (answer !== null) {
      return;
    }
    await new Promise((resolve) => setTimeout(resolve, 200));
  }
  throw new Error("rfb serve did not answer on 18093");
}

/** The two colour schemes and the two viewports, in screenshot order. */
const schemes = ["light", "dark"] as const;
const viewports = [
  { width: 1280, height: 800, suffix: "" },
  { width: 1920, height: 1080, suffix: "-1920x1080" },
] as const;

let debugPage: import("playwright").Page | null = null;
try {
  await waitServer(20);
  const browser = await chromium.launch();
  const page = await browser.newPage();
  debugPage = page;

  for (const scheme of schemes) {
    for (const viewport of viewports) {
      await page.setViewportSize({ width: viewport.width, height: viewport.height });
      // The device list in this scheme and viewport.
      await page.goto(`${base}/?scheme=${scheme}`);
      // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
      // The discovered devices table only: an earlier run may leave the sim open, and its row would match too.
      const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
      await discovered.waitFor({ timeout: 10_000 });
      await discovered.getByRole("row").filter({ hasText: "sim:analyzer" }).first().waitFor({ timeout: 10_000 });
      // The pointer stays where the last click left it and would hover a key in the next screenshot.
      await page.mouse.move(2, 2);
      await page.screenshot({ path: `${shots}final-${scheme}-list${viewport.suffix}.png` });

      // The sim analyzer panel: open it and let the plot fill with frames; no group is open yet.
      const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" }).first();
      await row.getByRole("button", { name: /Open sim:analyzer/ }).click();
      await page.waitForURL(/#\/device\//, { timeout: 10_000 });
      const plot = page.locator('[data-stream="spectrum"]');
      await plot.waitFor({ timeout: 10_000 });
      // The plot draws once frames arrive; the canvas has a size once uPlot built it.
      await page.waitForFunction(() => {
        const canvas = document.querySelector<HTMLCanvasElement>('[data-stream="spectrum"] canvas');
        return canvas !== null && canvas.width > 0;
      }, undefined, { timeout: 10_000 });
      await page.mouse.move(2, 2);
      await page.screenshot({ path: `${shots}final-${scheme}-panel${viewport.suffix}.png` });

      // The rail with the Frequency chip open: the card shows the chip's fields under its key (doc/webui.md#workspace).
      // The rail is hidden by default; the one ☰ brings it as an overlay.
      const rail = page.getByRole("button", { name: "Show the device rail" });
      if (await rail.isVisible()) {
        await rail.click();
      }
      await page.getByRole("button", { name: "Frequency", exact: true }).click();
      await page.getByLabel("Center", { exact: true }).first().waitFor({ timeout: 5_000 });
      await page.mouse.move(2, 2);
      await page.screenshot({ path: `${shots}final-${scheme}-frequency${viewport.suffix}.png` });
    }
  }

  await browser.close();
  console.log(`screenshots in ${shots}`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png` }).catch(() => {});
  throw error;
} finally {
  server.kill();
}