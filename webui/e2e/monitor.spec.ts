import {expect, type Page, test} from "@playwright/test";
import {readFileSync} from "node:fs";

import {card, openGroup, openSim, OwnServer, writeSettings} from "./helpers";

// Monitoring on the sim: the tone at 100 MHz, −40 dBm. The panel's section, its list and time axis, the CSV and the logs.

const server = new OwnServer(19420);
const address = "sim:analyzer";
const shots = process.env.RFBENCH_SHOTS;

test.describe.configure({mode : "serial"});
test.use({baseURL : server.base, viewport : {width : 1280, height : 900}});

let page: Page;
let device = "";
const problems: string[] = [];

const section = () => page.getByTestId("monitor");
const entries = () => section().locator("tbody tr");
const events = async(): Promise<{start : string; end : string | null; x : number; level : number; margin : number; note?: string}[]> =>
    (await server.rpc("monitor.events", {device})).events;
const tune = (center: number) => writeSettings(server, device, [ [ "sweep.center", center ], [ "sweep.span", 1e6 ] ]);

test.beforeAll(async ({browser}) => {
  await server.start({XDG_DATA_HOME : test.info().outputPath("data")});
  page = await browser.newPage({viewport : {width : 1280, height : 900}, baseURL : server.base});
  page.on("pageerror", (error) => problems.push(error.message));
  await openSim(page);
  [device] = await server.open(address);
  await tune(100e6);
  await openGroup(page, "Measure", card(page, address));
});
test.afterAll(async () => {
  await page.close();
  await server.stop();
  expect(problems).toEqual([]);
});

test("a threshold under the tone lists it with the server's values", async () => {
  await section().getByRole("button", {name : "Start"}).click();
  await expect(section().getByRole("alert")).toHaveText("Threshold: no value");
  await page.getByLabel("Threshold").fill("-60");
  await page.getByLabel("Threshold").press("Tab");
  await section().getByRole("button", {name : "Start"}).click();
  await expect(entries()).toHaveCount(1);
  await expect(section().getByRole("button", {name : "Stop"})).toBeVisible();
  const [event] = await events();
  const cells = entries().first().locator("td");
  expect(Math.abs(event.x - 100e6)).toBeLessThan(10e3);
  expect(Math.abs(event.level + 40)).toBeLessThan(1.5);
  // the worst sweep can still change under the page
  await expect.poll(async () => cells.nth(3).textContent()).toBe((await events())[0].level.toFixed(1).replace("-", "−"));
  await expect(cells.nth(2)).toContainText("MHz");
  await expect(cells.nth(4)).toHaveText(/^−(19|20|21)\.\d$/);
  await expect(section().getByTestId("monitor-timeline").locator("span.fail").first()).toBeVisible();
});

test("five seconds without a move", async () => {
  await page.waitForTimeout(1500);
  const seen = await section().evaluate(
      (element) => new Promise<string[]>((resolve) => {
        const boxes = new Set<string>();
        const end = performance.now() + 5000;
        const sample = (): void => {
          boxes.add(
              [...element.querySelectorAll(".shead, .shead button, th, tbody tr, tbody td, .axis, .bar button") ]
                  .map((part) => {
                    const box = part.getBoundingClientRect();
                    return [ box.x, box.y, box.width, box.height ].map(Math.round).join(" ");
                  })
                  .join("|"),
          );
          if(performance.now() < end) {
            requestAnimationFrame(sample);
          } else {
            resolve([...boxes ]);
          }
        };
        sample();
      }),
  );
  expect(seen).toHaveLength(1);
});

test("a click puts the plot on the event", async () => {
  await tune(100.3e6);
  await expect(entries()).toHaveCount(3);
  const plot = page.locator('section[aria-label="Tile 1"] .plot-canvas').first();
  await entries().last().getByRole("button").click();
  await expect.poll(async () => Number(await plot.getAttribute("data-x-max")) - Number(await plot.getAttribute("data-x-min"))).toBeLessThan(0.1);
  expect(Number(await plot.getAttribute("data-x-min"))).toBeLessThan(100);
  expect(Number(await plot.getAttribute("data-x-max"))).toBeGreaterThan(100);
});

