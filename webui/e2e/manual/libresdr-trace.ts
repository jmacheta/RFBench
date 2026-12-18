// The screenshot and trace-rate watch on the bench: the LibreSDR's trace in the web UI, in build/libresdr-trace/. Not
// part of CTest: run it with `node webui/e2e/manual/libresdr-trace.ts` from the repository root. The script starts `rfb
// serve --log-level info` on 18093 itself, watches the device for 30 s — the server logs its frame statistics every 10
// s, and the Device screen watches the trace stream only (iq is "none") — then stops the server by its PID. Receive
// only.
import { chromium } from "playwright";
import { spawn } from "node:child_process";
import { mkdirSync, openSync } from "node:fs";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../..", import.meta.url));
const base = "http://127.0.0.1:18093";
const shots = fileURLToPath(new URL("../../../build/libresdr-trace/", import.meta.url));
mkdirSync(shots, { recursive: true });
const log = openSync(fileURLToPath(new URL("../../../build/libresdr-trace_serve.log", import.meta.url)), "w");

const server = spawn(
  `${repoRoot}build/native-linux/Release/rfb`,
  ["serve", "--port", "18093", "--log-level", "info", "--webui", `${repoRoot}build/native-linux/Release/webui`],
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
  // Discovery runs on its own while the list is shown, so the script waits for the table.
  await page.getByRole("table").filter({ hasText: "Discovered devices" }).waitFor({ timeout: 15_000 });
  // The LibreSDR is listed twice (USB and Ethernet); the first plutosdr row is the one this script opens.
  const row = page.getByRole("row").filter({ hasText: "plutosdr" }).first();
  await row.getByRole("button", { name: /Open soapy:/ }).click();
  await page.waitForURL(/#\/device\//, { timeout: 20000 });

  // The Device screen watches the trace stream from the moment it opens; watch for 30 s so the server logs three
  // statistics windows, then screenshot whatever trace has arrived.
  const watchStart = Date.now();
  while (Date.now() - watchStart < 30_000) {
    await page.waitForTimeout(250);
  }
  const elapsedS = (Date.now() - watchStart) / 1000;
  await page.screenshot({ path: `${shots}libresdr.png`, fullPage: true });
  await browser.close();
  console.log(`watched ${elapsedS.toFixed(1)} s: ${traceFrames} trace frames (${(traceFrames / elapsedS).toFixed(1)} frames/s client-side)`);
  console.log(`screenshot in ${shots}libresdr.png; server statistics in build/libresdr-trace_serve.log`);
} catch (error) {
  await debugPage?.screenshot({ path: `${shots}debug.png`, fullPage: true }).catch(() => {});
  throw error;
} finally {
  server.kill();
}