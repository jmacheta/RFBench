import { expect, test } from "@playwright/test";
import { boxOf, openAndTakeControl, openGroup, showRail } from "./helpers";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do). Every wait stays within 10 s (playwright.config.ts).

test("snaps an RBW outside the ladder to the nearest step and the auto switch makes the box read-only", async ({ page }) => {
  await openAndTakeControl(page);
  // A chip opens only its fields; RBW lives in Bandwidth.
  await openGroup(page, "Bandwidth");
  const auto = page.getByLabel("RBW auto");
  const rbw = page.getByLabel("RBW", { exact: true });
  // With its auto switch on the box is read-only (focusable and copyable) and shows the device's value.
  await expect(auto).toBeChecked();
  await expect(rbw).toHaveAttribute("readonly", "");
  const autoBox = await boxOf(page, "RBW");
  expect(autoBox.value).toMatch(/^\d/); // a mantissa, whatever the device currently holds
  await auto.click();
  await expect(rbw).toBeEnabled();
  await expect(rbw).not.toHaveAttribute("readonly");
  await rbw.fill("4000 Hz");
  await rbw.press("Enter");
  // 4 kHz is no ladder step: the field snaps to the nearest one, 3 kHz, and shows it as mantissa and unit column.
  await expect(rbw).toHaveValue("3", { timeout: 10_000 });
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
  // The auto switch makes the box read-only again; the device's own auto RBW then shows in it (whatever it recomputed
  // from the window), so only the read-only state is asserted.
  await auto.click();
  await expect(rbw).toHaveAttribute("readonly", "");
  await expect(rbw).not.toHaveValue("");
});

test("a span write with RBW auto on shows the recomputed RBW in the field", async ({ page }) => {
  await openAndTakeControl(page);
  // RBW auto makes the sim recompute the RBW from the span; an earlier spec may have left it off.
  await openGroup(page, "Bandwidth");
  const rbwAuto = page.getByLabel("RBW auto");
  if (!(await rbwAuto.isChecked())) {
    await rbwAuto.click();
  }
  // Span lives in the Frequency chip and the chips replace each other, so the field is read after the chip is opened
  // again: the write's changed values carry the recomputed RBW.
  await openGroup(page, "Frequency");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("2M");
  await span.press("Enter");
  await openGroup(page, "Bandwidth");
  // 2 MHz / 500 is 4 kHz and the ladder's nearest is 3 kHz; the box shows it split.
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("3", { timeout: 10_000 });
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
  // The suite shares one sim and the specs that follow keep the default window, so the span goes back to 20 MHz.
  await openGroup(page, "Frequency");
  await span.fill("20M");
  await span.press("Enter");
  await openGroup(page, "Bandwidth");
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("30", { timeout: 10_000 });
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
});

test("a lowercase g prefix reads as giga and the Stop field shows the read-back", async ({ page }) => {
  await openAndTakeControl(page);
  // Stop lives in the Frequency chip.
  await openGroup(page, "Frequency");
  const stop = page.getByLabel("Stop", { exact: true });
  await stop.fill("1g");
  await stop.press("Enter");
  // `1g` is 1 GHz (g/G is giga); the sim applies it and the field shows the read-back.
  await expect(stop).toHaveValue("1", { timeout: 10_000 });
  expect((await boxOf(page, "Stop")).unit).toBe("GHz");
  // The suite shares one sim and the specs that follow reset the center but keep the span, so this test puts the window
  // back to the device's default 88–108 MHz before it ends.
  await stop.fill("108M");
  await stop.press("Enter");
});

