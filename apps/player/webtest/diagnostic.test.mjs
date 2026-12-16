import assert from "node:assert/strict";
import test from "node:test";
import { reportFileName, reportIssueURL, reportModel, reportSummary, stepText } from "../web/diagnostic.js";

const report = `woscap-report 1
[identity]
{"modelName":"OLED55C3PUA","returnValue":true}
status: done

[summary]
HDMI capture: not checked: show an HDMI input with a picture, then run the diagnostic again
JPEG tiles 1080p60: works: 58 of 60 pictures per second
H.264 1080p60 (CPU): too slow: 31 of 60 pictures per second
H.264 1080p60 (GPU): unsupported: subgroup size below 16
status: done

[end]
`;

test("reads the results", () => {
  assert.deepEqual(reportSummary(report).map((r) => [r.label, r.state, r.detail]), [
    ["HDMI capture", "not checked", "show an HDMI input with a picture, then run the diagnostic again"],
    ["JPEG tiles 1080p60", "works", "58 of 60 pictures per second"],
    ["H.264 1080p60 (CPU)", "too slow", "31 of 60 pictures per second"],
    ["H.264 1080p60 (GPU)", "unsupported", "subgroup size below 16"],
  ]);
  assert.deepEqual(reportSummary("woscap-report 1\n[identity]\n"), []);
});

test("names the file and the issue after the model", () => {
  assert.equal(reportModel(report), "OLED55C3PUA");
  const name = reportFileName(report, new Date("2026-12-15T10:20:30Z"));
  assert.equal(name, "tv-report-OLED55C3PUA-2026-12-15-10-20-30.txt");
  const url = new URL(reportIssueURL("https://github.com/woscap/woscap", report, name, "Player 1 · TV 1"));
  assert.equal(url.pathname, "/woscap/woscap/issues/new");
  assert.equal(url.searchParams.get("title"), "TV report: OLED55C3PUA");
  assert.match(url.searchParams.get("body"), /JPEG tiles 1080p60: works: 58 of 60/);
  assert.ok(url.searchParams.get("body").includes(name));
});

test("describes unknown steps", () => {
  assert.equal(stepText("check-mjpeg"), "Trying MJPEG…");
  assert.equal(stepText(undefined), "Collecting information about the TV…");
});
