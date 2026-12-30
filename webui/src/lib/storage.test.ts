import { afterEach, describe, expect, it, vi } from "vitest";

/** As a browser with storage blocked: the access itself throws. */
function blocked(): void {
  const refuse = (): never => {
    throw new Error("SecurityError");
  };
  vi.stubGlobal("window", {
    matchMedia: () => ({ matches: false, addEventListener: () => undefined }),
    location: { search: "" },
    get localStorage(): never {
      return refuse();
    },
    get sessionStorage(): never {
      return refuse();
    },
  });
  vi.stubGlobal("document", { documentElement: { dataset: {} } });
}

describe("a browser that blocks storage", () => {
  afterEach(() => vi.unstubAllGlobals());

  it("starts the page, only without what it would keep", async () => {
    blocked();
    const theme = await import("./theme");
    const store = await import("./workspace_store");
    const { loadExportSettings, saveExportSettings, export_defaults } = await import("./export_settings");
    const { loadPanelPrefs, saveMore } = await import("./panel_prefs");
    expect(theme.storedScheme()).toBe("auto");
    expect(() => theme.storeScheme("dark")).not.toThrow();
    expect(() => store.startRun("1")).not.toThrow();
    expect(store.loadWorkspace().tabs).toEqual([]);
    expect(loadExportSettings()).toEqual(export_defaults);
    expect(() => saveExportSettings(export_defaults)).not.toThrow();
    expect(loadPanelPrefs().open).toBe(true);
    expect(() => saveMore("a", true)).not.toThrow();
  });
});
