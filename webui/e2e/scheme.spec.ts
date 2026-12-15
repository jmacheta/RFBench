import { expect, test } from "@playwright/test";
import { openAndTakeControl, showRail } from "./helpers";

// The colour scheme switch (doc/webui.md#screens): the General card of the rail holds the Auto/Light/Dark choice,
// Auto follows the system preference and a choice is kept in localStorage. Every wait stays within 10 s
// (playwright.config.ts).

test("the General card switches the scheme and the choice survives a reload", async ({ page }) => {
  await page.emulateMedia({ colorScheme: "dark" });
  await openAndTakeControl(page);
  await showRail(page);
  const scheme = (name: string) => page.getByRole("group", { name: "Colour scheme" }).getByRole("button", { name, exact: true });
  // Auto follows the system preference until a choice is made.
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await expect(scheme("Auto")).toHaveAttribute("aria-pressed", "true");
  await scheme("Light").click();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await expect(scheme("Light")).toHaveAttribute("aria-pressed", "true");
  await expect(scheme("Auto")).toHaveAttribute("aria-pressed", "false");
  await scheme("Dark").click();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await scheme("Auto").click(); // Auto again, following the system
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await scheme("Light").click(); // a choice is stored for the next load
  await page.reload();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await showRail(page);
  await expect(scheme("Light")).toHaveAttribute("aria-pressed", "true");
});