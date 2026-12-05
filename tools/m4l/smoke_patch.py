#!/usr/bin/env python3
"""Writes a Max patch that smoke-tests xfade~ inside Max itself (Sprint 5 gate evidence).

On open it starts DSP, feeds two test tones into xfade~ (mode Dub), sweeps the position 0 -> 1 over
3 s, stores the status messages and the output peak in a dict and writes them to <result.txt>;
with --quit it then quits Max. WARNING: Max restores open patchers on relaunch, so a --quit
patch left in its session makes Max quit again on every launch; delete the patch after the run. If xfade~ fails to load, the
result file has no status keys.
Usage: smoke_patch.py <patch.maxpat> <result.txt> [--quit]
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from build_devices import Patcher  # noqa: E402

patch_path, result = Path(sys.argv[1]), sys.argv[2]
p = Patcher(400, "xfade~ smoke test")
lb = p.obj("loadbang", [20, 20, 60, 22], 1, 1, ["bang"])
start = p.box("message", [20, 60, 80, 22], text="; dsp start", numinlets=2, numoutlets=1, outlettype=[""])
p.connect(lb, 0, start, 0)
a = p.obj("cycle~ 110", [20, 100, 70, 22], 2, 1, ["signal"])
b = p.obj("cycle~ 440", [120, 100, 70, 22], 2, 1, ["signal"])
xf = p.obj("xfade~", [20, 200, 200, 22], 4, 3, ["signal", "signal", ""])
for i, src in enumerate([a, a, b, b]):
    p.connect(src, 0, xf, i)
setup = p.obj("delay 500", [250, 20, 60, 22], 2, 1, ["bang"])
p.connect(lb, 0, setup, 0)
msgs = p.box("message", [250, 60, 220, 22], text="mode 3, position 0.", numinlets=2, numoutlets=1, outlettype=[""])
p.connect(setup, 0, msgs, 0)
p.connect(msgs, 0, xf, 0)
sweep_at = p.obj("delay 1500", [480, 20, 60, 22], 2, 1, ["bang"])
p.connect(lb, 0, sweep_at, 0)
sweep = p.box("message", [480, 60, 80, 22], text="0., 1. 3000", numinlets=2, numoutlets=1, outlettype=[""])
line = p.obj("line 0.", [480, 100, 60, 22], 3, 2, ["", "bang"])
pos = p.obj("prepend position", [480, 140, 100, 22], 1, 1)
p.connect(sweep_at, 0, sweep, 0)
p.connect(sweep, 0, line, 0)
p.connect(line, 0, pos, 0)
p.connect(pos, 0, xf, 0)
coll = p.obj("dict xfade_smoke", [20, 400, 120, 22], 2, 4, ["dictionary", "", "", ""])
store = p.obj("prepend set", [20, 300, 90, 22], 1, 1)
p.connect(xf, 2, store, 0)
p.connect(store, 0, coll, 0)
# Controls: is DSP running at all (a plain tone's level), and did xfade~ load (its outlet count)?
ctl = p.obj("peakamp~ 250", [700, 260, 80, 22], 2, 1, [""])
p.connect(a, 0, ctl, 0)
ctl_set = p.obj("prepend set dsp_control_peak", [700, 300, 180, 22], 1, 1)
p.connect(ctl, 0, ctl_set, 0)
p.connect(ctl_set, 0, coll, 0)
probe = p.obj("js xfade_probe.js", [900, 260, 100, 22], 1, 1)
p.connect(lb, 0, probe, 0)
probe_set = p.obj("prepend set", [900, 300, 80, 22], 1, 1)
p.connect(probe, 0, probe_set, 0)
p.connect(probe_set, 0, coll, 0)
peak = p.obj("peakamp~ 250", [250, 260, 80, 22], 2, 1, [""])
p.connect(xf, 0, peak, 0)
keep = p.obj("prepend set outpeak", [250, 300, 130, 22], 1, 1)
p.connect(peak, 0, keep, 0)
p.connect(keep, 0, coll, 0)
mid = p.obj("delay 3000", [600, 20, 60, 22], 2, 1, ["bang"])  # mid-sweep snapshot of state
p.connect(lb, 0, mid, 0)
copy = p.box("message", [600, 60, 200, 22], text=f"export {result}.mid.json", numinlets=2, numoutlets=1, outlettype=[""])
p.connect(mid, 0, copy, 0)
p.connect(copy, 0, coll, 0)
done = p.obj("delay 6000", [820, 20, 60, 22], 2, 1, ["bang"])
p.connect(lb, 0, done, 0)
write = p.box("message", [820, 60, 200, 22], text=f"export {result}", numinlets=2, numoutlets=1, outlettype=[""])
p.connect(done, 0, write, 0)
p.connect(write, 0, coll, 0)
quit_max = "--quit" in sys.argv
quit_at = p.obj("delay 7000", [1040, 20, 60, 22], 2, 1, ["bang"])
p.connect(lb, 0, quit_at, 0)
quit_msg = p.box("message", [1040, 60, 100, 22], text="; max quit", numinlets=2, numoutlets=1, outlettype=[""])
if quit_max:
    p.connect(quit_at, 0, quit_msg, 0)
data = p.to_json()
data["patcher"]["openinpresentation"] = 0
patch_path.write_text(json.dumps(data, indent=1))
# The probe instantiates xfade~ by script and reports what Max made of it.
(patch_path.parent / "xfade_probe.js").write_text("""outlets = 1;
function bang() {
    var o = this.patcher.newdefault(10, 600, "xfade~");
    outlet(0, "probe_created", o ? 1 : 0);
    outlet(0, "probe_maxclass", o ? String(o.maxclass) : "none");
    outlet(0, "probe_understands_kill", o && o.understands("kill") ? 1 : 0);
}
""")
print(f"wrote {patch_path}")
