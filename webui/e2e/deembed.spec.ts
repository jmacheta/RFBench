import { readFile } from "node:fs/promises";
import { expect, test as base } from "@playwright/test";
import { card, writeSettings, OwnServer, showRail, tileEntry } from "./helpers";

// Port extension and fixtures on the sim VNA: the Measure chip's De-embedding section, an imported two-port file, the
// reason while the frame lacks channels, and the extension and fixture named in the Touchstone export. The spec runs its
// own server; every test fails on a console error, a page error or an error banner.

const server = new OwnServer(19170);
const address = "sim:vna?speed=5";

const test = base.extend<{ problems: string[] }>({
  problems: [
    async ({ page }, use) => {
      const seen: string[] = [];
      page.on("console", (message) => {
        if (message.type() === "error") {
          seen.push(`console: ${message.text()}`);
        }
      });
      page.on("pageerror", (error) => seen.push(`page: ${error.message}`));
      await use(seen);
      expect(seen).toEqual([]);
      await expect(page.locator('[role="alert"]')).toHaveCount(0);
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

test("a fixture and a port extension are applied to the VNA's data and named in the export", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await page.getByTestId("deembed").locator(".shexpand").click();
  await page.getByTestId("import-fixture-1").setInputFiles({
    name: "pad.s2p",
    mimeType: "text/plain",
    buffer: Buffer.from("# GHz S RI R 50\n0 0 0 0.5 0 0.5 0 0 0\n20 0 0 0.5 0 0.5 0 0 0\n"),
  });
  // The sim delivers the forward channels only until all four are selected.
  await expect(page.getByTestId("deembed-warning")).toHaveText("fixtures not applied: they need all four S-parameters, or s11 or s22 alone");
  await writeSettings(server, device, [["s_parameters.select", "full"]]);
  await expect(page.getByTestId("deembed-warning")).toHaveCount(0);
  const delay = page.getByLabel("Port 1 delay");
  await delay.fill("100 ps");
  await delay.press("Enter");
  await page.getByTestId("deembed").getByText("Port extension").click();
  await expect(page.getByLabel("Port 1 length")).toHaveValue("0.0299792");
  await expect(await tileEntry(page, 1, /Export Touchstone/)).toHaveText("Touchstone (.s2p)");
  await expect
    .poll(async () => {
      const button = await tileEntry(page, 1, /Export Touchstone/); // the export closes its menu
      const [file] = await Promise.all([page.waitForEvent("download"), button.click()]);
      return readFile(await file.path(), "utf8");
    })
    .toMatch(/! port extension port 1: 1e-10 s.*\n! fixtures port 1: de-embed pad\n/);
});
