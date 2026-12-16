// The diagnostic: the TV tries each of its encoders and describes itself
// (docs/tv-capabilities.md). Nothing is sent anywhere by itself. The user can
// save the report and attach it to a GitHub issue. This file reads the report
// text; main.js shows it.

const STEPS = {
  identity: "Reading the TV's model and software",
  vulkan: "Reading the graphics driver",
  "check-hdmi-capture": "Checking HDMI capture",
  "check-ui-capture": "Checking TV interface capture",
  "check-jpeg-tiles": "Trying JPEG tiles",
  "check-mjpeg": "Trying MJPEG",
  "check-h264-software": "Trying H.264 on the TV's processor",
  "check-h264-gpu": "Trying H.264 on the TV's graphics chip",
};

export const stepText = (step) => `${STEPS[step] ?? "Collecting information about the TV"}…`;

// The [summary] section's "label: result" lines. The result starts with a
// word or two that say how it went.
export function reportSummary(text) {
  const section = text.split("\n[summary]\n")[1]?.split(/\nstatus: |\n\[/)[0] ?? "";
  return section.split("\n").flatMap((line) => {
    const match = /^(.+?): (works|too slow|failed|unsupported|not checked|unclear)\b(?:: )?(.*)$/.exec(line);
    return match ? [{ label: match[1], state: match[2], detail: match[3] }] : [];
  });
}

export const reportModel = (text) => /"modelName" *: *"([A-Za-z0-9._-]+)"/.exec(text)?.[1] ?? "";

export const reportFileName = (text, date = new Date()) =>
  `tv-report-${reportModel(text) || "tv"}-${date.toISOString().slice(0, 19).replace(/[:T]/g, "-")}.txt`;

// A new issue with the results filled in. The whole report is too long for a
// link, so the user attaches the saved file.
export function reportIssueURL(repository, text, fileName, versions) {
  const model = reportModel(text) || "unknown model";
  const url = new URL(`${repository.replace(/\/$/, "")}/issues/new`);
  url.searchParams.set("title", `TV report: ${model}`);
  url.searchParams.set("body", [
    `**Please attach the file \`${fileName}\`** from your downloads here.`, "",
    `- TV: ${model}`, `- ${versions}`, "",
    "```", ...reportSummary(text).map(({ label, state, detail }) =>
      `${label}: ${state}${detail ? `: ${detail.slice(0, 200)}` : ""}`), "```", "",
    "**Did you watch a stream? Which format, and how did it look and sound?**", "", "",
  ].join("\n"));
  return url.href;
}
