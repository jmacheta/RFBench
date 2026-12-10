import { svelte } from "@sveltejs/vite-plugin-svelte";
import { defineConfig } from "vitest/config";

// CMake builds into its own tree (doc/webui.md#build); a plain `npm run build` lands in dist/.
export default defineConfig({
  plugins: [svelte()],
  build: {
    outDir: process.env.RFBENCH_WEBUI_OUT_DIR ?? "dist",
    emptyOutDir: true,
  },
  test: {
    // The Playwright specs under e2e/ belong to `npm run test:e2e`, not to Vitest (doc/webui.md#stack).
    include: ["src/**/*.test.ts"],
  },
});