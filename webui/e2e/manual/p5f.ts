// The P5f screenshots on the bench (doc/development/hardware_bench.md): the tinySA and the FSH device screens in the
// web UI with the fixed level axis, in build/p5f/. Not part of CTest: run it with `node webui/e2e/manual/p5f.ts` from
// the repository root. The script starts `rfb serve` on 18091 itself and stops it by its PID, because one shell
// command cannot reach a server started by another.
import { chromium } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18091";
const shots = fileURLToPath(new URL("../../../build/p5f/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5f_serve.log", import.meta.url)), "w");

const server = spawn(
  `${repoRoot}build/native-linux/Release/rfb`,
  [
    "serve",
    "--port",
    "18091",
    "--webui",
    `${repoRoot}build/native-linux/Release/webui`,
    "--address",
    "fsh:192.168.11.117",
  ],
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
  throw new Error("rfb serve did not answer on 18091");
}

let debugPage: import("playwright").Page | null = null;
try {
  await waitServer(20);
  const browser = await chromium.launch();
  const page = await browser.newPage();
  debugPage = page;
  // The spectrum frames per device id, counted over the WebSocket; the listener goes before the page connects.
  const frameCounts = new Map<string, number>();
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
      ) as { device?: string; stream?: string };
      if (header.stream === "spectrum" && header.device !== undefined) {
        frameCounts.set(header.device, (frameCounts.get(header.device) ?? 0) + 1);
      }
    });
  });

  /**
   * Waits until some device but `except` has at least `count` spectrum frames, or the deadline passes.
   *
   * @param except the device id whose frames do not count
   * @param count the number of frames to wait for
   * @param seconds the time limit of the wait
   */
  async function waitFrames(except: string | null, count: number, seconds: number): Promise<void> {
    const deadline = Date.now() + seconds * 1000;
    const reached = () =>
      [...frameCounts].filter(([id, n]) => id !== except).some(([, n]) => n >= count);
    while (!reached() && Date.now() < deadline) {
      await page.waitForTimeout(100);
    }
    if (!reached()) {
      throw new Error(`no device but ${except ?? "none"} reached ${count} spectrum frames`);
    }
  }

  await page.goto(base);
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 10_000 });

  // The tinySA: open (a scan of a previous session can still be in its output, so the open is retried), take control,
  // sweep the FM band where the antenna picks up stations, then the screenshot with the fixed level axis.
  const tinysaRow = page.getByRole("row").filter({ hasText: "tinysa:" });
  const openDeadline = Date.now() + 90000;
  let opened = false;
  while (!opened && Date.now() < openDeadline) {
    await tinysaRow.getByRole("button", { name: /Open tinysa:/ }).click();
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
  const frequency = page.getByRole("button", { name: "Frequency", exact: true });
  if ((await frequency.getAttribute("aria-expanded")) !== "true") {
    await frequency.click();
  }
  await page.getByLabel("Center", { exact: true }).fill("100000000");
  await page.getByLabel("Center", { exact: true }).press("Enter");
  await page.getByLabel("Span", { exact: true }).fill("20000000");
  await page.getByLabel("Span", { exact: true }).press("Enter");
  await waitFrames(null, 2, 30);
  const tinysaId = [...frameCounts.keys()][0];
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}tinysa.png`, fullPage: true });
  if (await rail.isVisible()) {
    await rail.click();
  }
  await page.getByRole("button", { name: "Release control" }).click();

  // The FSH: open and watch; the continuous watch streams frames on its own, no write is needed.
  await page.goto(base);
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 10_000 });
  const fshRow = page.getByRole("row").filter({ hasText: "fsh:" });
  await fshRow.getByRole("button", { name: /Open fsh:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 10000 });
  await waitFrames(tinysaId, 2, 30);
  await page.screenshot({ path: `${shots}fsh.png`, fullPage: true });

  await browser.close();
  console.log(`screenshots in ${shots}`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}