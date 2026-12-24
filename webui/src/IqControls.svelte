<script lang="ts">
  import { iqKind } from "./lib/views";
  import { formatSI, parseQuantity } from "./lib/format";
  import { measureOf } from "./lib/measure.svelte";
  import type { IqViewSetting } from "./lib/measure";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";

  // The capture of the IQ views in the Traces chip: span, channel filter offset and bandwidth. They apply to the views
  // over time and to the constellation of one IQ stream alike; the server says in its frames what is in force.
  let { session }: { session: DeviceSession } = $props();

  const measure = $derived(measureOf(session));
  const sources = $derived((session.schema?.streams ?? []).filter((stream) => iqKind(stream) === "time").map((stream) => stream.source!));
  let chosen = $state("");
  const source = $derived(sources.includes(chosen) ? chosen : (sources[0] ?? ""));
  const setting = $derived(measure.of(`${source}.time`).iq_view ?? {});
  let error = $state("");

  // The last frame of either stream, while a tile shows one.
  let frame = $state<DecodedFrame | null>(null);
  $effect(() => {
    frame = null;
    const offs = [`${source}.time`, `${source}.constellation`].map((id) => session.onFrame(id, (next) => (frame = next)));
    return () => offs.forEach((off) => off());
  });

  const fields: { id: keyof IqViewSetting; label: string; unit: "s" | "Hz"; title: string }[] = [
    { id: "span", label: "Capture span", unit: "s", title: "Time of one capture; empty: 5 ms" },
    { id: "offset", label: "Filter offset", unit: "Hz", title: "Where the channel filter sits, from the centre frequency" },
    { id: "bandwidth", label: "Filter bandwidth", unit: "Hz", title: "Channel filter with decimation; empty or 0: the full rate" },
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
  function limits(id: keyof IqViewSetting, unit: string): string {
    const info = frame?.header.info ?? {};
    if (id === "offset") {
      const max = text(info["iqv.offset_max"], unit);
      return max === "" ? "" : ` (±${max})`;
    }
    const min = text(info[`iqv.${id}_min`], unit);
    return min === "" ? "" : ` (${min} to ${text(info[`iqv.${id}_max`], unit)})`;
  }

  function commit(id: keyof IqViewSetting, unit: "s" | "Hz", input: HTMLInputElement): void {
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
    const iq_view = { ...setting, [id]: value };
    void measure.update(`${source}.time`, { iq_view });
    void measure.update(`${source}.constellation`, { iq_view });
  }
</script>

{#if source !== ""}
  <div class="sect" data-iq-views>
    <div class="shead"><span class="nm">IQ views</span></div>
    <div class="grid">
      {#if sources.length > 1}
        <label for={`${session.deviceId}-iq-source`}>Stream</label>
        <select id={`${session.deviceId}-iq-source`} value={source} onchange={(event) => (chosen = event.currentTarget.value)}>
          {#each sources as id (id)}
            <option value={id}>{id}</option>
          {/each}
        </select>
      {/if}
      {#each fields as field (field.id)}
        <label for={`${session.deviceId}-iq-${field.id}`}>{field.label}</label>
        <input
          type="text"
          inputmode="decimal"
          id={`${session.deviceId}-iq-${field.id}`}
          aria-label={field.label}
          title={field.title + limits(field.id, field.unit)}
          placeholder={field.id === "offset" ? "0 Hz" : text(frame?.header.provenance?.[`iqv.${field.id}`], field.unit) || "Auto"}
          value={text(setting[field.id], field.unit)}
          onchange={(event) => commit(field.id, field.unit, event.currentTarget)}
        />
      {/each}
    </div>
    {#if error !== ""}
      <p class="error" role="alert">{error}</p>
    {/if}
  </div>
{/if}

<style>
  .shead {
    font-weight: 600;
    margin: 0.3rem 0;
  }
  .grid {
    display: grid;
    grid-template-columns: auto minmax(0, 1fr);
    gap: 0.25rem 0.5rem;
    align-items: center;
  }
  input,
  select {
    min-width: 0;
  }
  .error {
    color: var(--error, #c92a2a);
    margin: 0.2rem 0 0;
  }
</style>
