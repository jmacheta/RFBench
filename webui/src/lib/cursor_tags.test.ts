import { expect, it } from "vitest";
import { spreadTags } from "./cursor_tags";

it("keeps the tags of close traces apart and inside the plot", () => {
  expect(spreadTags([100], 300)).toEqual([100]);
  expect(spreadTags([100, 95], 300)).toEqual([112, 95]);
  expect(spreadTags([298, 299], 300)).toEqual([266, 283]);
  expect(spreadTags([-40], 300)).toEqual([0]);
});
