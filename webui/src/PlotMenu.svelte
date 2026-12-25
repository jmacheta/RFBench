<script lang="ts">
  import Menu from "./Menu.svelte";
  import { axisValues } from "./lib/plot";
  import { measureOfFrame, writableParameter } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { levelsOfChannel, plotMenu, type Hit, type Levels, type MenuItem } from "./lib/menu";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // The context menu of one plot: a right click or the context-menu key opens it at the pointer; the arrows move, Escape
  // and a press outside close it, and the focus returns to the plot.
  let { session, streamId }: { session: DeviceSession; streamId: string } = $props();

  const measure = $derived(measureOf(session));

  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);

  /** What the plot says about the press; the session supplies the rest. */
  export interface Press {
    x: number | null;
    hit: string;
    frame: DecodedFrame | null;
    markable: boolean;
    channel?: string; // the tile's channel, where it shows one S-parameter or IQ channel
    traceNo?: number;
    levels?: (id: string) => Levels | null; // the trace under a marker, where the tile's channel does not say it
    resetZoom?: () => void;
    extra?: MenuItem[];
  }

  async function write(id: string, value: number): Promise<void> {
    try {
      await session.write(id, value);
    } catch (reason) {
      session.commandError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  /** What the marker under the pointer reads: on the tile's channel where the tile has one. */
  function hitOf(press: Press): Hit | null {
    const readout = measureOfFrame(press.frame)?.markers.find((candidate) => candidate.id === press.hit);
    if (press.hit === "" || press.frame === null || readout === undefined) {
      return press.hit === "" ? null : { id: press.hit, x: null, level: null, trace: null };
    }
    const channel = press.frame.channels.find((candidate) => candidate.id === (press.channel ?? readout.channel));
    return {
      id: press.hit,
      x: readout.found ? (readout.x ?? null) : null,
      // the reference level is in dBFS: a calibrated reading stands `levelOffset` above it; a difference is no level
      level: typeof readout.y === "number" && readout.unit !== "dB" ? readout.y - (session.levelOffset ?? 0) : null,
      trace: press.levels?.(press.hit) ?? (channel === undefined ? null : { xs: axisValues(press.frame.header.x), levels: levelsOfChannel(channel) }),
    };
  }

  export async function open(event: MouseEvent, press: Press): Promise<void> {
    const settings = measure.of(streamId);
    const schema = session.schema;
    const next = plotMenu({
      x: press.x,
      hit: hitOf(press),
      markers: press.markable ? settings.markers : null,
      activeId: measure.active(streamId),
      excursion: settings.excursion,
      channel: press.channel,
      traceNo: press.traceNo,
      xUnit: press.frame?.header.x.unit ?? "",
      center: writableParameter(schema, "spectrum.center"),
      start: writableParameter(schema, "spectrum.start"),
      stop: writableParameter(schema, "spectrum.stop"),
      refLevel: writableParameter(schema, "spectrum.ref_level"),
      setMarkers: (list) => void measure.update(streamId, { markers: list }),
      write: (parameter, value) => void write(parameter.id, value),
      resetZoom: press.resetZoom,
      extra: press.extra,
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
