import { defineConfig } from "@playwright/test";

// CTest passes the rfb binary and the built web UI directory; the webServer serves the UI on port 18080. Every wait,
// the test itself included, stays within 10 s.
// The servers of the tests search no real network; the discovery spec names a loopback port of its own.
process.env.RFBENCH_DISCOVERY = "off";

export default defineConfig({
  testDir: "./e2e",
  // One sim device serves every spec and control of it is exclusive, so the files run one after another.
  workers: 1,
  timeout: 10_000,
  expect: { timeout: 10_000 },
  projects: [{ name: "chromium" }],
  use: {
    baseURL: `http://127.0.0.1:${process.env.RFBENCH_PORT ?? 18080}`,
    actionTimeout: 10_000,
    navigationTimeout: 10_000,
  },
  webServer: {
    command: `${process.env.RFBENCH_RFB} serve --port ${process.env.RFBENCH_PORT ?? 18080} --webui ${process.env.RFBENCH_WEBUI_DIR}`,
    url: `http://127.0.0.1:${process.env.RFBENCH_PORT ?? 18080}`,
    timeout: 10_000,
    reuseExistingServer: false,
  },
});