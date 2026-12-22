import { expect, test } from "@playwright/test";
import { existsSync, mkdtempSync, rmSync, symlinkSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { OwnServer, showWaterfall } from "./helpers";

// Two servers: the second one names the first in RFBENCH_REMOTES and presents its sim analyzer as a device of its own.
// Both load the sim and remote modules alone, so that their discovery asks no instrument.
const origin = new OwnServer(18210);
const relay = new OwnServer(18220);

let plugins = "";

test.use({ baseURL: relay.base });
test.beforeEach(async () => {
  plugins = mkdtempSync(join(tmpdir(), "rfbench-plugins-"));
  for (const name of ["sim", "remote"]) {
    const found = join(dirname(process.env.RFBENCH_RFB as string), "plugins", `rfbench_plugin_${name}`);
    const suffix = existsSync(`${found}.dll`) ? ".dll" : ".so";
    symlinkSync(found + suffix, join(plugins, `rfbench_plugin_${name}${suffix}`));
  }
  await origin.start({}, ["--plugins", plugins]);
  await relay.start({ RFBENCH_REMOTES: `127.0.0.1:${origin.port}` }, ["--plugins", plugins]);
});
test.afterEach(async ({ page }) => {
  // The page leaves first, so that its connection does not see the server go.
  await page.goto("about:blank");
  await relay.stop();
  await origin.stop();
  rmSync(plugins, { recursive: true });
});

test("a device of another server opens in the UI and its frames arrive", async ({ page }) => {
  const address = `remote:127.0.0.1:${origin.port}?inner=sim:analyzer`;
  await page.goto("/");
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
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
