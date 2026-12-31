import { expect, test } from "@playwright/test";
import { boxOf, openSim, openGroup, rpc } from "./helpers";

// Discovery may list real devices too: only the sim rows are asserted.

test("snaps an RBW outside the ladder to the nearest step and the auto switch makes the box read-only", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Bandwidth");
  const auto = page.getByLabel("RBW auto");
  const rbw = page.getByLabel("RBW", { exact: true });
  await expect(auto).toBeChecked();
  await expect(rbw).toHaveAttribute("readonly", "");
  const autoBox = await boxOf(page, "RBW");
  expect(autoBox.value).toMatch(/^\d/); // a mantissa, whatever the device currently holds
  await auto.click();
  await expect(rbw).toBeEnabled();
  await expect(rbw).not.toHaveAttribute("readonly");
  await rbw.fill("4000 Hz");
  await rbw.press("Enter");
  // 4 kHz is no ladder step.
  await expect(rbw).toHaveValue("3");
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
  // The value is not asserted: the device recomputes it from the window.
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
  await openGroup(page, "Frequency");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("2M");
  await span.press("Enter");
  await openGroup(page, "Bandwidth");
  // 2 MHz / 500 is 4 kHz, and the ladder's nearest is 3 kHz.
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("3");
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
  // The specs that follow keep the default window: back to 20 MHz.
  await openGroup(page, "Frequency");
  await span.fill("20M");
  await span.press("Enter");
  await openGroup(page, "Bandwidth");
  await expect(page.getByLabel("RBW", { exact: true })).toHaveValue("30");
  expect((await boxOf(page, "RBW")).unit).toBe("kHz");
});

test("a lowercase g prefix reads as giga and the Stop field shows the read-back", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Frequency");
  const stop = page.getByLabel("Stop", { exact: true });
  await stop.fill("1g");
  await stop.press("Enter");
  // g and G are giga.
  await expect(stop).toHaveValue("1");
  expect((await boxOf(page, "Stop")).unit).toBe("GHz");
  // The specs that follow keep the span: back to the default 88–108 MHz.
  await stop.fill("108M");
  await stop.press("Enter");
});

test("an SI entry with a decimal comma reads back in the shortest exact unit", async ({ page }) => {
  await openSim(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  // Decimal comma and prefix.
  await center.fill("1,1g");
  await center.press("Enter");
  await expect(center).toHaveValue("1.1");
  expect((await boxOf(page, "Center")).unit).toBe("GHz");
  // The value the SI-prefix test left.
  await center.fill("100M");
  await center.press("Enter");
});

test("text that is no number shows a message beside the field and sends nothing", async ({ page }) => {
  // To prove that no write goes out.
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
  await expect(center).toHaveValue("abc");
  await expect(page.getByText("not a number")).toBeVisible();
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
  // To prove the value of the write.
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
  await center.fill("100M");
  await center.press("Enter");
  await expect(center).toHaveValue("100");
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
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Start", { exact: true })).toHaveCount(0);
  await mode.selectOption("analyzer");
  await openGroup(page, "Frequency");
  await expect(page.getByLabel("Start", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Sample rate", { exact: true })).toHaveCount(0);
});

test("a measurement picked in the IQ mode starts on the received band", async ({ page }) => {
  await openSim(page);
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  // A measurement picked before belongs to the old mode.
  await expect(page.locator('[data-stream="rx.spectrum"]').first()).toBeVisible();
  await openGroup(page, "Measure");
  const measurement = page.getByLabel("Measurement", { exact: true });
  await measurement.selectOption("aclr");
  await expect(page.getByRole("button", { name: "Edit adjacent channels…" })).toBeVisible();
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
  const open: { address: string; device: string }[] = (await rpc(page, "devices.list", {})).devices;
  await rpc(page, "device.close", { device: open.find((entry) => entry.address === "sim:vna")!.device, force: true });
  expect(errors).toEqual([]);
});

test("a second context sees the first's changes and writes too", async ({ browser }) => {
  const contextA = await browser.newContext();
  const pageA = await contextA.newPage();
  await openSim(pageA);

  const contextB = await browser.newContext();
  const pageB = await contextB.newPage();
  const deviceId = pageA.url().split("#/device/")[1];
  await pageB.goto(`/#/device/${deviceId}`);
  // The tone parameters carry no tag, so the Setup chip holds them.
  await openGroup(pageB, "Setup");
  // The tone frequency exists in every mode, whichever another test left behind.
  const toneB = pageB.getByLabel("Tone frequency", { exact: true });
  await expect(toneB).toBeVisible();
  await openGroup(pageA, "Setup");
  const toneA = pageA.getByLabel("Tone frequency", { exact: true });
  await toneA.fill("101000000 Hz");
  await toneA.press("Enter");
  await expect(toneA).toHaveValue("101");
  expect((await boxOf(pageA, "Tone frequency")).unit).toBe("MHz");
  await expect(toneB).toHaveValue("101");
  await toneB.fill("102000000 Hz");
  await toneB.press("Enter");
  await expect(toneA).toHaveValue("102");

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
  await expect(rail.locator('.section-head button[aria-expanded="true"] .name')).toHaveText(["Bandwidth", "Sweep"]);
});

test("a write that takes a while is named pending on the card with its chip closed", async ({ page }) => {
  // The write is held back until the test lets it go.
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

test("the answer of an older write does not take back a newer one that is under way", async ({ page }) => {
  // The writes of the tone are held back until the test lets each go.
  const held: (() => void)[] = [];
  let answered = 0;
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    socket.onMessage((message) => {
      if (String(message).includes('"device.write"') && String(message).includes('"tone.frequency"')) {
        held.push(() => server.send(message));
      } else {
        server.send(message);
      }
    });
    server.onMessage((message) => {
      answered += String(message).includes('"results"') && String(message).includes('"tone.frequency"') ? 1 : 0;
      socket.send(message);
    });
  });
  await openSim(page);
  await openGroup(page, "Setup");
  const tone = page.getByLabel("Tone frequency", { exact: true });
  for (const text of ["101M", "102M"]) {
    await tone.fill(text);
    await tone.press("Enter");
  }
  await expect.poll(() => held.length).toBe(2);
  held[0]();
  await expect.poll(() => answered).toBe(1);
  await page.waitForTimeout(300); // the field would move with the answer
  await expect(tone).toHaveValue("102");
  held[1]();
  await expect.poll(() => answered).toBe(2);
  await expect(tone).toHaveValue("102");
});
