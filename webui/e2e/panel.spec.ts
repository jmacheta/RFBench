import { expect, test } from "@playwright/test";
import { boxOf, openSim, openGroup, rpc, showRail } from "./helpers";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do). Every wait stays within 10 s (playwright.config.ts).

test("snaps an RBW outside the ladder to the nearest step and the auto switch makes the box read-only", async ({ page }) => {
  await openSim(page);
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
  await openSim(page);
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
  await openSim(page);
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
  await openSim(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  // `1,1g` is 1.1 GHz (decimal comma and prefix); the read-back prefers the larger unit on a tie.
  await center.fill("1,1g");
  await center.press("Enter");
  await expect(center).toHaveValue("1.1", { timeout: 10_000 });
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
  await openSim(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("abc");
  await center.press("Enter");
  // The field keeps the text and shows the reason beside it; no write is sent.
  await expect(center).toHaveValue("abc");
  await expect(page.getByText("not a number")).toBeVisible();
  // Left, it shows the value again.
  await center.blur();
  await expect(center).toHaveValue(/^\d/);
  const wroteCenter = await page.evaluate(() => {
    const holder = window as unknown as { sentTexts: string[] };
    return holder.sentTexts.some((text) => {
      const message = JSON.parse(text) as { method?: string; params?: { changes?: [string, unknown][] } };
      return message.method === "device.write" && message.params?.changes?.some(([id]) => id === "sweep.center");
    });
  });
  expect(wroteCenter).toBe(false);
});

test("a click selects the whole field, the arrows and the wheel step it, a value beyond the range says its limit", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("100M");
  await center.press("Enter");
  await expect(center).toHaveValue("100");
  await center.blur();
  await center.click();
  await page.keyboard.type("98"); // over the selected text
  await page.keyboard.press("Enter");
  await expect(center).toHaveValue("98");
  await page.keyboard.press("ArrowUp");
  await expect(center).toHaveValue("99");
  await center.hover();
  await page.mouse.wheel(0, 100);
  await expect(center).toHaveValue("98");
  // the burst was written, not only shown
  await expect(page.locator(".pending")).toHaveCount(0);
  await center.blur();
  await expect(center).toHaveValue("98");
  await center.fill("99G");
  await expect(page.locator(".prow", { has: center }).locator(".unitcol")).toHaveText("");
  await center.press("Enter");
  await expect(page.locator(".outcome-coerced")).toContainText(/^\s*adjusted to 5\.99 GHz/); // the 20 MHz span stays inside 6 GHz
  await page.getByLabel("Start", { exact: true }).fill("88M");
  await page.getByLabel("Start", { exact: true }).press("Enter");
  await page.getByLabel("Stop", { exact: true }).fill("108M");
  await page.getByLabel("Stop", { exact: true }).press("Enter");
  await expect(center).toHaveValue("98");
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
  await openSim(page);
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
  await openSim(page);
  // Self test carries no tag, so the Setup chip holds it.
  await openGroup(page, "Setup");
  await page.getByRole("button", { name: "Self test" }).click();
  await expect(page.getByRole("progressbar")).toBeVisible();
  await expect(page.getByText(/self test/)).toBeVisible();
  await page.getByRole("button", { name: "Cancel" }).click();
  await expect(page.getByText(/cancelled/i)).toBeVisible();
});

test("rebuilds the panel on a mode change and back", async ({ page }) => {
  await openSim(page);
  // The mode stands over the sections, always in sight.
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  // An iq-only parameter appears and an analyzer-only one disappears.
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Start", { exact: true })).toHaveCount(0);
  await mode.selectOption("analyzer");
  // Start is back in the Frequency chip, so its key opens it again.
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Start", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Sample rate", { exact: true })).toHaveCount(0);
});

test("a measurement picked in the IQ mode starts on the received band", async ({ page }) => {
  await openSim(page);
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  // The plot of the new mode: a measurement picked before it belongs to the old one.
  await expect(page.locator('[data-stream="rx.spectrum"]').first()).toBeVisible();
  await openGroup(page, "Measure");
  const measurement = page.getByLabel("Measurement", { exact: true });
  await measurement.selectOption("aclr");
  await expect(page.getByLabel(/Adjacent channel 1/i).first()).toBeVisible();
  await expect(page.getByRole("alert")).toHaveCount(0);
  await measurement.selectOption("");
  await mode.selectOption("analyzer");
});

