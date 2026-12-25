import App from "./App.svelte";
import { mount } from "svelte";
import { numberFields } from "./number_field";

const target = document.getElementById("app");
if (target === null) {
  throw new Error("index.html has no #app element");
}

numberFields(document);
const app = mount(App, { target });

export default app;