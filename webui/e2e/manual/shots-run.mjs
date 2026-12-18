// The design screenshots, run by hand (not part of CTest): starts `rfb serve` on its own port,
// drives headless Chromium through the four scenes at both resolutions and writes the PNGs into the shot directory
// (SHOT_DIR, build/webui-shots under the repository root by default).
import { mkdirSync } from "node:fs";
import { spawn } from "node:child_process";
import { chromium } from "@playwright/test";

const rfb = process.env.RFBENCH_RFB ?? new URL("../../../build/native-linux/Debug/rfb", import.meta.url).pathname;
const webui = process.env.RFBENCH_WEBUI_DIR ?? new URL("../../../build/native-linux/Debug/webui", import.meta.url).pathname;
const port = Number(process.env.SHOTS_PORT ?? 18950);
const out = process.env.SHOT_DIR ?? new URL("../../../build/webui-shots", import.meta.url).pathname;
mkdirSync(out, { recursive: true });
const base = `http://127.0.0.1:${port}`;

const server = spawn(rfb, ["serve", "--port", String(port), "--webui", webui], { stdio: "ignore" });
for (let attempt = 0; attempt < 100; ++attempt) {
  try {
    if ((await fetch(base)).ok) {
      break;
    }
  } catch {
    // not listening yet
  }
  await new Promise((resolve) => setTimeout(resolve, 100));
}

const browser = await chromium.launch();
const page = await browser.newPage({ viewport: { width: 1920, height: 1080 } });

/** Writes the device's parameters over the protocol's WebSocket, as a controller of its own. */
async function rpc(method, params) {
  return page.evaluate(
    ([name, args]) =>
      new Promise((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "shots", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: name, params: args }));
          } else if (message.id === 2) {
            socket.close();
            resolve(message.result ?? message.error);
          }
        };
      }),
    [method, params],
  );
}

/** Writes the device's parameters as a controller of its own: take control, write, release — on one socket. */
async function control(device, changes) {
  return page.evaluate(
    ([device, changes]) =>
      new Promise((resolve, reject) => {
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "shots", protocol: 1 } }));
        socket.onmessage = (event) => {
          const message = JSON.parse(String(event.data));
          if (message.id === 1) {
            socket.send(JSON.stringify({ id: 2, method: "device.take_control", params: { device } }));
          } else if (message.id === 2) {
            socket.send(JSON.stringify({ id: 3, method: "device.write", params: { device, changes } }));
          } else if (message.id === 3) {
            socket.send(JSON.stringify({ id: 4, method: "device.release_control", params: { device } }));
          } else if (message.id === 4) {
            socket.close();
            resolve(message.result ?? message.error);
          }
        };
      }),
    [device, changes],
  );
}

/** Opens the sim analyzer and lands on its device screen with the rail shown. */
async function open(width, height) {
  await page.setViewportSize({ width, height });
  await page.goto(base);
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  await discovered.getByRole("row").filter({ hasText: "sim:analyzer" }).getByRole("button", { name: "Open sim:analyzer" }).click();
  await page.waitForURL(/#\/device\//);
  const rail = page.locator(".rail");
  if ((await rail.count()) === 0) {
    await page.getByRole("button", { name: "Show the device rail" }).click();
  }
}

/** The card of the sim analyzer in the rail. */
const cardOf = () => page.locator(".card").filter({ hasText: "Simulated analyzer" }).first();

async function shot(name) {
  await page.screenshot({ path: `${out}/${name}.png` });
  console.log("wrote", name);
}

for (const [width, height] of [[1920, 1080], [1366, 768]]) {
  const size = `${width}x${height}`;

  // The Traces chip: one device trace, two server traces (average and max hold), one stored memory shown. The sample
  // detector's noise gives the marker chain its peaks (the default rms detector's never stand out by the excursion).
  await open(width, height);
  const address = await page.evaluate(() => location.hash.split("/")[2]);
  console.log("write", JSON.stringify(await control(address, [["detector", "sample"]])));
  console.log("detector", JSON.stringify(await rpc("device.read", { device: address, ids: ["detector"], refresh: true })));
  const card = cardOf();
  await card.getByRole("button", { name: "Traces", exact: true }).click();
  const traces = page.getByRole("group", { name: "Traces" });
  await traces.getByRole("button", { name: "Add trace" }).click();
  await traces.getByRole("button", { name: "Add trace" }).click();
  await traces.locator(".sect[data-trace='2'] .shexpand").click();
  await page.getByLabel("Mode of trace 2").selectOption("average");
  await traces.locator(".sect[data-trace='3'] .shexpand").click();
  await page.getByLabel("Mode of trace 3").selectOption("max_hold");
  await traces.locator(".sect[data-trace='1'] .shexpand").click();
  await traces.locator(".sect[data-trace='1']").getByRole("button", { name: "Store trace 1 into a memory" }).click();
  await traces.locator(".sect[data-memory='MEM1']").waitFor(); // the store shows the slot it filled
  await shot(`traces-${size}`);

  // The Markers chip: three chained markers, one delta (M2 from M1), the corner listing them.
  await card.getByRole("button", { name: "Markers", exact: true }).click();
  const markers = page.getByRole("group", { name: "Markers" });
  await markers.getByRole("button", { name: "Add marker" }).click();
  await markers.getByRole("button", { name: "Add marker" }).click();
  await markers.getByRole("button", { name: "Add marker" }).click();
  await markers.locator(".sect[data-marker='M2'] .shexpand").click();
  await page.getByLabel("Delta reference of M2").selectOption("M1");
  await page.getByTestId("readout-corner").first().locator("[data-marker]").first().waitFor();
  console.log("corner", JSON.stringify(await page.getByTestId("readout-corner").first().locator("[data-marker]").allTextContents()));
  await shot(`markers-${size}`);
  await page.getByTestId("readout-corner").first().screenshot({ path: `${out}/corner-${size}.png` });

  // The Measure chip: the channel power with its value.
  await card.getByRole("button", { name: "Measure", exact: true }).click();
  await page.getByLabel("Measurement").selectOption("channel_power");
  await page.locator(".roval").filter({ hasNotText: "—" }).first().waitFor();
  await shot(`measure-${size}`);

  // The plot with its readout corner: the rail aside, the markers drawn.
  await card.getByRole("button", { name: "Markers", exact: true }).click();
  await page.keyboard.press("Escape"); // the chip closes
  await page.keyboard.press("Escape"); // the rail stands aside
  await page.locator(".rail").waitFor({ state: "detached" });
  await page.getByTestId("readout-corner").first().waitFor();
  await shot(`plot-${size}`);
}

await browser.close();
server.kill("SIGTERM");