test("new entries leave the list where it is scrolled", async () => {
  for(let round = 0; round < 8; round += 1) {
    const before = await entries().count();
    await tune(round % 2 === 0 ? 100e6 : 100.3e6);
    await expect.poll(() => entries().count()).toBeGreaterThan(before);
  }
  const list = section().locator(".list");
  await list.evaluate((element) => (element.scrollTop = 100));
  const top = () => list.evaluate((element) => {
    const from = element.getBoundingClientRect().top;
    const row = [...element.querySelectorAll("tbody tr") ].find((one) => one.getBoundingClientRect().top >= from + 20)!;
    return {id : row.getAttribute("data-event"), at : Math.round(row.getBoundingClientRect().top - from)};
  });
  const held = await top();
  const before = await entries().count();
  await tune(100e6);
  await expect.poll(() => entries().count()).toBeGreaterThan(before);
  expect(await top()).toEqual(held);
});

test("the CSV holds every entry with UTC times", async () => {
  await section().getByRole("button", {name : "Stop"}).click();
  await expect(section().getByRole("button", {name : "Start"})).toBeVisible();
  const download = page.waitForEvent("download");
  await section().getByRole("button", {name : "Export CSV"}).click();
  const file = await (await download).path();
  const lines = readFileSync(file, "utf8").trimEnd().split("\n");
  const held = await events();
  expect(lines).toHaveLength(held.length + 1);
  expect(lines[0]).toContain("start_utc");
  expect(lines[1].startsWith(`${held[0].start},${held[0].end},`)).toBe(true);
});

test("fits at 800, 1280 and 1920 px, light and dark", async () => {
  for(const width of [800, 1280, 1920]) {
    for(const scheme of ["light", "dark"] as const) {
      await page.setViewportSize({width, height : 900});
      await page.emulateMedia({colorScheme : scheme});
      await openGroup(page, "Measure", card(page, address));
      await section().scrollIntoViewIfNeeded();
      await expect(entries().first()).toBeVisible();
      const cut = await section().evaluate(
          (element) => [element, ...element.querySelectorAll("*")]
                           .filter((part) => !part.classList.contains("list") && !part.classList.contains("mark") &&
                                             part.scrollWidth > part.clientWidth + 1 && part.clientWidth > 0)
                           .map((part) => `${part.tagName} ${part.textContent?.trim().slice(0, 40)}`),
      );
      expect(cut, `${width} ${scheme}`).toEqual([]);
      if(shots !== undefined) {
        await page.screenshot({path : `${shots}/monitor-${width}-${scheme}.png`});
      }
    }
  }
  await page.setViewportSize({width : 1280, height : 900});
});

test("the logs are listed with a download and are deleted", async () => {
  await page.goto("/");
  const table = page.getByRole("table", {name : "Monitor logs"});
  await expect(table.getByRole("row")).toHaveCount(2);
  const link = table.getByRole("link", {name : /^Download the log/});
  const response = await page.request.get((await link.getAttribute("href"))!);
  expect((await response.text()).split("\n")[0]).toContain('"threshold":-60');
  page.once("dialog", (dialog) => void dialog.accept());
  await table.getByRole("button", {name : /^Delete/}).click();
  await expect(table).toHaveCount(0);
});

test("a running monitor shows the settings it runs with, also after a reload", async () => {
  await server.rpc("monitor.stop", {device}).catch(() => {}); // none may run
  await server.rpc("monitor.start", {device, stream : "spectrum", threshold : -60, hysteresis_db : 3, hold_s : 10});
  await page.reload();
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Measure", card(page, address));
  const expand = section().locator(".shexpand");
  if ((await expand.getAttribute("aria-expanded")) !== "true") {
    await expand.click();
  }
  const more = section().getByRole("button", {name : "More"});
  if ((await more.getAttribute("aria-expanded")) !== "true") {
    await more.click();
  }
  await expect(page.getByLabel("Threshold")).toHaveValue("−60");
  await expect(page.getByLabel("Hysteresis")).toHaveValue("3");
  await expect(page.getByLabel("Hold", {exact : true})).toHaveValue("10");
  await server.rpc("monitor.stop", {device});
});
