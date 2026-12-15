// The P5s1 screenshots on the bench (doc/plugins/soapy.md §5 and §6e): the LimeSDR's FM band window (96–104 MHz at
// RBW 10 kHz, antenna on LNAW) and the LibreSDR's 2 MHz window (99–101 MHz) in the web UI, each showing the fixed
// level axis, in build/p5s1/. Not part of CTest: run it with `node webui/e2e/manual/p5s1.ts` from the repository root.
// The script starts `rfb serve` on 18094 itself, sets the windows through the panel's fields, waits for trace frames
// and screenshots; it stops the server by PID at the end. Receive only: nothing transmits.
import { chromium, type Page } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18094";
const shots = fileURLToPath(new URL("../../../build/p5s1/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5s1_serve.log", import.meta.url)), "w");

const server = spawn(
  `${repoRoot}build/native-linux/Release/rfb`,
  ["serve", "--port", "18094", "--log-level", "info", "--webui", `${repoRoot}build/native-linux/Release/webui`],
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
  throw new Error("rfb serve did not answer on 18094");
}

/**
 * Shows the device rail when it is hidden: the one ☰ at the top left brings it as an overlay (doc/webui.md#workspace).
 *
 * @param page the page to drive
 */
async function showRail(page: Page): Promise<void> {
  const button = page.getByRole("button", { name: "Show the device rail" });
  if (await button.isVisible()) {
    await button.click();
  }
}

/**
 * Opens a chip if it is not open (a chip that is open stays open; pressing its key again would close it).
 *
 * @param page the page to drive
 * @param name the chip's label, e.g. "Frequency" or "Setup"
 */
async function openGroup(page: Page, name: string): Promise<void> {
  await showRail(page);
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
 * @param value the quantity to type, e.g. "96M"
 */
async function write(page: Page, label: string, value: string): Promise<void> {
  const field = page.getByLabel(label, { exact: true });
  await field.fill(value);
  await field.press("Enter");
}

/**
 * Waits until a field shows the value the device read back (the write's response arrived). The field splits into the
 * mantissa in its box and the unit in its column (doc/webui.md#screens).
 *
 * @param page the page to drive
 * @param label the field's label
 * @param value the read-back form, e.g. "104 MHz"
 */
async function waitFieldValue(page: Page, label: string, value: string): Promise<void> {
  const field = page.getByLabel(label, { exact: true });
  const [mantissa, unit] = value.split(" ");
  const deadline = Date.now() + 30_000;
  while (Date.now() < deadline) {
    const shownUnit = await field.evaluate((el) => el.closest(".prow")?.querySelector(".unitcol")?.textContent ?? "");
    if ((await field.inputValue()) === mantissa && shownUnit.trim() === unit) {
      return;
    }
    await new Promise((resolve) => setTimeout(resolve, 300));
  }
  throw new Error(`${label} did not read back ${value}`);
}

/**
 * Waits until the plot of a stream shows the given window on its x axis and the given lower edge on its fixed y axis
 * (doc/webui.md#screens), with fresh frames, and then a few more frames redraw on it.
 *
 * @param page the page to drive
 * @param stream the stream's plot, e.g. "trace"
 * @param xMin the x axis's lower edge as the plot shows it, e.g. "96" (the scaled unit)
 * @param xMax the x axis's upper edge, e.g. "104"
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

  // The LimeSDR: open it, take control, put the FM antenna on LNAW and write the 96–104 MHz window at the default
  // RBW 10 kHz. The center goes first: a single edge written onto whatever window the device happens to hold would
  // clamp or collapse (§3b step 1). The level axis is fixed by the schema's ref_level 0 dBFS and display.range
  // 100 dB: −100…0.
  const lime = page.getByRole("row").filter({ hasText: "driver=lime" }).first();
  await lime.getByRole("button", { name: /Open soapy:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 20_000 });
  await showRail(page); // the control button lives in the device card
  await page.getByRole("button", { name: "Take control" }).click();
  await openGroup(page, "Setup");
  await page.getByLabel("Antenna", { exact: true }).selectOption({ label: "LNAW" });
  await openGroup(page, "Frequency");
  await write(page, "Center", "100M");
  await page.waitForTimeout(1500);
  await write(page, "Start", "96M");
  await page.waitForTimeout(1500);
  await write(page, "Stop", "104M");
  await waitFieldValue(page, "Stop", "104 MHz");
  await waitFixedAxis(page, "trace", "96", "104", "-100");
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}lime-fm-band.png`, fullPage: true });
  const limeAxis = await page
    .locator('[data-stream="trace"]')
    .evaluate(
      (el) =>
        `x ${el.getAttribute("data-x-min")}..${el.getAttribute("data-x-max")}, y ${el.getAttribute("data-y-min")}..${el.getAttribute("data-y-max")} ${el.getAttribute("data-y-unit")}`,
    )
    .catch(() => "");
  console.log(`LimeSDR 96–104 MHz window: screenshot in ${shots}lime-fm-band.png (axis ${limeAxis})`);

  // The LibreSDR (USB): open it, take control and move the center to 100 MHz — the default 2 MHz span then is the
  // 99–101 MHz window; RX1A carries no antenna, so the screenshot shows the axis and the noise floor on the fixed
  // level axis.
  await page.goto(base);
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 15_000 });
  const pluto = page.getByRole("row").filter({ hasText: "plutosdr" }).first();
  await pluto.getByRole("button", { name: /Open soapy:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 20_000 });
  await showRail(page); // the control button lives in the device card
  await page.getByRole("button", { name: "Take control" }).click();
  await openGroup(page, "Frequency");
  await write(page, "Center", "100M");
  await page.waitForTimeout(1500);
  // the span goes too: the device may hold any span from its last session, and the window is 2 MHz wide
  await write(page, "Span", "2M");
  await waitFieldValue(page, "Span", "2 MHz");
  await waitFixedAxis(page, "trace", "99", "101", "-100");
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}libresdr-2mhz-window.png`, fullPage: true });
  console.log(`LibreSDR 2 MHz window: screenshot in ${shots}libresdr-2mhz-window.png`);

  await browser.close();
  console.log(`server statistics in build/p5s1_serve.log`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}