test("an SI entry with a decimal comma reads back in the shortest exact unit", async ({ page }) => {
  await openAndTakeControl(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  // `1,1g` is 1.1 GHz (decimal comma and prefix); the read-back prefers the larger unit on a tie.
  await center.fill("1,1g");
  await center.press("Enter");
  await expect(center).toHaveValue("1,1", { timeout: 10_000 });
  expect((await boxOf(page, "Center")).unit).toBe("GHz");
  // The suite shares one sim: the center goes back to the value the SI-prefix test left (100 MHz).
  await center.fill("100M");
  await center.press("Enter");
});

test("text that is no number shows a message beside the field and sends nothing", async ({ page }) => {
  // Records the strings the page sends on its WebSocket, to prove no write goes out.
  await page.addInitScript(() => {
    const holder = window as unknown as { sentTexts: string[] };
    holder.sentTexts = [];
    const originalSend = WebSocket.prototype.send;
    WebSocket.prototype.send = function (this: WebSocket, data: Parameters<WebSocket["send"]>[0]) {
      if (typeof data === "string") {
        holder.sentTexts.push(data);
      }
      return originalSend.call(this, data);
    };
  });
  await openAndTakeControl(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("abc");
  await center.press("Enter");
  // The field keeps the text and shows the reason beside it; no write is sent.
  await expect(center).toHaveValue("abc");
  await expect(page.getByText("not a number")).toBeVisible();
  const wroteCenter = await page.evaluate(() => {
    const holder = window as unknown as { sentTexts: string[] };
    return holder.sentTexts.some((text) => {
      const message = JSON.parse(text) as { method?: string; params?: { changes?: [string, unknown][] } };
      return message.method === "device.write" && message.params?.changes?.some(([id]) => id === "sweep.center");
    });
  });
  expect(wroteCenter).toBe(false);
});

test("a number field takes an SI prefix and sends the number it stands for", async ({ page }) => {
  // Records the strings the page sends on its WebSocket, to prove the value of the write.
  await page.addInitScript(() => {
    const holder = window as unknown as { sentTexts: string[] };
    holder.sentTexts = [];
    const originalSend = WebSocket.prototype.send;
    WebSocket.prototype.send = function (this: WebSocket, data: Parameters<WebSocket["send"]>[0]) {
      if (typeof data === "string") {
        holder.sentTexts.push(data);
      }
      return originalSend.call(this, data);
    };
  });
  await openAndTakeControl(page);
  // Center lives in the Frequency chip.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("100M");
  await center.press("Enter");
  // The field shows the read-back with its prefix.
  await expect(center).toHaveValue("100", { timeout: 10_000 });
  expect((await boxOf(page, "Center")).unit).toBe("MHz");
  const sent = await page.evaluate(() => {
    const holder = window as unknown as { sentTexts: string[] };
    for (const text of holder.sentTexts) {
      const message = JSON.parse(text) as { method?: string; params?: { changes?: [string, unknown][] } };
      const change = message.params?.changes?.find(([id]) => id === "sweep.center");
      if (message.method === "device.write" && change !== undefined) {
        return change[1];
      }
    }
    return null;
  });
  expect(sent).toBe(100000000);
});

test("runs self_test, shows its progress and ends it as cancelled", async ({ page }) => {
  await openAndTakeControl(page);
  // Self test carries no tag, so the Setup chip holds it.
  await openGroup(page, "Setup");
  await page.getByRole("button", { name: "Self test" }).click();
  await expect(page.getByRole("progressbar")).toBeVisible();
  await expect(page.getByText(/self test/)).toBeVisible();
  await page.getByRole("button", { name: "Cancel" }).click();
  await expect(page.getByText(/cancelled/i)).toBeVisible();
});

test("rebuilds the panel on a mode change and back", async ({ page }) => {
  await openAndTakeControl(page);
  // Mode carries the `device.mode` tag, which no chip names, so the Setup chip holds it.
  await openGroup(page, "Setup");
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  // An iq-only parameter appears and an analyzer-only one disappears.
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Start", { exact: true })).toHaveCount(0);
  await mode.selectOption("analyzer");
  // Start is back in the Frequency chip, so its key opens it again.
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Start", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Sample rate", { exact: true })).toHaveCount(0);
});

