import { expect, test, type Page } from "@playwright/test";
import { rpc, showRail } from "./helpers";

/** Whatever its shape. */
async function simId(page: Page): Promise<string> {
  const listed = await rpc(page, "devices.list", {});
  const entry = (listed.devices as { address: string; device: string }[]).find((d) => d.address === "sim:analyzer");
  if (entry === undefined) {
    throw new Error("sim:analyzer is not open");
  }
  return entry.device;
}

// Discovery may list real devices too: only the sim rows are asserted.
test("discovers the sim analyzer without a click, opens it and sees its values", async ({ page }) => {
  const sentFrames: string[] = [];
  page.on("websocket", (ws) => {
    ws.on("framesent", (frame) => sentFrames.push(String(frame.payload)));
  });
  await page.goto("/");
  // Discovery runs on its own while the list is shown.
  const discovered = page.getByRole("table").filter({ hasText: "Devices" }).first();
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await expect(row).toBeVisible();
  await expect(row.getByRole("cell").first()).toContainText("Simulated analyzer · sim-1");
  await row.getByRole("button", { name: /^(Open|Show) sim:analyzer$/ }).click();
  await expect(page).toHaveURL(/#\/device\//);
  await showRail(page);
  const heading = page.locator('.card[data-address="sim:analyzer"] h2');
  await expect(heading).toHaveText("Simulated analyzer · sim-1");
  await expect(heading).toHaveAttribute("title", `Simulated analyzer · sim-1 (${await simId(page)})`);
  await page.getByRole("button", { name: "Refresh" }).click();
  await expect
    .poll(() => sentFrames.some((frame) => frame.includes('"device.read"') && frame.includes('"refresh":true')))
    .toBe(true);
});

test("Close on the list releases the device", async ({ page }) => {
  const discovered = page.getByRole("table").filter({ hasText: "Devices" }).first();
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await page.goto("/");
  await row.getByRole("button", { name: /^(Open|Show) sim:analyzer$/ }).click();
  await expect(page).toHaveURL(/#\/device\//);
  await showRail(page);
  await page.getByRole("button", { name: "All devices" }).click();
  const openRow = page.getByRole("table", { name: "Devices" }).getByRole("row").filter({ hasText: "Simulated analyzer" }).filter({ has: page.locator(".state.open") });
  await expect(openRow).toBeVisible();
  await expect(openRow.locator("td").first()).toHaveAttribute("title", await simId(page));
  await openRow.getByRole("button", { name: "Close Simulated analyzer · sim-1" }).click();
  await expect(openRow).toHaveCount(0);
});