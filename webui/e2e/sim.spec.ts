import { expect, test, type Page } from "@playwright/test";
import { rpc, showRail } from "./helpers";

/** The id the server gave `sim:analyzer` in this run, whatever its shape. */
async function simId(page: Page): Promise<string> {
  const listed = await rpc(page, "devices.list", {});
  const entry = (listed.devices as { address: string; device: string }[]).find((d) => d.address === "sim:analyzer");
  if (entry === undefined) {
    throw new Error("sim:analyzer is not open");
  }
  return entry.device;
}

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).
test("discovers the sim analyzer without a click, opens it and sees its values", async ({ page }) => {
  const sentFrames: string[] = [];
  page.on("websocket", (ws) => {
    ws.on("framesent", (frame) => sentFrames.push(String(frame.payload)));
  });
  await page.goto("/");
  // Discovery runs on its own while the list is shown: the row appears by itself.
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await expect(row).toBeVisible();
  // The device is named by its display name, the address stays as a detail.
  await expect(row.getByRole("cell").first()).toContainText("Simulated analyzer · sim-1");
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
  // The card names the device by its display name too, the session id only as a tooltip.
  await showRail(page);
  const heading = page.locator('.card[data-address="sim:analyzer"] h2');
  await expect(heading).toHaveText("Simulated analyzer · sim-1");
  await expect(heading).toHaveAttribute("title", await simId(page));
  // Every schema parameter lives in a chip; Refresh reads them all again.
  await page.getByRole("button", { name: "Refresh" }).click();
  await expect
    .poll(() => sentFrames.some((frame) => frame.includes('"device.read"') && frame.includes('"refresh":true')))
    .toBe(true);
});

test("Close on the list releases the device", async ({ page }) => {
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await page.goto("/");
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
  await showRail(page);
  await page.getByRole("button", { name: "All devices" }).click();
  const open = page.getByRole("table").filter({ hasText: "Open devices" });
  // The heading says it; the caption only names the table.
  await expect(page.getByRole("table", { name: "Open devices" })).toBeVisible();
  expect((await open.locator("caption").boundingBox())!.width).toBeLessThanOrEqual(1);
  const openRow = open.getByRole("row").filter({ hasText: "Simulated analyzer" });
  await expect(openRow).toBeVisible();
  // The row's tooltip is the id the server gave the device.
  await expect(openRow.locator("td").first()).toHaveAttribute("title", await simId(page));
  await openRow.getByRole("button", { name: "Close Simulated analyzer · sim-1" }).click();
  // The device is gone from the list once the close answered.
  await expect(openRow).toHaveCount(0);
});