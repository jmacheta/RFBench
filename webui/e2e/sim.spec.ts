import { expect, test } from "@playwright/test";
import { openGroup } from "./helpers";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).
test("discovers the sim analyzer, opens it and sees its values", async ({ page }) => {
  const sentFrames: string[] = [];
  page.on("websocket", (ws) => {
    ws.on("framesent", (frame) => sentFrames.push(String(frame.payload)));
  });
  await page.goto("/");
  const discover = page.getByRole("button", { name: "Discover" });
  await expect(discover).toBeVisible();
  await discover.click();
  // The discovered devices table only: an earlier spec may leave the sim open, and its "Open devices" row would
  // otherwise match the same filter and break the strict mode.
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await expect(row).toBeVisible();
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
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