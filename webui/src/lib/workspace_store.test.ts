import { describe, expect, it } from "vitest";
import { addTab, emptyWorkspace, makeTile } from "./layout";
import { loadRailCollapsed, loadWorkspace, rail_key, saveRailCollapsed, saveWorkspace, workspace_key } from "./workspace_store";

/** A storage over a map. */
function fake(initial: Record<string, string> = {}) {
  const map = new Map(Object.entries(initial));
  return { map, getItem: (key: string) => map.get(key) ?? null, setItem: (key: string, value: string) => void map.set(key, value) };
}

describe("workspace store", () => {
  it("gives an empty workspace when nothing or nothing usable is stored", () => {
    expect(loadWorkspace(fake()).tabs).toEqual([]);
    expect(loadWorkspace(fake({ [workspace_key]: "{broken" })).tabs).toEqual([]);
    expect(loadWorkspace(fake({ [workspace_key]: JSON.stringify({ version: 99, tabs: [] }) })).tabs).toEqual([]);
  });
  it("saves and loads", () => {
    const storage = fake();
    saveWorkspace(addTab(emptyWorkspace(), makeTile("a", "s", "trace")), storage);
    const ws = loadWorkspace(storage);
    expect(ws.tabs).toHaveLength(1);
    expect(ws.tabs[0].root).toMatchObject({ t: "tile", device: "a" });
  });
  it("keeps the rail's collapsed state on its own key", () => {
    const storage = fake();
    expect(loadRailCollapsed(storage)).toBe(false);
    saveRailCollapsed(true, storage);
    expect(loadRailCollapsed(storage)).toBe(true);
    expect(storage.getItem(workspace_key)).toBeNull();
    saveRailCollapsed(false, storage);
    expect(loadRailCollapsed(storage)).toBe(false);
    expect(loadRailCollapsed(fake({ [rail_key]: "anything" }))).toBe(false);
  });
  it("ignores a storage that refuses the write", () => {
    const refusing = {
      setItem: () => {
        throw new Error("quota");
      },
    };
    expect(() => saveWorkspace(emptyWorkspace(), refusing)).not.toThrow();
  });
});
