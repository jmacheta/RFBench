<script lang="ts">
  import { formatQuantity, parseQuantity } from "./lib/format";
  import type { SpectrumSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The FFT of one spectrum the server computes from IQ, in the Bandwidth chip; an absent field is the server's default.
  let { session, stream, headed }: { session: DeviceSession; stream: SchemaStream; headed: boolean } = $props();

  const measure = $derived(measureOf(session));
  const fft = $derived(measure.of(stream.id).spectrum ?? {});
  const id = $derived(`${session.deviceId}-${stream.id}-fft`);
  let refusal = $state("");

  /** Sends the stream's spectrum settings with one of them changed. */
  function update(patch: Partial<SpectrumSetting>): void {
    refusal = "";
    void measure.update(stream.id, { spectrum: { ...fft, ...patch } });
  }

  /** Commits the RBW box: a frequency with an optional SI prefix, empty or 0 for automatic. */
  function commitRbw(text: string): void {
    const parsed = text.trim() === "" ? { ok: true as const, value: 0 } : parseQuantity(text, "Hz");
    if (parsed.ok) {
      update({ rbw: parsed.value });
    } else {
      refusal = parsed.reason;
    }
  }
</script>

<div role="group" aria-label="Spectrum from IQ">
  {#if headed}
    <div class="subhead">{stream.label || stream.id}</div>
  {/if}
  <div class="pgrid">
    <div class="lab"><label for="{id}-rbw">RBW</label></div>
    <input
      class="box"
      type="text"
      inputmode="decimal"
      id="{id}-rbw"
      aria-label="Spectrum RBW"
      title="Noise bandwidth of one bin; empty: 4096 points over the sample rate"
      placeholder="Auto"
      value={fft.rbw ? formatQuantity(fft.rbw, "Hz") : ""}
      onchange={(event) => commitRbw(event.currentTarget.value)}
    />
    <span class="unitcol"></span>
    <div class="lab"><label for="{id}-window">Window</label></div>
    <select class="box wide" id="{id}-window" aria-label="Spectrum window" value={fft.window ?? "blackman_harris"} onchange={(event) => update({ window: event.currentTarget.value as SpectrumSetting["window"] })}>
      <option value="rectangle">Rectangle</option>
      <option value="hann">Hann</option>
      <option value="blackman_harris">Blackman-Harris</option>
      <option value="flat_top">Flat top</option>
    </select>
    <div class="lab"><label for="{id}-detector">FFT detector</label></div>
    <select class="box wide" id="{id}-detector" aria-label="Spectrum detector" value={fft.detector ?? "average"} onchange={(event) => update({ detector: event.currentTarget.value as SpectrumSetting["detector"] })}>
      <option value="average">Average</option>
      <option value="peak">Peak</option>
    </select>
  </div>
  {#if refusal !== "" || (measure.error ?? "") !== ""}
    <p role="alert">{refusal || measure.error}</p>
  {/if}
</div>
