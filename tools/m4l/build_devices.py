#!/usr/bin/env python3
"""Builds the two XFADE Max for Live audio effects as .amxd files (Sprint 5).

  XFADE.amxd  on its own "XFADE" track, fed by two buses through Live's mixer (Ableton's documented
              way to give a device extra inputs, as in its fourin_fourout example):
                plugin~ 1 2  the track's input: Audio From = track A (Post FX); A's Audio To = Sends Only
                plugin~ 3 4  extra input: track B's Audio To = XFADE track, then "XFADE 3/4"
              -> xfade~ -> out. Mouse GUI: position slider, curve, mode, Kill, Abort, Adaptive,
              Latent + Depth, Load model, A/B input levels and a status line; latent Path
              (Linear / DJ-informed) and Excursion; and on the right a 264 x 169 latent panel
              (xfade.latent): the live picture of the transition in latent space. Dragging along its
              A -> B path moves the Position parameter (so Live automation keeps working).

Not used (tried, failed in Live): send~/receive~ between devices (no audio arrived) and live.routing
on the device input (the routed audio did not reach plugin~ 3 4).

The devices are generated (not hand-edited) so they stay reproducible and reviewable. An .amxd is
an 'ampf' container around an 'mx@c' bundle (the patcher JSON plus a file list), written in the
same layout Live itself saves. Usage: build_devices.py <out_dir>
"""

import json
import struct
import sys
import time
from pathlib import Path



DEVICE_WIDTH = 984            # 600 px of controls + the 120 px Euclid column + the 264 px latent panel
PANEL_RECT = [720, 0, 264, 169]
STATUS_FIELDS = "state strategy generator bridge gr peak latent model killed ina inb gen_a gen_b predictor lview"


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


