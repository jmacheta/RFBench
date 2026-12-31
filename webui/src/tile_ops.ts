import type { OpenDevice } from "./lib/devices";
import type { Snippet } from "svelte";
import type { Attachment } from "svelte/attachments";
import type { Direction, Tile } from "./lib/layout";
import type { MenuItem } from "./lib/menu";
import type { SchemaJson } from "./lib/panel";
import type { TilePicture, ViewPicture } from "./lib/picture";

export interface TileOps {
  index: number;
  focused: boolean;
  maximized: boolean;
  canClose: boolean;
  /** null when the device is not open */
  sessionId: string | null;
  /** "" when the server did not close it */
  closedReason: string;
  devices: OpenDevice[];
  /** The devices `onFind` found that are not open. */
  found: { address: string; name: string }[];
  onFind: () => void;
  onShow: (address: string) => void;
  /** Tiles of several devices are on screen, so each says which one it shows. */
  named: boolean;
  onFocus: () => void;
  onPatch: (patch: Partial<Omit<Tile, "t" | "id">>) => void;
  onSplit: (dir: Direction) => void;
  onMaximize: () => void;
  onClose: () => void;
  onDevices: () => void;
  /** It may drag the tile. */
  onDrag: (event: PointerEvent) => void;
  /** None when the tile cannot move. */
  moves: () => MenuItem[];
  /** Rejects with the server's error. */
  onOpen: () => Promise<void>;
  /** True when it laid the tab out anew. */
  onSchema: (schema: SchemaJson) => boolean;
  /** Returns the function that takes it back. */
  onPicture: (picture: () => TilePicture | null) => () => void;
  onExport: () => void;
}

export interface PlaceOps {
  slot: (id: string) => Attachment<HTMLElement>;
  title: (tile: Tile) => string;
  show: (id: string) => void;
  close: (id: string) => void;
  drag: (event: PointerEvent, id: string) => void;
  menu: (event: MouseEvent, id: string) => void;
}

export interface TileTools {
  controls?: Snippet;
  /** In the row where the tile is wide, else in its "more" menu. */
  extra?: Snippet;
  menu: () => MenuItem[];
  /** null while the view has no data */
  picture: () => ViewPicture | null;
  /** In place of the frame's table; null while there is nothing. */
  csv?: () => string | null;
}

export interface TileExports {
  /** Returns the function that takes them out again. */
  tools: (tools: TileTools) => () => void;
}
