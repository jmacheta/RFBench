<script lang="ts">
  import QuantityField from "./QuantityField.svelte";
  import { formatSI, numberText } from "./lib/format";
  import { distanceOfSeconds, measureOfFrame, secondsOfDistance, time_defaults, type TimeDomainSetting, type TimeGateSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { Tile } from "./lib/layout";
  import { shownChannels, timeBoxRule } from "./lib/vna";

  let { session, stream, channels, timeTile = undefined }: { session: DeviceSession; stream: string; channels: string[]; timeTile?: Tile } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  let open = $state(false);
  let timeGrid = $state<{ lo: number; hi: number; peakTime: number } | null>(null);
  let freqStep = $state(0);
  $effect(() => {
    timeGrid = null;
    freqStep = 0;
    return session.onFrame(stream, (frame) => {
      const axis = frame.header.x;
      const count = axis.count ?? 0;
      freqStep = axis.start !== undefined && axis.stop !== undefined && count >= 2 ? (axis.stop - axis.start) / (count - 1) : 0;
      const td = measureOfFrame(frame)?.time_domain ?? null;
      const lo = td?.time[0];
      const hi = td?.time[td.time.length - 1];
      if (td === null || td.reason !== "" || typeof lo !== "number" || typeof hi !== "number") {
        timeGrid = null;
        return;
      }
      const response = td.channels[frame.channels.findIndex((channel) => channel.id === shownTimeChannel)] ?? td.channels.find((values) => values !== null) ?? [];
      const levels = response.map((value) => (typeof value === "number" ? Math.abs(value) : -1));
      const peak = td.time[levels.indexOf(levels.reduce((a, b) => Math.max(a, b), -1))];
      timeGrid = { lo, hi, peakTime: typeof peak === "number" ? peak : lo };
    });
  });

  const gate_defaults: TimeGateSetting = { on: false, start: 0, stop: 0, shape: "rect", type: "bandpass" };
  const time = $derived(settings.time_domain ?? time_defaults);
  const gate = $derived(time.gate ?? gate_defaults);
  const shownTimeChannel = $derived(
    shownChannels(timeTile === undefined ? {} : { channel: timeTile.settings.channel }, channels, false, true)[0] ?? "",
  );
  const boxRule = $derived(timeBoxRule(timeTile?.settings.time_distance === true, shownTimeChannel));

  const timeState = $derived.by(() => {
    if (time.mode === "off") {
      return "";
    }
    const parts = [time.mode === "bandpass" ? "band-pass" : `low-pass ${time.mode === "lowpass_step" ? "step" : "impulse"}`];
    if (gate.on) {
      parts.push(`gate ${timeText(gate.start)}–${timeText(gate.stop)}`);
    }
    return parts.join(" · ");
  });

  function commitTime(patch: Partial<TimeDomainSetting>): void {
    void measure.update(stream, { time_domain: { ...time, ...patch } });
  }

  function commitGate(patch: Partial<TimeGateSetting>): void {
    commitTime({ gate: { ...gate, ...patch } });
  }

  function timeText(value: number): string {
    if (boxRule.unit === "m") {
      return `${numberText(distanceOfSeconds(value, time.velocity_factor, boxRule.reflection))} m`;
    }
    const parts = formatSI(value, "s");
    return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
  }

  // The boxes take metres while the tile shows a distance; the server takes seconds.
  const boxValue = (value: number | undefined): number | undefined =>
    value === undefined || boxRule.unit === "s" ? value : distanceOfSeconds(value, time.velocity_factor, boxRule.reflection);
  const seconds = (value: number | undefined): number | undefined =>
    value === undefined || boxRule.unit === "s" ? value : secondsOfDistance(value, time.velocity_factor, boxRule.reflection);

  function placeholderText(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    return boxRule.unit === "m" ? `${numberText(boxValue(value)!)} m` : timeText(value);
  }

  /** The server refuses an empty interval, so one is first set around the highest peak. */
  function commitGateOn(checked: boolean): void {
    if (!checked) {
      commitGate({ on: false });
      return;
    }
    if (gate.stop > gate.start) {
      commitGate({ on: true });
      return;
    }
    if (timeGrid !== null && timeGrid.hi > timeGrid.lo) {
      const span = timeGrid.hi - timeGrid.lo;
      commitGate({ on: true, start: Math.max(timeGrid.lo, timeGrid.peakTime - span / 10), stop: Math.min(timeGrid.hi, timeGrid.peakTime + span / 10) });
      return;
    }
    if (freqStep > 0) {
      commitGate({ on: true, start: 0, stop: 1 / (10 * freqStep) });
      return;
    }
    commitGate({ on: true });
  }

  function commitTimeMode(value: string): void {
    commitTime({ mode: value as TimeDomainSetting["mode"] });
  }

  function commitTimeWindow(value: string): void {
    commitTime({ window: value as TimeDomainSetting["window"] });
  }

  function commitGateShape(value: string): void {
    commitGate({ shape: value as TimeGateSetting["shape"] });
  }

  function commitGateType(value: string): void {
    commitGate({ type: value as TimeGateSetting["type"] });
  }
</script>

<div class="sect" data-time-domain>
  <div class="shead">
    <button class="shexpand" aria-expanded={open} onclick={() => (open = !open)}>
      <span class="nm">Time domain</span>
      <span class="st">{timeState || "off"}</span>
    </button>
  </div>
  {#if open}
    <div class="sbody">
      {#key stream}
      <div class="pgrid">
        <div class="lab"><label for={`${session.deviceId}-time-mode`}>Mode</label></div>
        <select
          class="box wide"
          id={`${session.deviceId}-time-mode`}
          aria-label="Time domain mode"
          value={time.mode}
          onchange={(event) => commitTimeMode(event.currentTarget.value)}
        >
          <option value="off">Off</option>
          <option value="lowpass_impulse">Low-pass impulse</option>
          <option value="lowpass_step">Low-pass step</option>
          <option value="bandpass">Band-pass</option>
        </select>
        {#if time.mode !== "off"}
          <div class="lab"><label for={`${session.deviceId}-time-window`}>Window</label></div>
          <select
            class="box wide"
            id={`${session.deviceId}-time-window`}
            aria-label="Time domain window"
            value={time.window}
            onchange={(event) => commitTimeWindow(event.currentTarget.value)}
          >
            <option value="rect">Rect</option>
            <option value="hamming">Hamming</option>
            <option value="hann">Hann</option>
            <option value="kaiser">Kaiser</option>
          </select>
          {#if time.window === "kaiser"}
            <div class="lab"><label for={`${session.deviceId}-time-beta`}>Kaiser β</label></div>
            <QuantityField id={`${session.deviceId}-time-beta`} label="Kaiser beta" value={time.kaiser_beta} unit="" onSet={(kaiser_beta) => commitTime({ kaiser_beta })} />
          {/if}
          <div class="lab"><label for={`${session.deviceId}-time-start`}>Start</label></div>
          <QuantityField id={`${session.deviceId}-time-start`} label="Time domain start" value={boxValue(time.start)} unit={boxRule.unit} plain={boxRule.unit === "m"} emptyUnit="" title="Empty = 0" placeholder={placeholderText(timeGrid?.lo)} onSet={(value) => commitTime({ start: seconds(value) })} onClear={() => commitTime({ start: undefined })} />
          <div class="lab"><label for={`${session.deviceId}-time-stop`}>Stop</label></div>
          <QuantityField id={`${session.deviceId}-time-stop`} label="Time domain stop" value={boxValue(time.stop)} unit={boxRule.unit} plain={boxRule.unit === "m"} emptyUnit="" title="Empty = alias-free range" placeholder={placeholderText(timeGrid?.hi)} onSet={(value) => commitTime({ stop: seconds(value) })} onClear={() => commitTime({ stop: undefined })} />
          <div class="lab"><label for={`${session.deviceId}-time-points`}>Points</label></div>
          <QuantityField id={`${session.deviceId}-time-points`} label="Time domain points" value={time.points} unit="" step="1" title="2–10001" onSet={(value) => commitTime({ points: value })} />
          <div class="lab"><label for={`${session.deviceId}-time-vf`}>Velocity factor</label></div>
          <QuantityField id={`${session.deviceId}-time-vf`} label="Velocity factor" value={time.velocity_factor} unit="" title="0–1" onSet={(value) => commitTime({ velocity_factor: value })} />
          <div class="lab"><label for={`${session.deviceId}-time-dtf`}>DTF threshold</label></div>
          <QuantityField id={`${session.deviceId}-time-dtf`} label="Distance to fault threshold" value={time.dtf_threshold} unit="dB" title="Lowest level listed as a fault, relative to full reflection" onSet={(value) => commitTime({ dtf_threshold: value })} />
          <div class="lab"><label for={`${session.deviceId}-time-gate`}>Gate</label></div>
          <input
            class="box"
            type="checkbox"
            id={`${session.deviceId}-time-gate`}
            aria-label="Time gate"
            checked={gate.on}
            onchange={(event) => commitGateOn(event.currentTarget.checked)}
          />
          <span class="unitcol"></span>
          {#if gate.on}
            <div class="lab"><label for={`${session.deviceId}-gate-start`}>Gate start</label></div>
            <QuantityField id={`${session.deviceId}-gate-start`} label="Time gate start" value={boxValue(gate.start)} unit={boxRule.unit} plain={boxRule.unit === "m"} emptyUnit="" onSet={(value) => commitGate({ start: seconds(value)! })} onClear={() => commitGate({ start: 0 })} />
            <div class="lab"><label for={`${session.deviceId}-gate-stop`}>Gate stop</label></div>
            <QuantityField id={`${session.deviceId}-gate-stop`} label="Time gate stop" value={boxValue(gate.stop)} unit={boxRule.unit} plain={boxRule.unit === "m"} emptyUnit="" onSet={(value) => commitGate({ stop: seconds(value)! })} onClear={() => commitGate({ stop: 0 })} />
            <div class="lab"><label for={`${session.deviceId}-gate-shape`}>Gate shape</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-gate-shape`}
              aria-label="Time gate shape"
              value={gate.shape}
              onchange={(event) => commitGateShape(event.currentTarget.value)}
            >
              <option value="rect">Rect</option>
              <option value="normal">Normal</option>
              <option value="wide">Wide</option>
            </select>
            <div class="lab"><label for={`${session.deviceId}-gate-type`}>Gate type</label></div>
            <select
              class="box wide"
              id={`${session.deviceId}-gate-type`}
              aria-label="Time gate type"
              value={gate.type}
              onchange={(event) => commitGateType(event.currentTarget.value)}
            >
              <option value="bandpass">Band-pass</option>
              <option value="notch">Notch</option>
            </select>
          {/if}
        {/if}
      </div>
      {/key}
    </div>
  {/if}
</div>