def build_main():
    p = Patcher(DEVICE_WIDTH, "XFADE: transition instrument. Bus A via Audio From, bus B to XFADE 3/4. Move Position.")
    # Inputs 1-2: the XFADE track's own input (Audio From: track A). Inputs 3-4: an extra device input
    # that Live lists as a routing target: track B's Audio To -> XFADE track -> "XFADE 3/4".
    plug = p.obj("plugin~ 1 2 3 4", [20, 20, 120, 22], 4, 4, ["signal", "signal", "signal", "signal"])
    xf = p.obj("xfade~", [20, 300, 300, 22], 4, 3, ["signal", "signal", ""])
    out = p.obj("plugout~", [20, 360, 60, 22], 2, 2, ["signal", "signal"])
    for i in range(4):
        p.connect(plug, i, xf, i)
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
                   enum=["Auto", "Rhythm", "Spectral", "Dub", "Off", "Euclid"], unitstyle=10)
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
    route = p.obj(f"route {STATUS_FIELDS}", [20, 420, 660, 22], 1, len(STATUS_FIELDS.split()) + 1)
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
    # Continuation (Sprint 6N): a finished track carries on until the fader is fully on the other deck.
    p.comment("CONTINUE", [1000, 400, 80, 20], [474, 4, 80, 18])
    cont = p.param("live.toggle", [1000, 430, 20, 20], [474, 28, 16, 16], "Continue", "Continue", 2, 1, 1, [""],
                   enum=["off", "on"], unitstyle=10)
    p.comment("On", [1030, 430, 40, 20], [492, 27, 30, 18])
    control(cont, "continue", 1000)
    cmode = p.param("live.tab", [1000, 460, 120, 20], [474, 48, 76, 18], "Continue mode", "Gen", 2, 0, 3,
                    ["", "", "float"], enum=["Neural", "Granular"], unitstyle=10)
    control(cmode, "cmode", 1120)
    grid = p.param("live.toggle", [1000, 490, 20, 20], [530, 28, 16, 16], "Live tempo", "LiveTempo", 2, 0, 1, [""],
                   enum=["off", "on"], unitstyle=10)
    p.comment("Live tempo", [1030, 490, 80, 20], [548, 27, 50, 18])
    memory = p.param("live.tab", [1000, 520, 120, 20], [474, 70, 76, 18], "Continue memory", "Memory", 2, 0, 3,
                     ["", "", "float"], enum=["Keep", "Recycle"], unitstyle=10)
    control(memory, "memory", 1360)
    variation = p.param("live.dial", [1150, 520, 44, 48], [556, 46, 40, 42], "Variation", "Vary", 0, 0.5, 2,
                        ["", "float"], unitstyle=5)
    control(variation, "variation", 1480)
    control(grid, "livegrid", 1240)
    # Live's transport (tempo + position), sent continuously; used only while "Live tempo" is on.
    # [transport] outputs right to left, so resolution (outlet 3) reaches pack's hot inlet last.
    lb = p.obj("loadbang", [1300, 400, 60, 22], 1, 1, ["bang"])
    metro = p.obj("metro 50", [1300, 430, 60, 22], 2, 1, ["bang"])
    tr = p.obj("transport", [1300, 460, 100, 22], 2, 9, ["int", "int", "float", "float", "float", "", "int", "float", ""])
    pk = p.obj("pack 480. 120. 0.", [1300, 490, 110, 22], 3, 1)
    tm = p.obj("prepend transport", [1300, 520, 110, 22], 1, 1)
    p.connect(lb, 0, metro, 0)
    p.connect(metro, 0, tr, 0)
    p.connect(tr, 3, pk, 0)
    p.connect(tr, 4, pk, 1)
    p.connect(tr, 7, pk, 2)
    p.connect(pk, 0, tm, 0)
    p.connect(tm, 0, xf, 0)
    for k, (outlet, label, y) in enumerate([(11, "A", 96), (12, "B", 114), (13, "by", 132)]):
        p.comment(label, [1000, 560 + 30 * k, 30, 20], [474, y, 22, 18])
        s_ = p.obj("prepend set", [1040, 560 + 30 * k, 80, 22], 1, 1)
        c_ = p.comment("–", [1130, 560 + 30 * k, 100, 20], [498, y, 100, 18])
        p.connect(route, outlet, s_, 0)
        p.connect(s_, 0, c_, 0)

    # Input levels: the quickest check that A and B both arrive (and on the right inputs).
    p.comment("In A / B", [700, 540, 60, 20], [6, 114, 52, 18])
    for k, (outlet, x) in enumerate([(9, 60), (10, 108)]):
        n = p.box("flonum", [700 + 70 * k, 570, 60, 22], [x, 114, 46, 18], numinlets=1, numoutlets=2,
                  outlettype=["", "bang"], format=6, numdecimalplaces=1, ignoreclick=1)
        p.connect(route, outlet, n, 0)
    # Dub v2 (bottom row): "Tape" switches the Dub style to tape echo + controlled space (off = the
    # original Dub, the default until it has been heard); the slider sets its Space <-> Time balance.
    tape = p.param("live.toggle", [1000, 760, 20, 20], [6, 153, 14, 14], "Dub Tape", "Tape", 2, 0, 1, [""],
                   enum=["off", "on"], unitstyle=10)
    p.comment("Tape", [1030, 760, 40, 20], [22, 151, 30, 16], fontsize=9.0)
    dub_version = p.obj("+ 1", [1000, 790, 40, 22], 2, 1, ["int"])   # toggle 0/1 -> Dub v1/v2
    p.connect(tape, 0, dub_version, 0)
    control(dub_version, "dubv", 1000)
    p.comment("Time", [1080, 760, 30, 20], [58, 151, 28, 16], fontsize=9.0)
    space = p.param("live.slider", [1120, 760, 120, 20], [88, 153, 112, 14], "Space Time", "SpaceTime", 0, 0.3, 2,
                    ["", "float"], orientation=1, showname=0, shownumber=0)
    control(space, "dubspace", 1120)
    p.comment("Space", [1250, 760, 40, 20], [202, 151, 30, 16], fontsize=9.0)

    # Euclid column (x 604-716): T04's Euclidean grains. Attack/Decay/Release/Body shape each grain
    # (defaults = plain grains); Neural lets XFADE's generated (continuation) material through the grains.
    p.comment("EUCLID", [1400, 760, 80, 20], [604, 4, 100, 18])
    grain = p.obj("pak 1. 0. 0. 0.5", [1400, 900, 160, 22], 4, 1)
    adr = p.obj("prepend grainadr", [1400, 930, 120, 22], 1, 1)
    p.connect(grain, 0, adr, 0)
    p.connect(adr, 0, xf, 0)
    for k, (name, short, label, lo, hi, initial, decimals) in enumerate([
            ("Grain Attack", "Attack", "Attack ms", 1.0, 50.0, 1.0, 0), ("Grain Decay", "Decay", "Decay ms", 0.0, 2000.0, 0.0, 0),
            ("Grain Release", "Release", "Release", 0.0, 0.9, 0.0, 2), ("Grain Body", "Body", "Body", 0.0, 1.0, 0.5, 2)]):
        y = 26 + 20 * k
        box = p.param("live.numbox", [1400 + 70 * k, 800, 50, 16], [604, y, 48, 16], name, short, 0, initial, 2,
                      ["", "float"], mmin=lo, mmax=hi, unitstyle=1)
        p.comment(label, [1400 + 70 * k, 830, 60, 20], [654, y - 1, 60, 16], fontsize=9.0)
        p.connect(box, 0, grain, k)
    neural = p.param("live.dial", [1700, 800, 44, 48], [604, 108, 40, 42], "Grain Neural", "Neural", 0, 0.0, 2,
                     ["", "float"], unitstyle=5)
    control(neural, "grainneural", 1700)
    p.comment("Neural", [1750, 800, 50, 20], [648, 122, 60, 16], fontsize=9.0)

    # Latent path and the POC's excursion (bass/brightness dip mid-transition), in the free row y 114.
    p.comment("Path", [1300, 600, 40, 20], [160, 113, 26, 16], fontsize=9.0)
    trajectory = p.param("live.tab", [1340, 600, 100, 20], [186, 114, 92, 16], "Trajectory", "Path", 2, 0, 3,
                         ["", "", "float"], enum=["Linear", "DJ"], unitstyle=10)
    control(trajectory, "trajectory", 1600)
    excursion = p.param("live.numbox", [1460, 600, 44, 16], [334, 114, 44, 16], "Excursion", "Exc", 0, 0.0, 2,
                        ["", "float"], unitstyle=1)
    control(excursion, "excursion", 1720)
    p.comment("Excursion", [1510, 600, 60, 20], [380, 113, 70, 16], fontsize=9.0)

    # Header row (y 5): newer options, all automatable. Tempo v2 (on) reads tracks more steadily and,
    # with Tempo hint, at their scene tempo; Tempo hint (off) uses Live's tempo as each track's hint,
    # latched as the track starts; Euclid in Auto (off) lets Auto choose Euclid (T04) for large tempo gaps.
    def small_toggle(name, short, default, x_pres, label, label_w, x):
        t = p.param("live.toggle", [x, 700, 20, 20], [x_pres, 7, 14, 14], name, short, 2, default, 1, [""],
                    enum=["off", "on"], unitstyle=10)
        p.comment(label, [x + 30, 700, 80, 20], [x_pres + 16, 5, label_w, 16], fontsize=9.0)
        return t
    tempo_v2 = small_toggle("Tempo v2", "TempoV2", 1, 190, "Tempo v2", 50, 1000)
    tempo_version = p.obj("+ 1", [1000, 730, 40, 22], 2, 1, ["int"])   # toggle 0/1 -> tracker 1/2
    p.connect(tempo_v2, 0, tempo_version, 0)
    control(tempo_version, "tempov", 1000)
    hint = small_toggle("Tempo hint", "Hint", 0, 262, "Tempo hint", 56, 1120)
    control(hint, "tempohint", 1120)
    euclid_auto = small_toggle("Euclid in Auto", "EuclidAuto", 0, 340, "Euclid in Auto", 76, 1240)
    control(euclid_auto, "euclidauto", 1240)

    # The latent panel: xfade.latent draws xfade~'s `lview` picture; a drag on it sends u to Position.
    panel = p.box("xfade.latent", [700, 640, 264, 169], PANEL_RECT, numinlets=1, numoutlets=2,
                  outlettype=["float", ""])
    p.connect(route, STATUS_FIELDS.split().index("lview"), panel, 0)
    p.connect(panel, 0, pos, 0)
    return p


