"""Patch the staged TV runner's capture-lock check.

The staged runner fails at once when the TV capture lock is held. A
restarted stream (for example after a codec change) can arrive while the
previous session's TV-side cleanup still holds it, and a session cut off by
a TV reboot leaves a lock whose owner no longer exists. The patched check
waits up to ten seconds for the lock and clears it when the recorded owner
process is gone.
"""
import sys

LOCK_CHECK = """if ! mkdir "$lock" 2>/dev/null; then
  echo 'The TV capture lock is held."""

PATCHED = """locked=false
for attempt in $(seq 40); do
  if mkdir "$lock" 2>/dev/null; then locked=true; break; fi
  if [ -r "$lock/owner" ] && read -r owner started < "$lock/owner"; then
    current=$(sed 's/^.*) //' "/proc/$owner/stat" 2>/dev/null | awk '{print $20}')
    if [ "$current" != "$started" ]; then
      echo "Clearing a stale capture lock left by process $owner." >&2
      rm -f "$lock/owner" "$lock/stage"
      rmdir "$lock" 2>/dev/null || :
      continue
    fi
  fi
  [ "$attempt" = 1 ] && echo 'Waiting for the previous capture session to stop.' >&2
  sleep 0.25
done
if [ "$locked" != true ]; then
  echo 'The TV capture lock is held."""


def patch_lock(script: str) -> str:
    if script.count(LOCK_CHECK) != 1:
        sys.exit("Unexpected capture lock check in the staged runner.")
    return script.replace(LOCK_CHECK, PATCHED)


DURATION_CHECK = """[[ "$duration" =~ ^[1-9][0-9]{0,2}$ ]]"""


def allow_long_sessions(script: str) -> str:
    """Accept session lengths up to 999,999 s; the staged runner caps them
    at 999 s, which ended desktop streams after the launcher's default."""
    if script.count(DURATION_CHECK) != 1:
        sys.exit("Unexpected duration check in the staged runner.")
    return script.replace(DURATION_CHECK, """[[ "$duration" =~ ^[1-9][0-9]{0,5}$ ]]""")
