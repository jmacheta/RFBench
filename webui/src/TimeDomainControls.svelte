<script lang="ts">
  import { formatSI, numberText, parseQuantity } from "./lib/format";
  import { distanceOfSeconds, measureOfFrame, secondsOfDistance, type TimeDomainSetting, type TimeGateSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { Tile } from "./lib/layout";
  import { shownChannels, timeBoxRule } from "./lib/vna";

  let { session, stream, channels, timeTile = undefined }: { session: DeviceSession; stream: string; channels: string[]; timeTile?: Tile } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  let open = $state(false);
  let writeError = $state("");
  // The time grid of the newest transform and the time of its highest peak.
  let timeGrid = $state<{ lo: number; hi: number; peakTime: number } | null>(null);
  let freqStep = $state(0);
  $effect(() =>
    session.onFrame(stream, (frame) => {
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
    }),
  );

  const time_defaults: TimeDomainSetting = {
    mode: "off",
    window: "rect",
    kaiser_beta: 6,
    points: 1001,
    velocity_factor: 1,
    dtf_threshold: -30,
  };
  const gate_defaults: TimeGateSetting = { on: false, start: 0, stop: 0, shape: "rect", type: "bandpass" };
  const time = $derived(settings.time_domain ?? time_defaults);
  const gate = $derived(time.gate ?? gate_defaults);
  // The time boxes take metres while the Time domain tile shows a distance; the server always takes seconds.
  const shownTimeChannel = $derived(
    shownChannels(timeTile === undefined ? {} : { channel: timeTile.settings.channel }, channels, false, true)[0] ?? "",
  );
  const boxRule = $derived(timeBoxRule(timeTile?.settings.time_distance === true, shownTimeChannel));

  /** A time box's text in seconds, undefined for an empty box. */
  function parseTimeBox(input: HTMLInputElement, held: number | undefined): { ok: true; value: number | undefined } | { ok: false; reason: string } {
    if (input.value.trim() === "") {
      return { ok: true, value: undefined };
    }
    if (boxRule.unit === "s") {
      const parsed = parseQuantity(input.value, "s", boxUnit(held) || "s");
      return parsed.ok ? { ok: true, value: parsed.value } : { ok: false, reason: parsed.reason };
    }
    const distance = parseQuantity(input.value, "m");
    return distance.ok ? { ok: true, value: secondsOfDistance(distance.value, time.velocity_factor, boxRule.reflection) } : distance;
  }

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
    writeError = "";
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

  function boxText(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    if (boxRule.unit === "m") {
      return numberText(distanceOfSeconds(value, time.velocity_factor, boxRule.reflection));
    }
    return formatSI(value, "s").mantissa;
  }

  function boxUnit(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    return boxRule.unit === "m" ? "m" : formatSI(value, "s").unit;
  }

  function placeholderText(value: number | undefined): string {
    if (value === undefined) {
      return "";
    }
    const unit = boxUnit(value);
    return unit === "" ? boxText(value) : `${boxText(value)} ${unit}`;
  }

  function commitTimeEdge(input: HTMLInputElement, edge: "start" | "stop"): void {
    const parsed = parseTimeBox(input, time[edge] ?? (edge === "start" ? timeGrid?.lo : timeGrid?.hi));
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    if (parsed.value === undefined) {
      input.value = "";
      commitTime(edge === "start" ? { start: undefined } : { stop: undefined });
      return;
    }
    input.value = boxText(parsed.value);
    commitTime(edge === "start" ? { start: parsed.value } : { stop: parsed.value });
  }

  function commitGateEdge(input: HTMLInputElement, edge: "start" | "stop"): void {
    const parsed = parseTimeBox(input, gate[edge]);
    if (!parsed.ok) {
      writeError = parsed.reason;
      return;
    }
    const value = parsed.value ?? 0;
    input.value = boxText(value);
    commitGate(edge === "start" ? { start: value } : { stop: value });
  }

  /** Switches the gate; an empty interval is first set around the highest peak, as the server refuses it. */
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

  function commitNumber(input: HTMLInputElement, label: string, apply: (value: number) => void): void {
    const parsed = parseQuantity(input.value, "");
    if (!parsed.ok) {
      writeError = `${label} is not a number`;
      return;
    }
    apply(parsed.value);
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
            <input
              class="box"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-time-beta`}
              aria-label="Kaiser beta"
              value={numberText(time.kaiser_beta)}
              onchange={(event) => commitNumber(event.currentTarget, "Kaiser β", (value) => commitTime({ kaiser_beta: value }))}
            />
            <span class="unitcol"></span>
          {/if}
          <div class="lab"><label for={`${session.deviceId}-time-start`}>Start</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-time-start`}
            aria-label="Time domain start"
            title="Empty = 0"
            placeholder={placeholderText(timeGrid?.lo)}
            value={boxText(time.start)}
            onchange={(event) => commitTimeEdge(event.currentTarget, "start")}
          />
          <span class="unitcol">{boxUnit(time.start)}</span>
          <div class="lab"><label for={`${session.deviceId}-time-stop`}>Stop</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-time-stop`}
            aria-label="Time domain stop"
            title="Empty = alias-free range"
            placeholder={placeholderText(timeGrid?.hi)}
            value={boxText(time.stop)}
            onchange={(event) => commitTimeEdge(event.currentTarget, "stop")}
          />
          <span class="unitcol">{boxUnit(time.stop)}</span>
          <div class="lab"><label for={`${session.deviceId}-time-points`}>Points</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            data-step="1"
            id={`${session.deviceId}-time-points`}
            aria-label="Time domain points"
            title="2–10001"
            value={numberText(time.points)}
            onchange={(event) => commitNumber(event.currentTarget, "Points", (value) => commitTime({ points: value }))}
          />
          <span class="unitcol"></span>
          <div class="lab"><label for={`${session.deviceId}-time-vf`}>Velocity factor</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-time-vf`}
            aria-label="Velocity factor"
            title="0–1"
            value={numberText(time.velocity_factor)}
            onchange={(event) => commitNumber(event.currentTarget, "Velocity factor", (value) => commitTime({ velocity_factor: value }))}
          />
          <span class="unitcol"></span>
          <div class="lab"><label for={`${session.deviceId}-time-dtf`}>DTF threshold</label></div>
          <input
            class="box"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-time-dtf`}
            aria-label="Distance to fault threshold"
            title="Lowest level listed as a fault, relative to full reflection"
            value={numberText(time.dtf_threshold)}
            onchange={(event) => commitNumber(event.currentTarget, "DTF threshold", (value) => commitTime({ dtf_threshold: value }))}
          />
          <span class="unitcol">dB</span>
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
            <input
              class="box"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-gate-start`}
              aria-label="Time gate start"
              value={boxText(gate.start)}
              onchange={(event) => commitGateEdge(event.currentTarget, "start")}
            />
            <span class="unitcol">{boxUnit(gate.start)}</span>
            <div class="lab"><label for={`${session.deviceId}-gate-stop`}>Gate stop</label></div>
            <input
              class="box"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-gate-stop`}
              aria-label="Time gate stop"
              value={boxText(gate.stop)}
              onchange={(event) => commitGateEdge(event.currentTarget, "stop")}
            />
            <span class="unitcol">{boxUnit(gate.stop)}</span>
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
      {#if writeError !== ""}
        <p role="alert">{writeError}</p>
      {/if}
    </div>
  {/if}
</div>