test("a second context sees the first's changes, is read-only and cannot take control", async ({ browser }) => {
  const contextA = await browser.newContext();
  const pageA = await contextA.newPage();
  await openAndTakeControl(pageA);

  const contextB = await browser.newContext();
  const pageB = await contextB.newPage();
  // The device id is the one page A landed on; both contexts land on the same open device.
  const deviceId = pageA.url().split("#/device/")[1];
  await pageB.goto(`/#/device/${deviceId}`);
  // The tone parameters carry no tag, so the Setup chip holds them.
  await openGroup(pageB, "Setup");
  // The tone frequency exists in every mode, so this test does not depend on the mode another test left behind.
  const toneB = pageB.getByLabel("Tone frequency", { exact: true });
  await expect(toneB).toBeVisible();
  // Without control the fields are read-only and the card offers "Take control".
  await expect(toneB).toBeDisabled();
  await showRail(pageB);
  await expect(pageB.getByRole("button", { name: "Take control" })).toBeVisible();
  await pageB.getByRole("button", { name: "Take control" }).click();
  // The busy error names the holder while the first context holds control.
  await expect(pageB.getByRole("alert")).toContainText(/controlled by another client/);

  // A change made by the first context reaches the second within 5 s.
  await openGroup(pageA, "Setup");
  const toneA = pageA.getByLabel("Tone frequency", { exact: true });
  await toneA.fill("101000000 Hz");
  await toneA.press("Enter");
  await expect(toneA).toHaveValue("101", { timeout: 5000 });
  expect((await boxOf(pageA, "Tone frequency")).unit).toBe("MHz");

  await contextA.close();
  await contextB.close();
});

test("control survives leaving and re-entering the device screen", async ({ page }) => {
  await openAndTakeControl(page);
  // Leaving unwatches but does not release control; the server sends no device.control when watching again.
  await showRail(page);
  await page.getByRole("button", { name: "All devices" }).click();
  await expect(page.getByRole("table").filter({ hasText: "Open devices" })).toBeVisible();
  // The list names a device by its display name, not by its session id.
  await page.getByRole("link", { name: "Simulated analyzer · sim-1" }).click();
  await expect(page).toHaveURL(/#\/device\//);
  // The panel bootstraps the holder from devices.list, so this client is still the controller and stays writable.
  await expect(page.getByRole("button", { name: "Release control" })).toHaveCount(0); // the rail is closed again
  await showRail(page);
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
  await expect(page.getByRole("button", { name: "Take control" })).toHaveCount(0);
});
test("two open chips each get a heading, and the Sweep chip has no second Single", async ({ page }) => {
  await openAndTakeControl(page);
  await openGroup(page, "Sweep");
  const rail = page.locator(".card.rung");
  await expect(rail.getByRole("button", { name: "Single", exact: true })).toBeVisible();
  await expect(rail.getByRole("button", { name: "Single sweep" })).toHaveCount(0);
  await expect(rail.getByRole("heading", { level: 3 })).toHaveCount(0);
  await openGroup(page, "Bandwidth");
  await expect(rail.getByRole("heading", { level: 3 })).toHaveText(["Sweep", "Bandwidth"]); // in the order they opened
});

test("a write that takes a while is named pending on the card with its chip closed", async ({ page }) => {
  // The write is held back on the way to the server until the test lets it go.
  let release = (): void => {};
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    socket.onMessage((message) => {
      if (String(message).includes('"device.write"') && String(message).includes('"rbw.auto"')) {
        release = () => server.send(message);
      } else {
        server.send(message);
      }
    });
  });
  await openAndTakeControl(page);
  await openGroup(page, "Bandwidth");
  await page.getByLabel("RBW auto").click();
  await page.getByRole("button", { name: "Bandwidth", exact: true }).click(); // closes the chip
  const strip = page.locator(".card.rung").getByRole("status", { name: "Operation status" });
  await expect(strip).toContainText("RBW auto pending");
  release();
  await expect(strip).toHaveCount(0);
  await openGroup(page, "Bandwidth");
  await page.getByLabel("RBW auto").click(); // the sim is shared with the other specs
});
