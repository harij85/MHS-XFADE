#!/usr/bin/env python3
"""Builds the two XFADE Max for Live audio effects as .amxd files (Sprint 5).

  XFADE.amxd       on track A: track A (plugin~ 1 2) + track B (plugin~ 3 4, the device's second
                   audio input, routed with Live's own I/O via live.routing: "B from" track + Pre FX)
                   -> xfade~ -> out. Mouse GUI: position slider, curve, mode, Kill, Abort, Adaptive,
                   Latent + Depth, Load model, and a status line.
  XFADE Send.amxd  on track B: silences the track, so B is heard only through XFADE (which reads B
                   at Pre FX, before this device).

send~/receive~ between devices is not used: devices on different tracks are processed separately and
the signal did not arrive. Live's device I/O routing is the supported path, with delay compensation.

The devices are generated (not hand-edited) so they stay reproducible and reviewable. An .amxd is
an 'ampf' container around an 'mx@c' bundle (the patcher JSON plus a file list), written in the
same layout Live itself saves. Usage: build_devices.py <out_dir>
"""

import json
import struct
import sys
import time
from pathlib import Path



class Patcher:
    def __init__(self, width, title):
        self.boxes, self.lines, self.params = [], [], {}
        self.width, self.title, self.next_id = width, title, 1

    def box(self, maxclass, rect, presentation=None, **attrs):
        oid = f"obj-{self.next_id}"
        self.next_id += 1
        b = {"id": oid, "maxclass": maxclass, "patching_rect": rect, **attrs}
        if presentation:
            b["presentation"] = 1
            b["presentation_rect"] = presentation
        self.boxes.append({"box": b})
        return oid

    def obj(self, text, rect, inlets, outlets, outlettype=None):
        return self.box("newobj", rect, text=text, numinlets=inlets, numoutlets=outlets,
                        outlettype=outlettype if outlettype is not None else [""] * outlets)

    def comment(self, text, rect, presentation=None, **attrs):
        return self.box("comment", rect, presentation, text=text, numinlets=1, numoutlets=0, **attrs)

    def param(self, maxclass, rect, presentation, longname, shortname, ptype, initial, outlets, outlettype,
              mmin=0.0, mmax=1.0, enum=None, unitstyle=1, **attrs):
        value = {"parameter_longname": longname, "parameter_shortname": shortname, "parameter_type": ptype,
                 "parameter_mmin": mmin, "parameter_mmax": mmax, "parameter_initial": [initial],
                 "parameter_initial_enable": 1, "parameter_unitstyle": unitstyle}
        if enum is not None:
            value["parameter_enum"] = enum
            value["parameter_mmax"] = len(enum) - 1
        oid = self.box(maxclass, rect, presentation, varname=longname, parameter_enable=1, numinlets=1,
                       numoutlets=outlets, outlettype=outlettype,
                       saved_attribute_attributes={"valueof": value}, **attrs)
        self.params[oid] = [longname, shortname, 0]
        return oid

    def connect(self, src, src_outlet, dst, dst_inlet):
        self.lines.append({"patchline": {"source": [src, src_outlet], "destination": [dst, dst_inlet]}})

    def to_json(self):
        return {"patcher": {
            "fileversion": 1,
            "appversion": {"major": 9, "minor": 0, "revision": 0, "architecture": "x64", "modernui": 1},
            "classnamespace": "box",
            "rect": [100.0, 100.0, 1100.0, 700.0],
            "openrect": [0.0, 0.0, float(self.width), 169.0],
            "openinpresentation": 1,
            "default_fontsize": 10.0, "default_fontname": "Arial Bold",
            "gridsize": [8.0, 8.0],
            "devicewidth": float(self.width),
            "description": self.title,
            "boxes": self.boxes,
            "lines": self.lines,
            "parameters": dict(self.params, parameterbanks={}),
            # The full project block Live writes: Max's loader dereferences every one of these
            # (a missing "searchpath" crashes Live 12.4 / Max 9.1 while loading the device).
            "project": {"version": 1, "creationdate": 3691650497, "modificationdate": 3691650497,
                        "viewrect": [0.0, 0.0, 300.0, 500.0], "autoorganize": 1, "hideprojectwindow": 1,
                        "showdependencies": 1, "autolocalize": 0,
                        "contents": {"patchers": {}, "media": {}}, "layout": {}, "searchpath": {},
                        "detailsvisible": 0, "amxdtype": 1633771873, "readonly": 0, "devpathtype": 0,
                        "devpath": ".", "sortmode": 0, "viewmode": 0, "includepackages": 0},
            "autosave": 0,
        }}


def _field(tag, data):
    return tag + struct.pack(">I", len(data) + 8) + data


