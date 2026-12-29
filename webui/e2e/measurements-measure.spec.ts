/** The rows of measurement_table.ts in the Measure section. */

import { expect, test } from "@playwright/test";
import { OwnServer } from "./helpers";
import { listedMethods, measurementSpec, table } from "./measurement_table";

test("every measurement of the server has a row", async () => {
  const server = new OwnServer(19380);
  await server.start();
  const methods = await listedMethods(server);
  await server.stop();
  expect(Object.keys(table).sort()).toEqual(methods.map((method) => method.id).sort());
});

measurementSpec("measure", 19360);
