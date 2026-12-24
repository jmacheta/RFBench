<script lang="ts">
  import { channelLabel, iqKind } from "./lib/views";
  import { formatSI, parseQuantity } from "./lib/format";
  import { demod_modes } from "./lib/iq";
  import { measureOf } from "./lib/measure.svelte";
  import type { IqViewSetting } from "./lib/measure";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // The capture of the IQ views in the Traces chip: span, channel filter offset and bandwidth, and the demodulation with
  // its filters. They apply to every computed view of one IQ stream alike; the server says in its frames what is in force.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const sources = $derived((session.schema?.streams ?? []).filter((stream) => iqKind(stream) === "time").map((stream) => stream.source!));
  const views = ["time", "constellation", "demod", "audio"];
  let chosen = $state("");
  const source = $derived(sources.includes(chosen) ? chosen : (sources[0] ?? ""));
  const setting = $derived(measure.of(`${source}.time`).iq_view ?? {});
  const demod = $derived(setting.demod ?? "off");
  const iq = $derived(session.schema?.streams?.find((stream) => stream.id === source));
  const channels = $derived(iq?.channels ?? []);
  let error = $state("");

  // The last frame of either stream, while a tile shows one.
  let frame = $state<DecodedFrame | null>(null);
  $effect(() => {
    frame = null;
    const offs = views.map((view) => session.onFrame(`${source}.${view}`, (next) => (frame = next)));
    return () => offs.forEach((off) => off());
  });

  type Field = { id: "span" | "offset" | "bandwidth" | "low_pass" | "high_pass"; label: string; unit: "s" | "Hz"; title: string };
  const fields: Field[] = [
    { id: "span", label: "Capture span", unit: "s", title: "Time of one capture; empty: 5 ms" },
    { id: "offset", label: "Filter offset", unit: "Hz", title: "Where the channel filter sits, from the centre frequency" },
    { id: "bandwidth", label: "Filter bandwidth", unit: "Hz", title: "Channel filter with decimation; empty or 0: the full rate" },
  ];
  const post: Field[] = [
    { id: "low_pass", label: "Post low-pass", unit: "Hz", title: "Low-pass of the demodulated signal; empty or 0: off" },
    { id: "high_pass", label: "Post high-pass", unit: "Hz", title: "High-pass of the demodulated signal; empty or 0: off" },
  ];

  /** The text of a value with its SI prefix, "" for none. */
  function text(value: unknown, unit: string): string {
    if (typeof value !== "number" || value === 0) {
      return "";
    }
    const parts = formatSI(value, unit, 4);
    return `${parts.mantissa} ${parts.unit}`;
  }

  /** What the server allows at the current sample rate, "" before a frame told it. */
  function limits(id: Field["id"], unit: string): string {
    const info = frame?.header.info ?? {};
    if (id === "offset") {
      const max = text(info["iqv.offset_max"], unit);
      return max === "" ? "" : ` (±${max})`;
    }
    const min = text(info[`iqv.${id}_min`], unit);
    return min === "" ? "" : ` (${min} to ${text(info[`iqv.${id}_max`], unit)})`;
  }

  function commit(id: Field["id"], unit: "s" | "Hz", input: HTMLInputElement): void {
    let value = 0;
    if (input.value.trim() !== "") {
      const parsed = parseQuantity(input.value, unit);
      if (!parsed.ok || (id !== "offset" && parsed.value < 0)) {
        error = parsed.ok ? `${id} is negative` : parsed.reason;
        return;
      }
      value = parsed.value;
    }
    error = "";
    update({ [id]: value });
  }

  function update(patch: IqViewSetting): void {
    const iq_view = { ...setting, ...patch };
    for (const view of views) {
      void measure.update(`${source}.${view}`, { iq_view });
    }
  }
</script>

{#snippet box(field: Field)}
  <div class="lab"><div class="lab"><label for={`${session.deviceId}-iq-${field.id}`}>{field.label}</label></div></div>
  <input
    class="box wide"
    type="text"
    inputmode="decimal"
    id={`${session.deviceId}-iq-${field.id}`}
    aria-label={field.label}
    title={field.title + limits(field.id, field.unit)}
    placeholder={field.id === "offset" ? "0 Hz" : field.id.endsWith("_pass") ? "Off" : text(frame?.header.provenance?.[`iqv.${field.id}`], field.unit) || "Auto"}
    value={text(setting[field.id], field.unit)}
    onchange={(event) => commit(field.id, field.unit, event.currentTarget)}
  />
{/snippet}

{#if source !== ""}
  <div class="sect" data-iq-views>
    <div class="shead"><span class="nm">IQ views</span></div>
    <div class="pgrid">
      {#if sources.length > 1}
        <div class="lab"><label for={`${session.deviceId}-iq-source`}>Stream</label></div>
        <select class="box wide" id={`${session.deviceId}-iq-source`} value={source} onchange={(event) => (chosen = event.currentTarget.value)}>
          {#each sources as id (id)}
            <option value={id}>{id}</option>
          {/each}
        </select>
      {/if}
      {#if channels.length > 1}
        <div class="lab"><label for={`${session.deviceId}-iq-channel`}>Input</label></div>
        <select
          class="box wide"
          id={`${session.deviceId}-iq-channel`}
          value={channels.includes(setting.source ?? "") ? setting.source : channels[0]}
          onchange={(event) => update({ source: event.currentTarget.value })}
        >
          {#each channels as channel (channel)}
            <option value={channel}>{channelLabel(iq, channel)}</option>
          {/each}
        </select>
      {/if}
      {#each fields as field (field.id)}
        {@render box(field)}
      {/each}
      <div class="lab"><label for={`${session.deviceId}-iq-demod`}>Demodulation</label></div>
      <select class="box wide" id={`${session.deviceId}-iq-demod`} value={demod} onchange={(event) => update({ demod: event.currentTarget.value as IqViewSetting["demod"] })}>
        {#each demod_modes as mode (mode.id)}
          <option value={mode.id}>{mode.label}</option>
        {/each}
      </select>
      {#if demod !== "off"}
        {#each post as field (field.id)}
          {@render box(field)}
        {/each}
      {/if}
      {#if demod === "fm"}
        <div class="lab"><label for={`${session.deviceId}-iq-deemphasis`}>De-emphasis</label></div>
        <select class="box wide" id={`${session.deviceId}-iq-deemphasis`} value={String(setting.deemphasis ?? 0)} onchange={(event) => update({ deemphasis: Number(event.currentTarget.value) })}>
          <option value="0">Off</option>
          <option value="0.00005">50 µs</option>
          <option value="0.000075">75 µs</option>
        </select>
      {/if}
    </div>
    {#if error !== ""}
      <p class="error" role="alert">{error}</p>
    {/if}
  </div>
{/if}

<style>
  .shead {
    font-weight: 600;
  }
  .error {
    color: var(--danger);
    margin: var(--gap) 0 0;
  }
</style>
