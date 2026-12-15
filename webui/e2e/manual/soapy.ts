// The P5i screenshot on the bench (doc/plugins/soapy.md §5): the LimeSDR's trace in the web UI, in build/p5i/. Not part of
// CTest: run it with `node webui/e2e/manual/soapy.ts` from the repository root. The script starts `rfb serve` on 18092
// itself and stops it by its PID, because one shell command cannot reach a server started by another. Receive only.
import { chromium } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18092";
const shots = fileURLToPath(new URL("../../../build/p5i/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/p5i_serve.log", import.meta.url)), "w");

const server = spawn(`${repoRoot}build/native-linux/Release/rfb`, ["serve", "--port", "18092", "--webui", `${repoRoot}build/native-linux/Release/webui`], {
  cwd: repoRoot,
  stdio: ["ignore", log, log],
});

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
  throw new Error("rfb serve did not answer on 18092");
}

let debugPage: import("playwright").Page | null = null;
try {
  await waitServer(20);
  const browser = await chromium.launch();
  const page = await browser.newPage();
  debugPage = page;
  // The trace frames of the device, counted over the WebSocket; the listener goes before the page connects.
  let traceFrames = 0;
  page.on("websocket", (ws) => {
    ws.on("framereceived", (frame) => {
      const payload = frame.payload;
      if (typeof payload === "string") {
        return;
      }
      const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
      const length = view.getUint32(0, true);
      const header = JSON.parse(new TextDecoder().decode(new Uint8Array(payload.buffer, payload.byteOffset + 4, length))) as {
        stream?: string;
      };
      if (header.stream === "trace") {
        ++traceFrames;
      }
    });
  });

  await page.goto(base);
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 10_000 });
  const row = page.getByRole("row").filter({ hasText: "soapy:" });
  await row.getByRole("button", { name: /Open soapy:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 20000 });
  // The rail is hidden by default; the one ☰ brings it as an overlay, and the control button lives in the device card
  // (doc/webui.md#workspace).
  const rail = page.getByRole("button", { name: "Show the device rail" });
  if (await rail.isVisible()) {
    await rail.click();
  }
  await page.getByRole("button", { name: "Take control" }).click();
  await page.getByRole("button", { name: "Release control" }).waitFor();

  // Centre 100 MHz so the trace shows a band around it; the write is best-effort (the screenshot works at any centre).
  try {
    const frequency = page.getByRole("button", { name: "Frequency", exact: true }); // the field lives in the Frequency chip
    if ((await frequency.getAttribute("aria-expanded")) !== "true") {
      await frequency.click();
    }
    await page.getByLabel("Center frequency", { exact: true }).fill("100000000");
    await page.getByLabel("Center frequency", { exact: true }).press("Enter");
  } catch {
    // the field is not present or the write failed; watch at the device's centre instead
  }

  const deadline = Date.now() + 30000;
  while (traceFrames < 2 && Date.now() < deadline) {
    await page.waitForTimeout(100);
  }
  if (traceFrames < 2) {
    throw new Error(`only ${traceFrames} trace frames arrived`);
  }
  await page.keyboard.press("Escape"); // the open chip closes first…
  await page.keyboard.press("Escape"); // …then the rail stands aside: the screenshot shows the plots
  await page.screenshot({ path: `${shots}lime.png`, fullPage: true });
  if (await rail.isVisible()) {
    await rail.click();
  }
  await page.getByRole("button", { name: "Release control" }).click();
  await browser.close();
  console.log(`screenshot in ${shots}lime.png`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}