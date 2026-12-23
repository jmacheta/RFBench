import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

// No axis moves from sweep to sweep: the page's socket is routed through the spec, which changes the level and the
// phase slope of every sweep on the way, and every view's axis attributes are recorded while the sweeps run. Then the
// manual ranges over an axis. The spec runs its own server.

const server = new OwnServer(18780);
const test = base.extend({});
test.use({ baseURL: server.base, viewport: { width: 1600, height: 900 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

/** What the routed socket does to the sweeps. */
interface Feed {
  frames: number; // sweeps passed on
  partial: boolean; // mark sweeps as partial
  level: (frame: number) => number; // dB added to every level
  untagged: boolean; // the schema loses the device's level axis
}

/** Rewrites one binary frame: complex points scaled and given a phase slope, real levels shifted. */
function rewrite(message: Buffer, feed: Feed): Buffer {
  const length = message.readUInt32LE(0);
  const header = JSON.parse(message.subarray(4, 4 + length).toString("utf8"));
  const data = Buffer.from(message.subarray(4 + length + ((4 - (length % 4)) % 4)));
  const frame = feed.frames++;
  const db = feed.level(frame);
  const gain = 10 ** (db / 20);
  const points = header.x.points?.length ?? header.x.count;
  let at = 0;
  for (const channel of header.channels) {
    for (let index = 0; index < points; ++index) {
      if (channel.complex) {
        const re = data.readFloatLE(at) * gain;
        const im = data.readFloatLE(at + 4) * gain;
        const turn = -index * (frame % 5) * 0.02;
        data.writeFloatLE(re * Math.cos(turn) - im * Math.sin(turn), at);
        data.writeFloatLE(re * Math.sin(turn) + im * Math.cos(turn), at + 4);
        at += 8;
      } else {
        data.writeFloatLE(data.readFloatLE(at) + db, at);
        at += 4;
      }
    }
  }
  if (feed.partial) {
    header.complete = false;
  }
  const text = Buffer.from(JSON.stringify(header), "utf8");
  const out = Buffer.alloc(4 + text.length + ((4 - (text.length % 4)) % 4));
  out.writeUInt32LE(text.length, 0);
  text.copy(out, 4);
  return Buffer.concat([out, data]);
}

/** Routes the page's socket through the feed. */
async function route(page: Page, feed: Feed): Promise<void> {
  await page.routeWebSocket("**/ws", (socket) => {
    const upstream = socket.connectToServer();
    upstream.onMessage((message) => {
      if (typeof message !== "string") {
        socket.send(rewrite(message, feed));
      } else {
        socket.send(feed.untagged ? message.replaceAll("spectrum.display_range", "x.display_range") : message);
      }
    });
  });
}

/** A feed whose levels stay put for now; `swing` then moves them by up to 80 dB from sweep to sweep. */
const still = (untagged = false): Feed => ({ frames: 0, partial: false, level: () => 0, untagged });
const swing = (feed: Feed): void => {
  feed.level = (frame) => [0, 25, -30, 50, -10][frame % 5];
};

async function open(page: Page, address: string): Promise<void> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
}

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);

/** The axis attributes of every plot, one line each. */
const axes = (page: Page): Promise<string[]> =>
  page.locator("[data-stream][data-y-min], canvas[data-radius], .bar[data-clip]").evaluateAll((plots) =>
    plots.map((plot) => {
      const data = (plot as HTMLElement).dataset;
      return data.yMin !== undefined ? `${data.yMin}…${data.yMax} ${data.y2Min ?? ""}…${data.y2Max ?? ""}` : data.radius !== undefined ? `r ${data.radius}` : (plot.querySelector("span")!.textContent ?? "").replace("◂ ", "");
    }),
  );

/**
 * Records every value the axis attributes take while `sweeps` sweeps pass and expects one per axis: the one it starts
 * with.
 */
async function expectStill(page: Page, feed: Feed, sweeps = 12): Promise<void> {
  await page.evaluate(() => {
    const seen: string[] = [];
    (window as unknown as { axisMoves: string[] }).axisMoves = seen;
    new MutationObserver((changes) => {
      for (const change of changes) {
        const now = (change.target as Element).getAttribute(change.attributeName!);
        if (change.oldValue !== null && change.oldValue !== now) {
          seen.push(`${change.attributeName} ${change.oldValue} -> ${now}`);
        }
      }
    }).observe(document.body, { subtree: true, attributes: true, attributeOldValue: true, attributeFilter: ["data-y-min", "data-y-max", "data-y2-min", "data-y2-max", "data-radius"] });
  });
  const before = await axes(page);
  const from = feed.frames;
  await expect.poll(() => feed.frames, { timeout: 30_000 }).toBeGreaterThan(from + sweeps);
  expect(await page.evaluate(() => (window as unknown as { axisMoves: string[] }).axisMoves)).toEqual([]);
  expect(await axes(page)).toEqual(before);
}

/** The plots drawn and their axes set. */
async function fitted(page: Page, count: number): Promise<void> {
  await expect.poll(async () => (await axes(page)).filter((line) => !line.startsWith("…")).length, { timeout: 20_000 }).toBe(count);
}

test("the spectrum, split plots and waterfall of a device without a reference level hold their axes", async ({ page }) => {
  const feed = still(true);
  await route(page, feed);
  await open(page, "sim:analyzer");
  await showRail(page);
  await page.getByRole("button", { name: "Preset 2 stacked", exact: true }).click();
  await page.getByRole("button", { name: "Hide the device rail" }).click();
  const plot = tile(page, 1).locator("[data-stream]");
  await expect(plot).toHaveAttribute("data-y-min", /-?\d/);
  // At least 100 dB, with headroom above the highest value.
  expect(Number(await plot.getAttribute("data-y-max")) - Number(await plot.getAttribute("data-y-min"))).toBeGreaterThanOrEqual(100);
  swing(feed);
  await expectStill(page, feed);
  // Data that left the range is marked.
  await expect(plot).toHaveAttribute("data-clip", /above/, { timeout: 20_000 });
  await expect(tile(page, 2).locator(".bar")).toHaveAttribute("data-clip", /above/, { timeout: 20_000 });
});

test("partial sweeps stand in and the axis settles once on the first complete one", async ({ page }) => {
  const feed = still(true);
  feed.partial = true;
  feed.level = () => -60;
  await route(page, feed);
  await open(page, "sim:analyzer");
  const plot = tile(page, 1).locator("[data-stream]");
  await expect(plot).toHaveAttribute("data-y-max", /-?\d/);
  const provisional = await plot.getAttribute("data-y-max");
  feed.level = () => 0;
  const from = feed.frames;
  await expect.poll(() => feed.frames).toBeGreaterThan(from + 5);
  expect(await plot.getAttribute("data-y-max")).toBe(provisional);
  feed.partial = false;
  await expect(plot).not.toHaveAttribute("data-y-max", provisional!);
  swing(feed);
  await expectStill(page, feed);
});

test("every VNA view holds its axes", async ({ page }) => {
  const feed = still();
  await route(page, feed);
  await open(page, "sim:vna?speed=5");
  await expect(page.locator("section.tile")).toHaveCount(4);
  await fitted(page, 4); // log mag, Smith, mag + phase, VSWR
  swing(feed);
  await expectStill(page, feed);
  const view = async (index: number, id: string): Promise<void> => {
    await page.getByLabel(`View of tile ${index}`).selectOption(`s_parameters|${id}`);
  };
  feed.level = () => 0;
  await view(1, "vna_returnloss");
  await view(2, "vna_polar");
  await view(3, "vna_delay");
  await view(4, "vna_phase");
  await tile(page, 4).getByLabel("Unwrap", { exact: true }).check();
  await fitted(page, 4);
  swing(feed);
  await expectStill(page, feed);
  feed.level = () => 0;
  await view(1, "vna_time");
  await showRail(page);
  const vna = card(page, "sim:vna?speed=5");
  await vna.getByRole("button", { name: "Traces", exact: true }).click();
  await vna.locator("[data-trace-data] .shexpand").click();
  await vna.getByLabel("Time domain mode").selectOption("bandpass");
  await page.getByRole("button", { name: "Hide the device rail" }).click();
  await fitted(page, 4);
  const from = feed.frames;
  await expect.poll(() => feed.frames, { timeout: 20_000 }).toBeGreaterThan(from + 5);
  swing(feed);
  await expectStill(page, feed);
});

test("a range set on an axis stays with the tile, moves by wheel and drag and goes back with Reset", async ({ page }) => {
  await open(page, "sim:vna?speed=5");
  await expect(page.locator("section.tile")).toHaveCount(4);
  const plot = tile(page, 1).locator("[data-vna-view]");
  await expect(plot).toHaveAttribute("data-y-min", /-?\d/);
  const held = [await plot.getAttribute("data-y-min"), await plot.getAttribute("data-y-max")];
  const range = async (): Promise<number[]> => [Number(await plot.getAttribute("data-y-min")), Number(await plot.getAttribute("data-y-max"))];
  const handle = tile(page, 1).getByRole("button", { name: "Y axis range" });
  await handle.click();
  const fields = tile(page, 1).getByRole("form", { name: "Y range" });
  await fields.getByLabel("Min").fill("-30");
  await fields.getByLabel("Max").fill("-40");
  await fields.getByRole("button", { name: "Set", exact: true }).click();
  await expect(fields.getByRole("alert")).toBeVisible(); // the ends crossed
  await fields.getByLabel("Max").fill("6");
  await fields.getByRole("button", { name: "Set", exact: true }).click();
  await expect.poll(range).toEqual([-30, 6]);
  // The wheel zooms about the pointer; dragging down brings higher values into view.
  await handle.hover();
  await page.mouse.wheel(0, -100);
  await expect.poll(async () => (await range())[1] - (await range())[0]).toBeCloseTo(28.8, 3);
  const zoomed = await range();
  const box = (await handle.boundingBox())!;
  await page.mouse.move(box.x + 20, box.y + 100);
  await page.mouse.down();
  await page.mouse.move(box.x + 20, box.y + 160, { steps: 3 });
  await page.mouse.up();
  await expect.poll(async () => (await range())[0]).toBeGreaterThan(zoomed[0]);
  await expect(fields).toHaveCount(0); // a drag opens nothing
  await handle.focus();
  const before = await range();
  await page.keyboard.press("ArrowDown");
  await expect.poll(async () => (await range())[0]).toBeLessThan(before[0]);
  const kept = await range();
  await page.reload();
  await expect.poll(range).toEqual(kept);
  await plot.click({ button: "right", position: { x: 300, y: 80 } });
  await page.getByRole("menuitem", { name: "Reset Y range" }).click();
  await expect.poll(async () => [await plot.getAttribute("data-y-min"), await plot.getAttribute("data-y-max")]).toEqual(held);
  await plot.click({ button: "right", position: { x: 300, y: 80 } });
  await page.getByRole("menuitem", { name: "Set Y range…" }).click();
  await expect(fields.getByLabel("Min")).toBeFocused();
  await page.keyboard.press("Escape");
  await expect(fields).toHaveCount(0);
  // The phase of mag + phase has its own axis on the right.
  await tile(page, 3).getByRole("button", { name: "Phase axis range" }).click();
  const phase = tile(page, 3).getByRole("form", { name: "Phase range" });
  await phase.getByLabel("Min").fill("-90");
  await phase.getByLabel("Max").fill("90");
  await phase.getByRole("button", { name: "Set", exact: true }).click();
  await expect(tile(page, 3).locator("[data-vna-view]")).toHaveAttribute("data-y2-max", "90");
});
