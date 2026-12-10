import App from "./App.svelte";
import { mount } from "svelte";

const target = document.getElementById("app");
if (target === null) {
  throw new Error("index.html has no #app element");
}

const app = mount(App, { target });

export default app;