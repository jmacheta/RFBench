import type { Snippet } from "svelte";
import type { Attachment } from "svelte/attachments";
import type { Direction, Tile } from "./lib/layout";
import type { MenuItem } from "./lib/menu";
import type { SchemaJson } from "./lib/panel";
import type { TilePicture, ViewPicture } from "./lib/picture";

/** What the workspace lets a tile do and show; the tree hands it down to every tile. */
export interface TileOps {
  index: number;
  focused: boolean;
  maximized: boolean;
  canClose: boolean;
  /** The session id of the tile's device in this server run; null when the device is not open. */
  sessionId: string | null;
  /** Why the server closed the tile's device, "" when it did not. */
  closedReason: string;
  devices: { id: string; address: string; name: string }[];
  /** The devices `onFind` found that are not open. */
  found: { address: string; name: string }[];
  onFind: () => void;
  /** Opens a found device and shows it in the tile; a refusal is told there. */
  onShow: (address: string) => void;
  /** Tiles of several devices are on screen, so each says which one it shows. */
  named: boolean;
  onFocus: () => void;
  onPatch: (patch: Partial<Omit<Tile, "t" | "id">>) => void;
  onSplit: (dir: Direction) => void;
  onMaximize: () => void;
  onClose: () => void;
  onDevices: () => void;
  /** A press on the title bar, which may drag the tile. */
  onDrag: (event: PointerEvent) => void;
  /** The menu entries that move the tile; none when it cannot move. */
  moves: () => MenuItem[];
  /** Opens the device the tile names (`device.open`); rejects with the server's error. */
  onOpen: () => Promise<void>;
  /** Tells the workspace what the tile's device offers; true when it laid the tab out anew. */
  onSchema: (schema: SchemaJson) => boolean;
  /** Gives the workspace what the picture of the whole tab takes from the tile; returns the function that takes it back. */
  onPicture: (picture: () => TilePicture | null) => () => void;
}

/** What the workspace lets the places of the tree do. */
export interface PlaceOps {
  /** Takes the element the shown tile of a place goes into. */
  slot: (id: string) => Attachment<HTMLElement>;
  title: (tile: Tile) => string;
  show: (id: string) => void;
  close: (id: string) => void;
  drag: (event: PointerEvent, id: string) => void;
  menu: (event: MouseEvent, id: string) => void;
}

/** What a view adds to its tile's one tool row. */
export interface TileTools {
  /** The view's own controls, drawn in the row. */
  controls?: Snippet;
  /** The rarely used ones: in the row where the tile is wide, else in its "more" menu. */
  extra?: Snippet;
  /** The view's entries of the tile's "more" menu. */
  menu: () => MenuItem[];
  /** What the view draws and reads, for the picture of the tile; null while it has no data. */
  picture: () => ViewPicture | null;
}

/** What a tile offers its view: the export entries for the view's context menu, and room in the tool row. */
export interface TileExports {
  /** Puts the view's tools into the row; returns the function that takes them out again. */
  tools: (tools: TileTools) => () => void;
}
