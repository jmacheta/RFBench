// The P5s3 screenshot on the bench (doc/plugins/soapy.md §6e): the LimeSDR in max hold — the FM window 88–108 MHz at
// RBW 10 kHz, antenna on LNAW, trace[1].mode set through the panel's Trace mode select — in the web UI, showing the fixed
// level axis, in build/p5s3/. Not part of CTest: run it with `node webui/e2e/manual/p5s3.ts` from the repository root.
// The script starts `rfb serve` on 18096 itself, sets the window through the panel's fields, waits for trace frames
// and screenshots; it stops the server by PID at the end. Receive only: nothing transmits.
import { chromium, type Page } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18096";
const shots = fileURLToPath(new URL("../../../build/p5s3/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5s3_serve.log", import.meta.url)), "w");

const server = spawn(
  `${repoRoot}build/native-linux/Release/rfb`,
  ["serve", "--port", "18096", "--log-level", "info", "--webui", `${repoRoot}build/native-linux/Release/webui`],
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
  throw new Error("rfb serve did not answer on 18096");
}

/**
 * Opens a chip if it is not open (a chip that is open stays open; pressing its key again would close it). The rail is
 * hidden by default; the one ☰ brings it as an overlay (doc/webui.md#workspace).
 *
 * @param page the page to drive
 * @param name the chip's label, e.g. "Frequency" or "Bandwidth"
 */
async function openGroup(page: Page, name: string): Promise<void> {
  const rail = page.getByRole("button", { name: "Show the device rail" });
  if (await rail.isVisible()) {
    await rail.click();
  }
  const key = page.getByRole("button", { name, exact: true });
  if ((await key.getAttribute("aria-expanded")) !== "true") {
    await key.click();
  }
}

/**
 * Types a value into a labelled field and sends it (Enter).
 *
 * @param page the page to drive
 * @param label the field's label, e.g. "Start"
 * @param value the quantity to type, e.g. "88M"
 */
async function write(page: Page, label: string, value: string): Promise<void> {
  const field = page.getByLabel(label, { exact: true });
  await field.fill(value);
  await field.press("Enter");
}

/**
 * Waits until the plot of a stream shows the given window on its x axis and the given lower edge on its fixed y axis
 * (doc/webui.md#screens), with fresh frames, and then a few more frames redraw on it.
 *
 * @param page the page to drive
 * @param stream the stream's plot, e.g. "trace"
 * @param xMin the x axis's lower edge as the plot shows it, e.g. "88" (the scaled unit)
 * @param xMax the x axis's upper edge, e.g. "108"
 * @param yMin the fixed level axis's lower edge, e.g. "-100"
 */
async function waitFixedAxis(page: Page, stream: string, xMin: string, xMax: string, yMin: string): Promise<void> {
  await page.waitForFunction(
    ([id, x0, x1, min]) => {
      const plot = document.querySelector(`[data-stream="${id}"]`);
      return (
        plot !== null &&
        plot.getAttribute("data-stale") === "false" &&
        plot.getAttribute("data-x-min") === x0 &&
        plot.getAttribute("data-x-max") === x1 &&
        plot.getAttribute("data-y-min") === min
      );
    },
    [stream, xMin, xMax, yMin],
    { timeout: 60_000 },
  );
  await page.waitForTimeout(3000); // let a few frames redraw on the fixed axis
}

let debugPage: Page | null = null;
try {
  await waitServer(20);
  const browser = await chromium.launch();
  const page = await browser.newPage();
  debugPage = page;
  await page.goto(base);
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 15_000 });

  // The LimeSDR: open it, take control, put the FM antenna on LNAW and write the 88–108 MHz window at RBW 10 kHz.
  // The center goes first: a single edge written onto whatever window the device happens to hold would collapse it
  // (§3b step 1). The level axis is fixed by the schema's ref_level 0 dBFS and display.range 100 dB: −100…0.
  const lime = page.getByRole("row").filter({ hasText: "driver=lime" }).first();
  await lime.getByRole("button", { name: /Open soapy:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 20_000 });
  await openGroup(page, "Setup"); // shows the rail: the control button lives in the device card
  await page.getByRole("button", { name: "Take control" }).click();
  await page.getByLabel("Antenna", { exact: true }).selectOption({ label: "LNAW" });
  await openGroup(page, "Frequency");
  await write(page, "Center", "98M");
  await page.waitForTimeout(1500);
  await write(page, "Start", "88M");
  await page.waitForTimeout(1500);
  await write(page, "Stop", "108M");
  await openGroup(page, "Bandwidth");
  await write(page, "RBW", "10k");
  // The trace mode through the Traces chip's select (tag spectrum.trace_mode, doc/plugins/soapy.md §4): the
  // screenshot shows the max hold, which keeps the FM stations' peaks across frames while the floor averages down.
  await openGroup(page, "Traces");
  await page.getByLabel("Trace mode", { exact: true }).selectOption({ label: "Max hold" });
  // The 20 MHz window scales the x axis to MHz (doc/webui.md#screens), so the plot shows 88…108.
  await waitFixedAxis(page, "trace", "88", "108", "-100");
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}lime-max-hold.png`, fullPage: true });
  const limeAxis = await page
    .locator('[data-stream="trace"]')
    .evaluate(
      (el) =>
        `x ${el.getAttribute("data-x-min")}..${el.getAttribute("data-x-max")}, y ${el.getAttribute("data-y-min")}..${el.getAttribute("data-y-max")} ${el.getAttribute("data-y-unit")}`,
    )
    .catch(() => "");
  console.log(`LimeSDR 88–108 MHz max hold: screenshot in ${shots}lime-max-hold.png (axis ${limeAxis})`);

  await browser.close();
  console.log(`server statistics in build/p5s3_serve.log`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}