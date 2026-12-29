<script lang="ts">
  import Menu from "./Menu.svelte";
  import { axisValues } from "./lib/plot";
  import { measureOfFrame } from "./lib/measure";
  import { writableParameter } from "./lib/rendered";
  import { measureOf } from "./lib/measure.svelte";
  import { levelsOfChannel, plotMenu, type Hit, type Levels, type MenuItem } from "./lib/menu";
  import type { JsonValue, TableValue } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, streamId }: { session: DeviceSession; streamId: string } = $props();

  const measure = $derived(measureOf(session));

  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);

  export interface Press {
    x: number | null;
    hit: string;
    frame: DecodedFrame | null;
    markable: boolean;
    channel?: string; // where the tile shows one S-parameter or IQ channel
    traceNo?: number;
    levels?: (id: string) => Levels | null; // where the tile's channel does not say it
    resetZoom?: () => void;
    extra?: MenuItem[];
  }

  async function write(id: string, value: JsonValue): Promise<void> {
    try {
      await session.write(id, value);
    } catch (reason) {
      session.commandError = reason instanceof Error ? reason.message : String(reason);
    }
  }

  function hitOf(press: Press): Hit | null {
    const readout = measureOfFrame(press.frame)?.markers.find((candidate) => candidate.id === press.hit);
    if (press.hit === "" || press.frame === null || readout === undefined) {
      return press.hit === "" ? null : { id: press.hit, x: null, level: null, trace: null };
    }
    const channel = press.frame.channels.find((candidate) => candidate.id === (press.channel ?? readout.channel));
    return {
      id: press.hit,
      x: readout.found ? (readout.x ?? null) : null,
      // The reference level is in dBFS: a calibrated reading stands `levelOffset` above it.
      level: typeof readout.y === "number" && readout.unit !== "dB" ? readout.y - (session.levelOffset ?? 0) - (measureOfFrame(press.frame)?.level_offset ?? 0) : null,
      trace: press.levels?.(press.hit) ?? (channel === undefined ? null : { xs: axisValues(press.frame.header.x), levels: levelsOfChannel(channel) }),
    };
  }

  export async function open(event: MouseEvent, press: Press): Promise<void> {
    const settings = measure.of(streamId);
    const schema = session.schema;
    const peaks = writableParameter(schema, "receiver.peaks", session.values);
    const peakTable = peaks === undefined ? null : (session.values[peaks.id] as unknown as TableValue | null | undefined);
    const next = plotMenu({
      x: press.x,
      hit: hitOf(press),
      markers: press.markable ? settings.markers : null,
      activeId: measure.active(streamId),
      excursion: settings.excursion,
      channel: press.channel,
      traceNo: press.traceNo,
      xUnit: press.frame?.header.x.unit ?? "",
      center: writableParameter(schema, "spectrum.center", session.values),
      start: writableParameter(schema, "spectrum.start", session.values),
      stop: writableParameter(schema, "spectrum.stop", session.values),
      refLevel: writableParameter(schema, "spectrum.ref_level", session.values),
      receiver: writableParameter(schema, "receiver.frequency", session.values),
      addPeak: peaks === undefined || peakTable == null ? undefined : (x) => void write(peaks.id, { ...peakTable, rows: [...peakTable.rows, peakTable.columns.map((column) => (column === "frequency" ? x : column === "trace" ? (press.traceNo ?? 1) : null))] } as unknown as JsonValue),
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
