import { defineConfig } from "@playwright/test";

// CTest passes the rfb binary and the built web UI directory. The tests' servers search no real network; the discovery spec
// names a loopback port of its own.
process.env.RFBENCH_DISCOVERY = "off";

const patience = 30_000; // a shared runner is slow, and a wait ends as soon as its condition holds

export default defineConfig({
  testDir: "./e2e",
  // One sim device serves every spec, so the files run one after another.
  workers: 1,
  timeout: 120_000,
  expect: { timeout: patience },
  projects: [{ name: "chromium" }],
  use: {
    baseURL: `http://127.0.0.1:${process.env.RFBENCH_PORT ?? 18080}`,
    actionTimeout: patience,
    navigationTimeout: patience,
  },
  webServer: {
    command: `${process.env.RFBENCH_RFB} serve --port ${process.env.RFBENCH_PORT ?? 18080} --webui ${process.env.RFBENCH_WEBUI_DIR}`,
    url: `http://127.0.0.1:${process.env.RFBENCH_PORT ?? 18080}`,
    timeout: patience,
    reuseExistingServer: false,
  },
});