def write_amxd(path, patcher, name):
    """Writes the container Live itself writes: 'ampf' header, 'meta', then 'ptch' holding an
    'mx@c' bundle (the patcher JSON) and its 'dlst' file list."""
    payload = json.dumps(patcher.to_json(), indent=1).encode("utf-8") + b"\x00"
    fname = name.encode("utf-8") + b"\x00"
    fname += b"\x00" * (-len(fname) % 4)
    entry = (_field(b"type", b"JSON") + _field(b"fnam", fname) + _field(b"sz32", struct.pack(">I", len(payload)))
             + _field(b"of32", struct.pack(">I", 16)) + _field(b"vers", struct.pack(">I", 0))
             + _field(b"flag", struct.pack(">I", 0x11))
             + _field(b"mdat", struct.pack(">I", int(time.time() + 2082844800) & 0xFFFFFFFF)))
    dlst = _field(b"dlst", _field(b"dire", entry))
    bundle = b"mx@c" + struct.pack(">III", 16, 0, 16 + len(payload)) + payload + dlst
    with open(path, "wb") as f:
        f.write(b"ampf" + struct.pack("<I", 4) + b"aaaa")     # audio effect
        f.write(b"meta" + struct.pack("<I", 4) + struct.pack("<I", 7))
        f.write(b"ptch" + struct.pack("<I", len(bundle)) + bundle)


def build_send():
    p = Patcher(150, "XFADE Send: put on track B. Silences the track; XFADE takes B from its Pre FX.")
    p.obj("plugin~", [20, 20, 60, 22], 2, 2, ["signal", "signal"])
    p.obj("plugout~", [20, 140, 60, 22], 2, 2, ["signal", "signal"])  # nothing connected: silence
    p.comment("XFADE Send", [300, 20, 100, 20], [8, 8, 130, 20], fontsize=14.0)
    p.comment("Track B is heard through XFADE.\nOn XFADE choose: B from\n<this track>, Pre FX.", [300, 50, 160, 60],
              [8, 34, 140, 60])
    return p


