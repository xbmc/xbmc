// commitlint configuration, for editors and tools that read one. The types and scopes come
// from conventionalcommit.json; the rules match .githooks/commit-msg.

import { readFileSync } from "node:fs";

const config = JSON.parse(
  readFileSync(new URL("./conventionalcommit.json", import.meta.url), "utf8")
);

const types = Object.keys(config.types);
const scopes = [
  ...new Set([
    ...Object.keys(config.commonScopes ?? {}),
    ...Object.values(config.types).flatMap((type) => Object.keys(type.scopes ?? {})),
  ]),
];

const describe = (entries) =>
  Object.fromEntries(
    Object.entries(entries).map(([name, { description }]) => [name, { description }])
  );

export default {
  // The default (Angular) header pattern doesn't allow "!" for breaking changes
  parserPreset: {
    parserOpts: {
      headerPattern: /^(\w*)(?:\((.*)\))?!?: (.*)$/,
      breakingHeaderPattern: /^(\w*)(?:\((.*)\))?!: (.*)$/,
      headerCorrespondence: ["type", "scope", "subject"],
    },
  },
  rules: {
    "type-enum": [2, "always", types],
    "type-empty": [2, "never"],
    // A list, not the object form, as editors read the scopes from it. A scope that is in the
    // list as a whole, such as "windowing/wayland", passes although commitlint splits at "/".
    "scope-enum": [2, "always", scopes],
    "subject-empty": [2, "never"],
    "subject-case": [2, "never", ["sentence-case", "start-case", "pascal-case", "upper-case"]],
    "subject-full-stop": [2, "never", "."],
    "header-max-length": [2, "always", 72],
    "body-leading-blank": [2, "always"],
  },
  prompt: {
    questions: {
      type: { enum: describe(config.types) },
      scope: {
        enum: describe({
          ...config.commonScopes,
          ...Object.assign({}, ...Object.values(config.types).map((type) => type.scopes ?? {})),
        }),
      },
    },
  },
};
