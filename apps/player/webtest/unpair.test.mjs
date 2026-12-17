// Forgetting the TV must reach the TV before the page closes the session.
import assert from "node:assert/strict";
import test from "node:test";
import { unpair } from "../web/tvlink.js";

function fakeLink() {
  const closed = Promise.withResolvers();
  const link = {
    log: [], session: { closed: closed.promise },
    listen(handler) { this.event = handler; },
    send(message) { this.log.push(message.op); },
    close() { this.log.push("close"); },
  };
  return { link, closed };
}

test("the page closes the session only after the TV has", async () => {
  for (const end of ["resolve", "reject"]) { // Chrome rejects for a lost connection
    const { link, closed } = fakeLink();
    const done = unpair(link, 1000);
    await new Promise((resolve) => setTimeout(resolve, 20));
    assert.deepEqual(link.log, ["unpair"]);
    link.event({ state: "stopped" }); // not an answer
    closed[end](new Error("Connection lost."));
    await done;
    assert.deepEqual(link.log, ["unpair", "close"]);
  }
});

test("a refusal or silence is an error", async () => {
  const refused = fakeLink();
  const done = unpair(refused.link, 1000);
  refused.link.event({ error: "The TV could not save the change." });
  await assert.rejects(done, /could not save/);
  await assert.rejects(unpair(fakeLink().link, 20), /did not answer/);
});
