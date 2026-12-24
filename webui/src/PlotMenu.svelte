<script lang="ts">
  import { getContext } from "svelte";
  import Menu from "./Menu.svelte";
  import { measureOfFrame, writableParameter } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { plotMenu, type MenuContext, type MenuItem } from "./lib/menu";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";

  // The context menu of one plot: a right click or the context-menu key opens it at the pointer; the arrows move, Escape
  // and a press outside close it, and the focus returns to the plot.
  let { session, streamId }: { session: DeviceSession; streamId: string } = $props();

  const exports = getContext<TileExports | undefined>("exports");
  const measure = $derived(measureOf(session));

  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);

  /** What the plot says about the press; the session supplies the rest. */
  export interface Press {
    x: number | null;
    hit: string;
    frame: DecodedFrame | null;
    markable: boolean;
    channel?: string;
    traceNo?: number;
    autoscale?: MenuContext["autoscale"];
    resetZoom?: () => void;
    axes?: MenuItem[];
  }

  async function write(id: string, value: number): Promise<void> {
    try {
      await session.write(id, value);
    } catch (reason) {
      session.takeError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  export async function open(event: MouseEvent, press: Press): Promise<void> {
    const markers = measure.of(streamId).markers;
    const activeId = measure.active(streamId);
    const active = measureOfFrame(press.frame)?.markers.find((readout) => readout.id === activeId);
    const schema = session.schema;
    const next = plotMenu({
      x: press.x,
      hit: press.hit,
      markers: press.markable ? markers : null,
      activeId,
      activeX: active?.x ?? null,
      channel: press.channel,
      traceNo: press.traceNo,
      xUnit: press.frame?.header.x.unit ?? "",
      center: writableParameter(schema, "spectrum.center"),
      start: writableParameter(schema, "spectrum.start"),
      stop: writableParameter(schema, "spectrum.stop"),
      hasControl: session.hasControl,
      setMarkers: (list) => void measure.update(streamId, { markers: list }),
      write: (parameter, value) => void write(parameter.id, value),
      autoscale: press.autoscale,
      resetZoom: press.resetZoom,
      axes: press.axes,
      exports: exports?.items(),
    });
    if (next.length === 0) {
      return;
    }
    event.preventDefault();
    const opener = event.target instanceof Element ? event.target.closest<HTMLElement>("[tabindex]") : null;
    await menu?.show({ x: event.clientX, y: event.clientY }, next, opener);
  }
</script>

<Menu bind:this={menu} label="Plot actions" />
