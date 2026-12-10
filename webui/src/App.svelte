<script lang="ts">
  import Device from "./Device.svelte";
  import Devices from "./Devices.svelte";
  import { onMount } from "svelte";
  import { errorMessage } from "./lib/format";
  import { ProtocolClient, type HelloResult } from "./lib/protocol";

  // One connection for the life of the page; the screens mount only after `hello` answered (doc/protocol.md).
  const client = new ProtocolClient();
  let hello = $state<HelloResult | null>(null);
  let error = $state<string | null>(null);
  let route = $state(window.location.hash);

  onMount(() => {
    client
      .connect()
      .then((result) => {
        hello = result;
      })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
      });
    const onHashChange = () => {
      route = window.location.hash;
    };
    window.addEventListener("hashchange", onHashChange);
    return () => window.removeEventListener("hashchange", onHashChange);
  });

  // The hash `#/device/<id>` is the whole router (doc/webui.md#screens); the {#key} on the screen makes a hash
  // change from one device to another recreate it, so its watch follows the new id.
  const deviceId = $derived(
    route.startsWith("#/device/") ? decodeURIComponent(route.slice("#/device/".length)) : null,
  );
</script>

<h1>RFBench</h1>
{#if error !== null}
  <p role="alert">Could not connect to the server: {error}</p>
{:else if hello === null}
  <p>Connecting to the server…</p>
{:else if deviceId !== null}
  {#key deviceId}
    <Device {client} {deviceId} clientId={hello.client} />
  {/key}
{:else}
  <Devices {client} />
{/if}