def build_main():
    p = Patcher(470, "XFADE: put on track A, XFADE Send on track B. Move Position to transition.")
    # Inputs 1-2: this track (A). Inputs 3-4: the device's second audio input (B), routed below.
    plug = p.obj("plugin~ 1 2 3 4", [20, 20, 120, 22], 4, 4, ["signal", "signal", "signal", "signal"])
    xf = p.obj("xfade~", [20, 300, 300, 22], 4, 3, ["signal", "signal", ""])
    out = p.obj("plugout~", [20, 360, 60, 22], 2, 2, ["signal", "signal"])
    for i in range(4):
        p.connect(plug, i, xf, i)

    # "B from": Live's own routing for the device's audio input (track + Pre FX / Post FX / Post Mixer).
    routing = p.obj("live.routing", [1000, 60, 90, 22], 1, 5, ["", "", "", "", ""])
    port = p.obj("loadmess port audio_inputs", [1000, 20, 170, 22], 1, 1)
    p.connect(port, 0, routing, 0)
    def menu(current_outlet, list_outlet, message, x, presentation):
        um = p.box("umenu", [x, 160, 120, 22], presentation, numinlets=1, numoutlets=3,
                   outlettype=["int", "", ""], items=[], parameter_enable=0)
        clear = p.obj("t l clear", [x, 100, 70, 22], 1, 2, ["", ""])
        it = p.obj("iter", [x, 125, 40, 22], 1, 1)
        app = p.obj("prepend append", [x + 50, 125, 100, 22], 1, 1)
        cur = p.obj("prepend setsymbol", [x + 160, 125, 110, 22], 1, 1)
        msg = p.box("message", [x, 195, 70, 22], text=f"{message} $1", numinlets=2, numoutlets=1, outlettype=[""])
        p.connect(routing, list_outlet, clear, 0)
        p.connect(clear, 1, um, 0)
        p.connect(clear, 0, it, 0)
        p.connect(it, 0, app, 0)
        p.connect(app, 0, um, 0)
        p.connect(routing, current_outlet, cur, 0)
        p.connect(cur, 0, um, 0)
        p.connect(um, 0, msg, 0)
        p.connect(msg, 0, routing, 0)
    p.comment("B from", [1000, 230, 50, 20], [6, 114, 44, 18])
    menu(0, 2, "type", 1000, [48, 114, 100, 18])
    menu(1, 3, "channel", 1300, [150, 114, 76, 18])
    p.connect(xf, 0, out, 0)
    p.connect(xf, 1, out, 1)

    def control(oid, prefix, x):
        msg = p.obj(f"prepend {prefix}", [x, 250, 100, 22], 1, 1)
        p.connect(oid, 0, msg, 0)
        p.connect(msg, 0, xf, 0)

    def button(label, message, presentation, x):
        b = p.param("live.text", [x, 160, 60, 20], presentation, label, label, 2, 0, 2, ["", ""],
                    enum=["off", "on"], unitstyle=10, text=label, texton=label, mode=0)
        sel = p.obj("sel 1", [x, 200, 40, 22], 2, 2, ["bang", ""])
        m = p.box("message", [x, 230, 50, 22], text=message, numinlets=2, numoutlets=1, outlettype=[""])
        p.connect(b, 0, sel, 0)
        p.connect(sel, 0, m, 0)
        p.connect(m, 0, xf, 0)

    p.comment("XFADE", [400, 20, 60, 20], [6, 4, 60, 20], fontsize=14.0)
    pos = p.param("live.slider", [400, 60, 300, 30], [6, 26, 456, 30], "Position", "Pos", 0, 0.0, 2, ["", "float"],
                  orientation=1, showname=0)
    control(pos, "position", 20)
    curve = p.param("live.tab", [400, 100, 160, 20], [6, 62, 180, 18], "Curve", "Curve", 2, 1, 3, ["", "", "float"],
                    enum=["Linear", "Equal", "Dipped", "Cut"], unitstyle=10)
    control(curve, "curve", 130)
    mode = p.param("live.tab", [580, 100, 260, 20], [192, 62, 270, 18], "Mode", "Mode", 2, 0, 3, ["", "", "float"],
                   enum=["Auto", "Rhythm", "Spectral", "Dub", "Off"], unitstyle=10)
    control(mode, "mode", 240)
    button("Kill", "kill", [6, 86, 56, 22], 400)
    button("Abort", "abort", [68, 86, 56, 22], 470)
    adaptive = p.param("live.toggle", [540, 160, 20, 20], [134, 89, 16, 16], "Adaptive", "Adapt", 2, 0, 1, [""],
                       enum=["off", "on"], unitstyle=10)
    p.comment("Adaptive", [570, 160, 60, 20], [152, 88, 60, 18])
    control(adaptive, "adaptive", 350)
    latent = p.param("live.toggle", [640, 160, 20, 20], [218, 89, 16, 16], "Latent", "Latent", 2, 0, 1, [""],
                     enum=["off", "on"], unitstyle=10)
    p.comment("Latent", [670, 160, 50, 20], [236, 88, 50, 18])
    control(latent, "latent", 460)
    depth = p.param("live.dial", [730, 150, 44, 48], [282, 82, 44, 48], "Depth", "Depth", 0, 0.5, 2, ["", "float"],
                    unitstyle=5)
    control(depth, "depth", 570)

    load = p.box("textbutton", [800, 160, 90, 20], [334, 86, 128, 22], text="Load model…", numinlets=1,
                 numoutlets=3, outlettype=["", "", "int"], mode=0)
    dialog = p.obj("opendialog fold", [800, 200, 100, 22], 1, 2, ["", "bang"])
    model = p.obj("prepend model", [800, 230, 100, 22], 1, 1)
    p.connect(load, 0, dialog, 0)
    p.connect(dialog, 0, model, 0)
    p.connect(model, 0, xf, 0)

    # Status: xfade~'s right outlet -> one display per field.
    route = p.obj("route state strategy generator bridge gr peak latent model killed ina inb", [20, 420, 520, 22], 1, 12)
    p.connect(xf, 2, route, 0)
    fields = [("state", [6, 136, 90, 18]), ("strategy", [100, 136, 60, 18]), ("generator", [164, 136, 64, 18])]
    for i, (name, rect) in enumerate(fields):
        s = p.obj("prepend set", [20 + 110 * i, 460, 90, 22], 1, 1)
        c = p.comment("–", [20 + 110 * i, 500, 90, 20], rect)
        p.connect(route, i, s, 0)
        p.connect(s, 0, c, 0)
    numbers = [(3, "Bridge", 232), (4, "GR dB", 300), (5, "Peak", 362), (6, "Latent", 414)]
    for outlet, label, x in numbers:
        p.comment(label, [20 + 70 * outlet, 540, 60, 20], [x, 152, 50, 16], fontsize=9.0)
        n = p.box("flonum", [20 + 70 * outlet, 570, 60, 22], [x, 136, 48, 18], numinlets=1, numoutlets=2,
                  outlettype=["", "bang"], format=6, numdecimalplaces=2, ignoreclick=1)
        p.connect(route, outlet, n, 0)
    # Input levels: the quickest check that A and B both arrive (and on the right inputs).
    p.comment("In A / B", [700, 540, 60, 20], [232, 114, 52, 18])
    for k, (outlet, x) in enumerate([(9, 286), (10, 334)]):
        n = p.box("flonum", [700 + 70 * k, 570, 60, 22], [x, 114, 46, 18], numinlets=1, numoutlets=2,
                  outlettype=["", "bang"], format=6, numdecimalplaces=1, ignoreclick=1)
        p.connect(route, outlet, n, 0)
    p.comment("B from: track B, Pre FX", [20, 620, 200, 20], [6, 152, 200, 16], fontsize=9.0)
    return p


def main():
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "build-rel/max/devices")
    out.mkdir(parents=True, exist_ok=True)
    write_amxd(out / "XFADE.amxd", build_main(), "XFADE.amxd")
    write_amxd(out / "XFADE Send.amxd", build_send(), "XFADE Send.amxd")
    print(f"wrote {out / 'XFADE.amxd'} and {out / 'XFADE Send.amxd'}")


if __name__ == "__main__":
    main()
