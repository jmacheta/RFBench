<script lang="ts">
  import QuantityField from "./QuantityField.svelte";
  import type { SpectrumSetting } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import type { SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, stream, headed }: { session: DeviceSession; stream: SchemaStream; headed: boolean } = $props();

  const measure = $derived(measureOf(session));
  const fft = $derived(measure.of(stream.id).spectrum ?? {});
  const id = $derived(`${session.deviceId}-${stream.id}-fft`);
  function update(patch: Partial<SpectrumSetting>): void {
    void measure.update(stream.id, { spectrum: { ...fft, ...patch } });
  }
</script>

<div role="group" aria-label="Spectrum from IQ">
  {#if headed}
    <div class="subhead">{stream.label || stream.id}</div>
  {/if}
  <div class="pgrid">
    <div class="lab"><label for="{id}-rbw">RBW</label></div>
    <QuantityField id="{id}-rbw" label="Spectrum RBW" value={fft.rbw || undefined} unit="Hz" emptyUnit="" title="Empty = 4096-point FFT" placeholder="Auto" check={(value) => (value < 0 ? "negative" : "")} onSet={(rbw) => update({ rbw })} onClear={() => update({ rbw: 0 })} />
    <div class="lab"><label for="{id}-window">Window</label></div>
    <select class="box wide" id="{id}-window" aria-label="Spectrum window" value={fft.window ?? "flat_top"} onchange={(event) => update({ window: event.currentTarget.value as SpectrumSetting["window"] })}>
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
  {#if (measure.error ?? "") !== ""}
    <p role="alert">{measure.error}</p>
  {/if}
</div>
