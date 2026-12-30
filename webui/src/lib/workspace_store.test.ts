import { describe, expect, it, vi } from "vitest";
import { addTab, emptyWorkspace, makeTile } from "./layout";
import { loadWorkspace, measure_prefix, plan_prefix, saveWorkspace, saveWorkspaceSoon, startRun, workspace_key } from "./workspace_store";

/** Its keys are its own properties, as the browser's. */
function fake(initial: Record<string, string> = {}): Storage {
  const storage = Object.create({
    getItem(key: string) {
      return (this as Record<string, string>)[key] ?? null;
    },
    setItem(key: string, value: string) {
      (this as Record<string, string>)[key] = value;
    },
    removeItem(key: string) {
      delete (this as Record<string, string>)[key];
    },
  }) as Storage;
  return Object.assign(storage, initial);
}

const oneTab = { ...addTab(emptyWorkspace(), makeTile("a", "s", "trace")), defaults: { vna: makeTile("b", "s", "smith") } };

describe("workspace store", () => {
  it("gives an empty workspace when nothing usable is stored", () => {
    expect(loadWorkspace(fake(), fake()).tabs).toEqual([]);
    expect(loadWorkspace(fake({ [workspace_key]: "{broken" }), fake()).tabs).toEqual([]);
    expect(loadWorkspace(fake({ [workspace_key]: JSON.stringify({ version: 99, tabs: [] }) }), fake()).tabs).toEqual([]);
  });
  it("keeps the tabs for the browser tab and the default layouts for good", () => {
    const [session, local] = [fake(), fake()];
    saveWorkspace(oneTab, session, local);
    expect(loadWorkspace(session, local).tabs[0].root).toMatchObject({ t: "tile", device: "a" });
    const later = loadWorkspace(fake(), local);
    expect(later.tabs).toEqual([]);
    expect(Object.keys(later.defaults)).toEqual(["vna"]);
  });
  it("drops the tabs and markers of an earlier server run", () => {
    const session = fake({ other: "kept" });
    startRun("1", session);
    saveWorkspace(oneTab, session, fake());
    session.setItem(`${measure_prefix}a`, "{}");
    session.setItem(`${plan_prefix}a`, "{}");
    startRun("1", session);
    expect(loadWorkspace(session, fake()).tabs).toHaveLength(1);
    startRun("2", session);
    expect(loadWorkspace(session, fake()).tabs).toEqual([]);
    expect(session.getItem(`${measure_prefix}a`)).toBeNull();
    expect(session.getItem(`${plan_prefix}a`)).toBeNull();
    expect(session.getItem("other")).toBe("kept");
  });
  it("ignores a storage that refuses the write", () => {
    const refusing = {
      setItem: () => {
        throw new Error("quota");
      },
    };
    expect(() => saveWorkspace(emptyWorkspace(), refusing, refusing)).not.toThrow();
  });
});

describe("saveWorkspaceSoon", () => {
  it("stores the newest once, and before anyone loads", () => {
    vi.useFakeTimers();
    const session = fake();
    vi.stubGlobal("window", { sessionStorage: session, localStorage: fake() });
    saveWorkspaceSoon(emptyWorkspace());
    saveWorkspaceSoon(addTab(emptyWorkspace(), makeTile("sim:vna", "s", "trace")));
    expect(session.getItem(workspace_key)).toBeNull();
    expect(loadWorkspace().tabs).toHaveLength(1);
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });
});