def check_audio_path(patcher):
    """Fails the build if xfade~ is not wired from plugin~ and to plugout~ (a dropped connection
    once shipped a device that processed audio but output silence)."""
    ids = {b["box"]["id"]: (b["box"].get("text") or b["box"]["maxclass"]) for b in patcher.boxes}
    wires = {(ids[l["patchline"]["source"][0]], l["patchline"]["source"][1],
              ids[l["patchline"]["destination"][0]], l["patchline"]["destination"][1]) for l in patcher.lines}
    need = {("plugin~ 1 2 3 4", i, "xfade~", i) for i in range(4)} | {("xfade~", i, "plugout~", i) for i in range(2)}
    missing = need - wires
    if missing:
        raise SystemExit(f"XFADE.amxd audio path incomplete: {sorted(missing)}")


def check_controls(patcher):
    """Fails the build if the beta 2 options don't reach xfade~ (Tempo v2 through '+ 1': 0/1 -> 1/2)."""
    boxes = {b["box"]["id"]: b["box"] for b in patcher.boxes}
    label = {i: (b.get("text") or b.get("varname") or b["maxclass"]) for i, b in boxes.items()}
    wires = {(label[l["patchline"]["source"][0]], l["patchline"]["source"][1],
              label[l["patchline"]["destination"][0]], l["patchline"]["destination"][1]) for l in patcher.lines}
    need = {("Tempo v2", 0, "+ 1", 0), ("+ 1", 0, "prepend tempov", 0), ("prepend tempov", 0, "xfade~", 0),
            ("Tempo hint", 0, "prepend tempohint", 0), ("prepend tempohint", 0, "xfade~", 0),
            ("Euclid in Auto", 0, "prepend euclidauto", 0), ("prepend euclidauto", 0, "xfade~", 0),
            ("Dub Tape", 0, "+ 1", 0), ("+ 1", 0, "prepend dubv", 0), ("prepend dubv", 0, "xfade~", 0),
            ("Space Time", 0, "prepend dubspace", 0), ("prepend dubspace", 0, "xfade~", 0),
            ("Grain Attack", 0, "pak 1. 0. 0. 0.5", 0), ("Grain Decay", 0, "pak 1. 0. 0. 0.5", 1),
            ("Grain Release", 0, "pak 1. 0. 0. 0.5", 2), ("Grain Body", 0, "pak 1. 0. 0. 0.5", 3),
            ("pak 1. 0. 0. 0.5", 0, "prepend grainadr", 0), ("prepend grainadr", 0, "xfade~", 0),
            ("Grain Neural", 0, "prepend grainneural", 0), ("prepend grainneural", 0, "xfade~", 0)}
    missing = need - wires
    if missing:
        raise SystemExit(f"XFADE.amxd beta 2 controls not wired: {sorted(missing)}")


