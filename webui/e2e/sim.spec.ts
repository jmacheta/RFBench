import { expect, test } from "@playwright/test";
import { openGroup } from "./helpers";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).
test("discovers the sim analyzer without a click, opens it and sees its values", async ({ page }) => {
  const sentFrames: string[] = [];
  page.on("websocket", (ws) => {
    ws.on("framesent", (frame) => sentFrames.push(String(frame.payload)));
  });
  await page.goto("/");
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n): the row appears by itself.
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await expect(row).toBeVisible();
  // The device is named by its display name, the address stays as a detail (doc/plan.md#p5n).
  await expect(row.getByRole("cell").first()).toContainText("Simulated analyzer · sim-1");
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
  // The panel names the device by its display name too (label + short serial), the session id only as a detail.
  await expect(page.getByRole("heading", { level: 2 })).toHaveText("Simulated analyzer · sim-1");
  await expect(page.getByRole("heading", { level: 2 })).toHaveAttribute("title", /d\d+/);
  // The raw values list lives behind the Details key, closed by default (doc/plan.md#p5l).
  await openGroup(page, "Details");
  const values = page.getByRole("list", { name: "Device values" });
  await expect(values).toContainText(/sweep\.center = -?\d/);
  await page.getByRole("button", { name: "Refresh" }).click();
  await expect(values).toContainText(/sweep\.center = -?\d/);
  // Refresh reads every value from the device (doc/webui.md#screens): the request must carry ids [] and refresh true.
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
  await page.getByRole("button", { name: "All devices" }).click();
  const open = page.getByRole("table").filter({ hasText: "Open devices" });
  const openRow = open.getByRole("row").filter({ hasText: "Simulated analyzer" });
  await expect(openRow).toBeVisible();
  await openRow.getByRole("button", { name: "Close Simulated analyzer · sim-1" }).click();
  // The device is gone from the list once the close answered (doc/protocol.md#device-close).
  await expect(openRow).toHaveCount(0);
});
