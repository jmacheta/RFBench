import { expect, test } from "@playwright/test";
import { existsSync, mkdtempSync, rmSync, symlinkSync } from "node:fs";
import { hostname, tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { OwnServer, showWaterfall } from "./helpers";

// Two servers: the second one names the first in RFBENCH_REMOTES, or finds it, and presents its sim analyzer as a device
// of its own.
// Both load the sim and remote modules alone, so that their discovery asks no instrument.
const origin = new OwnServer(18210);
const relay = new OwnServer(18220);

let plugins = "";

test.use({ baseURL: relay.base });
const named = () => ({ RFBENCH_REMOTES: `127.0.0.1:${origin.port}` });
const searching = () => ({ RFBENCH_DISCOVERY: `127.0.0.1:${origin.port}` });
test.beforeEach(async () => {
  plugins = mkdtempSync(join(tmpdir(), "rfbench-plugins-"));
  for (const name of ["sim", "remote"]) {
    const found = join(dirname(process.env.RFBENCH_RFB as string), "plugins", `rfbench_plugin_${name}`);
    const suffix = existsSync(`${found}.dll`) ? ".dll" : ".so";
    symlinkSync(found + suffix, join(plugins, `rfbench_plugin_${name}${suffix}`));
  }
  // The origin answers discovery on a loopback UDP port with its own port's number; the relay looks there but does not
  // answer, so that one datagram has one receiver.
  const discovery = `127.0.0.1:${origin.port}`;
  await origin.start({ RFBENCH_DISCOVERY: discovery }, ["--plugins", plugins]);
});
test.afterEach(async ({ page }) => {
  // The page leaves first, so that its connection does not see the server go.
  await page.goto("about:blank");
  await relay.stop();
  await origin.stop();
  rmSync(plugins, { recursive: true });
});

test("a device of another server opens in the UI and its frames arrive", async ({ page }) => {
  await relay.start(named(), ["--plugins", plugins]);
  const address = `remote:127.0.0.1:${origin.port}?inner=sim:analyzer`;
  await page.goto("/");
  const discovered = page.getByRole("table").filter({ hasText: "Devices" }).first();
  await discovered.getByRole("button", { name: `Open ${address}`, exact: true }).click();
  await expect(page).toHaveURL(/#\/device\//);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toHaveAttribute("data-x-min", "88");
  await expect(plot).toHaveAttribute("data-x-max", "108");
  await showWaterfall(page);
  const waterfall = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await waterfall.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(2);
  const remote = await origin.rpc("devices.list");
  expect(remote.devices.map((device: { address: string }) => device.address)).toEqual(["sim:analyzer"]);
});

test("a server that announces itself is listed with its host name", async ({ page }) => {
  await relay.start(searching(), ["--plugins", plugins, "--no-announce"]);
  await page.goto("/");
  const row = page.getByRole("table", { name: "Devices" }).getByRole("row").filter({ hasText: `remote:127.0.0.1:${origin.port}?inner=sim:analyzer` });
  await expect(row).toContainText(` on ${hostname()}`);
});

test("Close leaves a device another client uses, and closes it for everyone when asked", async ({ page }) => {
  await relay.start({}, ["--plugins", plugins]);
  // another client, connected for the whole test, that opened the device
  const socket = new WebSocket(relay.base.replace("http", "ws") + "/ws");
  const asked = new Map<number, (message: { result: Record<string, unknown> }) => void>();
  let id = 0;
  const call = (method: string, params: object) =>
    new Promise<{ result: Record<string, unknown> }>((resolve) => {
      asked.set(++id, resolve);
      socket.send(JSON.stringify({ id, method, params }));
    });
  socket.addEventListener("message", (event) => {
    if (typeof event.data === "string") {
      const message = JSON.parse(event.data);
      asked.get(message.id)?.(message);
    }
  });
  await new Promise((resolve) => socket.addEventListener("open", resolve));
  await call("hello", { protocol: 2 });
  await call("device.open", { address: "sim:analyzer" });

  await page.goto("/");
  const devices = page.getByRole("table", { name: "Devices" });
  const row = devices.getByRole("row").filter({ hasText: "sim:analyzer" });
  // the page watches the device, then leaves it from the list
  await row.getByRole("button", { name: "Show sim:analyzer" }).click();
  await expect(page.locator('[data-stream="spectrum"]')).toHaveAttribute("data-x-min", "88");
  await page.goBack();
  await row.getByRole("button", { name: /^Close Sim/ }).click();
  await expect(row.getByRole("status")).toHaveText("in use by 1 other");
  expect((await call("devices.list", {})).result.devices).toHaveLength(1);

  // the page shows the device again and gets frames again
  await row.getByRole("button", { name: "Show sim:analyzer" }).click();
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toHaveAttribute("data-x-min", "88");
  await showWaterfall(page);
  const waterfall = page.locator('canvas[data-waterfall="spectrum"]');
  await expect.poll(async () => Number((await waterfall.getAttribute("data-rows")) ?? 0)).toBeGreaterThan(2);
  await page.goBack();
  await row.getByRole("button", { name: /^Close Sim/ }).click();
  await row.getByRole("button", { name: /for everyone$/ }).click();
  await expect(devices.getByRole("button", { name: /^Close / })).toHaveCount(0);
  expect((await call("devices.list", {})).result.devices).toHaveLength(0);
  socket.close();
});