def check_panel(patcher):
    """Fails the build if the latent panel is not wired: xfade~ status -> route lview -> xfade.latent, and
    xfade.latent's drag outlet -> the Position parameter (never straight to xfade~, which would bypass
    Live's automation); Trajectory and Excursion must reach xfade~; the panel must fit the device."""
    boxes = {b["box"]["id"]: b["box"] for b in patcher.boxes}
    label = {i: (b.get("text") or b.get("varname") or b["maxclass"]) for i, b in boxes.items()}
    wires = {(label[l["patchline"]["source"][0]], l["patchline"]["source"][1],
              label[l["patchline"]["destination"][0]], l["patchline"]["destination"][1]) for l in patcher.lines}
    route = f"route {STATUS_FIELDS}"
    need = {("xfade~", 2, route, 0), (route, STATUS_FIELDS.split().index("lview"), "xfade.latent", 0),
            ("xfade.latent", 0, "Position", 0), ("Position", 0, "prepend position", 0),
            ("Trajectory", 0, "prepend trajectory", 0), ("prepend trajectory", 0, "xfade~", 0),
            ("Excursion", 0, "prepend excursion", 0), ("prepend excursion", 0, "xfade~", 0)}
    missing = need - wires
    if missing:
        raise SystemExit(f"XFADE.amxd latent panel wiring incomplete: {sorted(missing)}")
    if any(src == "xfade.latent" and dst == "xfade~" for src, _, dst, _ in wires):
        raise SystemExit("xfade.latent must drive the Position parameter, not xfade~ directly")
    panels = [b for b in boxes.values() if b["maxclass"] == "xfade.latent"]
    if len(panels) != 1 or panels[0].get("presentation_rect") != PANEL_RECT:
        raise SystemExit("XFADE.amxd needs exactly one xfade.latent panel at " + str(PANEL_RECT))
    x, y, w, h = PANEL_RECT
    if x + w > DEVICE_WIDTH or y + h > 169:
        raise SystemExit("the latent panel does not fit the 169 px device")


def main():
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "build-rel/max/devices")
    out.mkdir(parents=True, exist_ok=True)
    device = build_main()
    check_audio_path(device)
    check_panel(device)
    check_controls(device)
    write_amxd(out / "XFADE.amxd", device, "XFADE.amxd")
    print(f"wrote {out / 'XFADE.amxd'}")


if __name__ == "__main__":
    main()
