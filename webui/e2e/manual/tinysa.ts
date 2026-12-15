// The P5c manual check on the bench (doc/development/hardware_bench.md): the tinySA in the web UI, a sweep at the FM
// band and at a 10 MHz span, with screenshots in build/p5c/. Not part of CTest: run it with
// `node webui/e2e/manual/tinysa.ts` from the repository root. The script starts `rfb serve` on 18090 itself and stops
// it by its PID, because one shell command cannot reach a server started by another.
import { chromium } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18090";
const shots = fileURLToPath(new URL("../../../build/p5c/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5c_serve.log", import.meta.url)), "w");

const server = spawn(
  `${repoRoot}build/native-linux/Debug/rfb`,
  ["serve", "--port", "18090", "--webui", `${repoRoot}build/native-linux/Debug/webui`],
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
  throw new Error("rfb serve did not answer on 18090");
}

let debugPage: import("playwright").Page | null = null;
try {
  await waitServer(20);
  const browser = await chromium.launch();
  const page = await browser.newPage();
  debugPage = page;
  // The spectrum frames of the device, counted over the WebSocket; the listener goes before the page connects.
  let spectrumFrames = 0;
  page.on("websocket", (ws) => {
    ws.on("framereceived", (frame) => {
      const payload = frame.payload;
      if (typeof payload === "string") {
        return;
      }
      const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
      const length = view.getUint32(0, true);
      const header = JSON.parse(
        new TextDecoder().decode(new Uint8Array(payload.buffer, payload.byteOffset + 4, length)),
      );
      if (header.stream === "spectrum") {
        ++spectrumFrames;
      }
    });
  });
  await page.goto(base);
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 10_000 });
  const row = page.getByRole("row").filter({ hasText: "tinysa:" });
  // A scan of a previous session can still be in the device's output; its version query then reads scan lines, so
  // the open is retried until the device answers cleanly (the bench hardware tests see the same state).
  const openDeadline = Date.now() + 90000;
  let opened = false;
  while (!opened && Date.now() < openDeadline) {
    await row.getByRole("button", { name: /Open tinysa:/ }).click();
    try {
      await page.waitForURL(/#\/device\//, { timeout: 10000 });
      opened = true;
    } catch {
      await page.waitForTimeout(5000);
    }
  }
  if (!opened) {
    throw new Error("the tinySA did not open within 90 s");
  }
  // The rail is hidden by default; the one ☰ brings it as an overlay, and the control button and the fields live in
  // the device card (doc/webui.md#workspace).
  const rail = page.getByRole("button", { name: "Show the device rail" });
  if (await rail.isVisible()) {
    await rail.click();
  }
  await page.getByRole("button", { name: "Take control" }).click();
  await page.getByRole("button", { name: "Release control" }).waitFor();
  /** Opens the Frequency chip, which holds the Center and Span fields; the rail shows first. */
  const openFrequency = async (): Promise<void> => {
    if (await rail.isVisible()) {
      await rail.click();
    }
    const frequency = page.getByRole("button", { name: "Frequency", exact: true });
    if ((await frequency.getAttribute("aria-expanded")) !== "true") {
      await frequency.click();
    }
  };
  await openFrequency();

  /**
   * Waits until the count of spectrum frames reaches `count` or the deadline passes.
   *
   * @param count the number of frames to wait for
   * @param seconds the time limit of the wait
   */
  async function waitFrames(count: number, seconds: number): Promise<void> {
    const deadline = Date.now() + seconds * 1000;
    while (spectrumFrames < count && Date.now() < deadline) {
      await page.waitForTimeout(100);
    }
    if (spectrumFrames < count) {
      throw new Error(`only ${spectrumFrames} of ${count} spectrum frames arrived`);
    }
  }

  // Center 100 MHz, span 20 MHz: the FM band, where the antenna picks up stations.
  await page.getByLabel("Center", { exact: true }).fill("100000000");
  await page.getByLabel("Center", { exact: true }).press("Enter");
  await page.getByLabel("Span", { exact: true }).fill("20000000");
  await page.getByLabel("Span", { exact: true }).press("Enter");
  await waitFrames(2, 30);
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}tinysa-fm.png`, fullPage: true });

  // Span 10 MHz: one more frame, then the second screenshot.
  await openFrequency();
  await page.getByLabel("Span", { exact: true }).fill("10000000");
  await page.getByLabel("Span", { exact: true }).press("Enter");
  await waitFrames(3, 30);
  await page.keyboard.press("Escape");
  await page.keyboard.press("Escape");
  await page.screenshot({ path: `${shots}tinysa-10mhz.png`, fullPage: true });

  if (await rail.isVisible()) {
    await rail.click();
  }
  await page.getByRole("button", { name: "Release control" }).click();
  await browser.close();
  console.log(`screenshots in ${shots}`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}