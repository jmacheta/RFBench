import type { Direction, Tile } from "./lib/layout";

/** What the workspace lets a tile do and show; the tree hands it down to every tile. */
export interface TileOps {
  index: number;
  focused: boolean;
  maximized: boolean;
  canClose: boolean;
  devices: { id: string; name: string }[];
  onFocus: () => void;
  onPatch: (patch: Partial<Omit<Tile, "t" | "id">>) => void;
  onSplit: (dir: Direction) => void;
  onMaximize: () => void;
  onClose: () => void;
  onDevices: () => void;
}
