import { expect, test } from "@playwright/test";

// The colour scheme switch (doc/webui.md#screens): auto follows the system preference, a choice is kept in
// localStorage. Every wait stays within 10 s (playwright.config.ts).

test("the switch cycles the scheme and the choice survives a reload", async ({ page }) => {
  await page.emulateMedia({ colorScheme: "dark" });
  await page.goto("/");
  // Auto follows the system preference until a choice is made.
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  const schemeSwitch = page.getByRole("button", { name: /Colour scheme/ });
  await schemeSwitch.click(); // auto -> light
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await expect(schemeSwitch).toHaveText("Scheme: light");
  await schemeSwitch.click(); // light -> dark
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await schemeSwitch.click(); // dark -> auto, following the system again
  await expect(schemeSwitch).toHaveText("Scheme: dark (auto)");
  await schemeSwitch.click(); // auto -> light, stored for the next load
  await page.reload();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await expect(schemeSwitch).toHaveText("Scheme: light");
});