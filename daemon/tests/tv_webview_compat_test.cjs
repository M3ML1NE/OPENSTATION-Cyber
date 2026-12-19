"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

// Yandex Station Max ships Android 9 with System WebView 66.0.3359.158.
// Keep TV-embedded scripts compatible with Chrome 66 (no ES2020+/DOM-modern syntax).
const tvScripts = ["soundcloud.js", "spotify.js"];
const forbidden = [
  ["optional chaining (?.)", /\?\./],
  ["nullish coalescing (??)", /\?\?/],
  ["Element.replaceChildren()", /\.replaceChildren\(/],
  ["Promise.allSettled()", /Promise\.allSettled\(/],
  ["String.replaceAll()", /\.replaceAll\(/],
  ["Object.fromEntries()", /Object\.fromEntries\(/],
  ["Array.at()", /\.at\(/],
  ["globalThis", /\bglobalThis\b/],
  ["logical assignment", /(\?\?=|\|\|=|&&=)/],
];

const webUi = path.join(__dirname, "..", "web_ui");
for (const file of tvScripts) {
  const src = fs.readFileSync(path.join(webUi, file), "utf8");
  for (const [label, re] of forbidden) {
    const match = src.match(re);
    assert.equal(match, null, `${file} uses ${label} which breaks Android 9 WebView 66`);
  }
}
console.log("PASS tv_webview_compat: soundcloud.js and spotify.js are Chrome 66 compatible");