// The simulated VNA has no modes: the test sends the schema of another one in its place.
test("a network analyzer that becomes a spectrum analyzer gets the spectrum's view", async ({ page }) => {
  const errors: string[] = [];
  page.on("pageerror", (error) => errors.push(error.message));
  let become = (): void => {};
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    server.onMessage((message) => {
      if (typeof message === "string" && message.includes('"device.schema"')) {
        const event = JSON.parse(message);
        event.params.schema.streams = [{ id: "spectrum", label: "Spectrum", kind: "trace", channels: ["trace[1]"] }];
        become = () => socket.send(JSON.stringify(event));
      }
      socket.send(message);
    });
  });
  await page.goto("/");
  await page.getByRole("button", { name: /^(Open|Show) sim:vna$/ }).click();
  const tiles = page.locator("section.tile");
  await expect(tiles).toHaveCount(4);
  await expect(tiles.last().locator("canvas").first()).toBeVisible();
  become();
  await expect(tiles).toHaveCount(1);
  await expect(page.getByRole("combobox", { name: /^View of/ })).toHaveValue("spectrum|trace");
  await rpc(page, "device.close", { device: page.url().split("#/device/")[1], force: true });
  expect(errors).toEqual([]);
});

test("a second context sees the first's changes and writes too", async ({ browser }) => {
  const contextA = await browser.newContext();
  const pageA = await contextA.newPage();
  await openSim(pageA);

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
  // A change made by the first context reaches the second within 5 s.
  await openGroup(pageA, "Setup");
  const toneA = pageA.getByLabel("Tone frequency", { exact: true });
  await toneA.fill("101000000 Hz");
  await toneA.press("Enter");
  await expect(toneA).toHaveValue("101", { timeout: 5000 });
  expect((await boxOf(pageA, "Tone frequency")).unit).toBe("MHz");
  await expect(toneB).toHaveValue("101", { timeout: 5000 });
  // The second context writes too, and the first hears it.
  await toneB.fill("102000000 Hz");
  await toneB.press("Enter");
  await expect(toneA).toHaveValue("102", { timeout: 5000 });

  await contextA.close();
  await contextB.close();
});

test("two open sections keep their order, and the Sweep section has no second Single", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Sweep");
  const rail = page.locator(".card.rung");
  await expect(rail.getByRole("button", { name: "Single", exact: true })).toBeVisible();
  await expect(rail.getByRole("button", { name: "Single sweep" })).toHaveCount(0);
  await openGroup(page, "Bandwidth");
  // The sections stand in their fixed order, whichever was opened first.
  await expect(rail.locator('.section-head button[aria-expanded="true"] .name')).toHaveText(["Bandwidth", "Sweep"]);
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
  await openSim(page);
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

test("More keeps the expert settings aside, remembers that it is open and names what was changed", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Setup");
  await page.getByLabel("Mode", { exact: true }).selectOption("iq");
  const more = page.locator(".card.rung").getByRole("button", { name: /More/ });
  await expect(more).toHaveAttribute("aria-expanded", "false");
  await expect(page.getByLabel("Overflow every", { exact: true })).toHaveCount(0);
  await more.press("Enter");
  await page.getByLabel("Overflow every", { exact: true }).fill("5");
  await page.getByLabel("Overflow every", { exact: true }).press("Enter");
  await expect(more).toContainText("Overflow every");
  await page.reload();
  await openGroup(page, "Setup");
  await expect(more).toHaveAttribute("aria-expanded", "true");
  await page.getByLabel("Overflow every", { exact: true }).fill("0");
  await page.getByLabel("Overflow every", { exact: true }).press("Enter");
  await expect(more).not.toContainText("Overflow every");
  await more.click();
  await page.getByLabel("Mode", { exact: true }).selectOption("analyzer");
});
