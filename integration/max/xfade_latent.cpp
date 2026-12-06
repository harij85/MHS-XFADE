// xfade.latent — the XFADE latent visualiser: a Max UI object (jbox, no audio) for the device's
// right-hand 264 x 169 px panel. It draws what XFADE's analysis worker measures (via xfade~'s `lview`
// message, ~31 per second) in the latent-space-fader POC's visual language:
//   grid, each deck's recent path (A grey .57, B grey .32), the A -> B trajectory (teal), the target
//   trail (teal, alpha .1 -> .7, 180 points), A = white circle, B = grey square, target = teal "+",
//   output = white diamond (measured, not estimated), the fader handle on the path; distance bars
//   (|out - A|, |out - B|, tracking error); a morph strip (u, d*w(u), excursion); and the continuation
//   fragment strip (each deck's 48 s RAM ring: held slices, generated slices, the last choice).
//
// A thin shell around xfade::host::LatentView (all state and geometry live there and are unit-tested).
//
//   inlet    lview <atoms...> or a plain list of the same atoms (from [route lview]);
//            reset — the same as a double-click (snap the view)
//   outlet 1 float u: the fader position from a drag along the path (or on the morph strip). It goes to
//            the existing Position live.slider, so Live automation and undo keep working.
//   outlet 2 list u weight error distA distB, on every frame (for mapping in Max)
//
// Threads: messages may arrive on the scheduler thread (Overdrive) or the main thread. The message
// handler only decodes into a fixed frame and sets a qelem; the qelem (main thread) updates the view
// state and calls jbox_redraw; paint runs on the main thread. Nothing here touches audio.

#include "ext.h"
#include "ext_obex.h"
#include "jgraphics.h"
#include "jpatcher_api.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>

#include "latent_view.hpp"

namespace {

using xfade::host::LatentView;
using Basis = xfade::analysis::LatentTelemetry::Basis;

t_class* latent_class = nullptr;

struct t_latent {
    t_jbox box;
    void* u_out;
    void* info_out;
    t_qelem* qelem;
    LatentView* view;
    // Hand-over from the message thread to the qelem (main thread): the newest frame wins.
    std::mutex* lock;   // held only for a struct copy, never across drawing or Max calls
    LatentView::Frame* incoming;
    bool fresh;
    bool dragging;
    bool drag_morph;
};

// --- colours: the POC palette ---------------------------------------------------------------
t_jrgba grey(double w, double a = 1.0) { return t_jrgba{w, w, w, a}; }
t_jrgba teal(double a = 1.0) { return t_jrgba{0.47, 0.81, 0.75, a}; }

void set(t_jgraphics* g, const t_jrgba& c) { jgraphics_set_source_jrgba(g, const_cast<t_jrgba*>(&c)); }

void line(t_jgraphics* g, double x1, double y1, double x2, double y2, const t_jrgba& c, double width) {
    set(g, c);
    jgraphics_set_line_width(g, width);
    jgraphics_move_to(g, x1, y1);
    jgraphics_line_to(g, x2, y2);
    jgraphics_stroke(g);
}

void text(t_jgraphics* g, const char* s, double x, double y, double size, const t_jrgba& c) {
    set(g, c);
    jgraphics_select_font_face(g, "Arial", JGRAPHICS_FONT_SLANT_NORMAL, JGRAPHICS_FONT_WEIGHT_NORMAL);
    jgraphics_set_font_size(g, size);
    jgraphics_move_to(g, x, y);
    jgraphics_show_text(g, s);
}

void paint(t_latent* x, t_object* patcherview) {
    t_jgraphics* g = reinterpret_cast<t_jgraphics*>(patcherview_get_jgraphics(patcherview));
    t_rect rect;
    jbox_get_rect_for_view(reinterpret_cast<t_object*>(x), patcherview, &rect);
    // The layout is designed for 264 x 169; other sizes scale.
    jgraphics_scale(g, rect.width / 264.0, rect.height / 169.0);

    set(g, grey(0.055));
    jgraphics_rectangle(g, 0, 0, 264, 169);
    jgraphics_fill(g);

    const LatentView& v = *x->view;
    const LatentView::Frame& f = v.frame();
    const auto& P = LatentView::kPlot;

    // Header.
    char buf[96];
    text(g, "LATENT", 4, 11, 9.0, grey(0.95));
    if (v.path_valid()) {
        std::snprintf(buf, sizeof buf, "PC1 %.0f%%  PC2 %.0f%%", 100.0 * f.explained[0], 100.0 * f.explained[1]);
        text(g, buf, 46, 11, 8.5, grey(0.6));
    }
    const char* basis = f.basis == Basis::Model ? "model" : f.basis == Basis::View ? "view map" : "";
    text(g, basis, 222, 11, 8.5, f.basis == Basis::Model ? teal() : grey(0.6));

    // Plot background and grid (4 x 4, as the POC).
    set(g, grey(0.075));
    jgraphics_rectangle(g, P.x, P.y, P.w, P.h);
    jgraphics_fill(g);
    for (int i = 1; i < 4; ++i) {
        line(g, P.x + P.w * i / 4.0, P.y, P.x + P.w * i / 4.0, P.y + P.h, grey(0.14), 0.5);
        line(g, P.x, P.y + P.h * i / 4.0, P.x + P.w, P.y + P.h * i / 4.0, grey(0.14), 0.5);
    }

    if (!v.path_valid()) {
        text(g, "Latent: no model yet.", P.x + 8, P.y + P.h / 2 - 4, 8.5, grey(0.4));
        text(g, "Load model..., or play both decks", P.x + 8, P.y + P.h / 2 + 8, 8.5, grey(0.4));
    } else {
        // Each deck's recent path (where the music has been).
        for (int d = 0; d < 2; ++d) {
            const std::size_t n = v.deck_trail_count(d);
            if (n < 2) continue;
            set(g, grey(d == 0 ? 0.57 : 0.32));
            jgraphics_set_line_width(g, 0.5);
            const auto p0 = v.deck_trail(d, 0);
            const auto s0 = v.to_panel(p0[0], p0[1]);
            jgraphics_move_to(g, s0[0], s0[1]);
            for (std::size_t i = 1; i < n; ++i) {
                const auto p = v.deck_trail(d, i);
                const auto s = v.to_panel(p[0], p[1]);
                jgraphics_line_to(g, s[0], s[1]);
            }
            jgraphics_stroke(g);
        }
        // The trajectory (A -> B as the transition will take it).
        set(g, teal());
        jgraphics_set_line_width(g, 1.4);
        for (std::size_t i = 0; i < LatentView::kPath; ++i) {
            const auto s = v.to_panel(f.path[i][0], f.path[i][1]);
            if (i == 0) jgraphics_move_to(g, s[0], s[1]);
            else jgraphics_line_to(g, s[0], s[1]);
        }
        jgraphics_stroke(g);
        // The target trail, fading in.
        const std::size_t n = v.trail_count();
        for (std::size_t i = 1; i < n; ++i) {
            const auto p = v.trail(i - 1), q = v.trail(i);
            const auto a = v.to_panel(p[0], p[1]), b = v.to_panel(q[0], q[1]);
            line(g, a[0], a[1], b[0], b[1], teal(0.1 + 0.6 * static_cast<double>(i) / static_cast<double>(n)), 1.2);
        }
        const bool heard_out = f.flags & xfade::analysis::LatentTelemetry::kHeardOut;
        const auto pa = v.to_panel(f.a[0], f.a[1]), pb = v.to_panel(f.b[0], f.b[1]);
        const auto pt = v.to_panel(f.target[0], f.target[1]), po = v.to_panel(f.out[0], f.out[1]);
        // Distance indicators: thin lines from the output to each deck.
        if (heard_out) {
            line(g, po[0], po[1], pa[0], pa[1], grey(0.95, 0.25), 0.6);
            line(g, po[0], po[1], pb[0], pb[1], grey(0.55, 0.25), 0.6);
        }
        // A: white circle. B: grey square.
        set(g, grey(0.95));
        jgraphics_ellipse(g, pa[0] - 4, pa[1] - 4, 8, 8);
        jgraphics_fill(g);
        text(g, "A", pa[0] + 5, pa[1] - 4, 8.5, grey(0.95));
        set(g, grey(0.55));
        jgraphics_rectangle(g, pb[0] - 4, pb[1] - 4, 8, 8);
        jgraphics_fill(g);
        text(g, "B", pb[0] + 5, pb[1] - 4, 8.5, grey(0.75));
        // Target: teal "+". Output: white diamond.
        line(g, pt[0] - 6, pt[1], pt[0] + 6, pt[1], teal(), 2.0);
        line(g, pt[0], pt[1] - 6, pt[0], pt[1] + 6, teal(), 2.0);
        if (heard_out) {
            set(g, grey(0.95));
            jgraphics_set_line_width(g, 1.0);
            jgraphics_move_to(g, po[0], po[1] - 6);
            jgraphics_line_to(g, po[0] + 6, po[1]);
            jgraphics_line_to(g, po[0], po[1] + 6);
            jgraphics_line_to(g, po[0] - 6, po[1]);
            jgraphics_close_path(g);
            jgraphics_stroke(g);
        }
        // The fader handle: a ring on the path at u (drag it).
        set(g, teal(x->dragging ? 1.0 : 0.8));
        jgraphics_set_line_width(g, 1.2);
        jgraphics_ellipse(g, pt[0] - 7, pt[1] - 7, 14, 14);
        jgraphics_stroke(g);
    }

    // Distance bars: |out - A|, |out - B| (relative to |A - B|) and the tracking error.
    const auto& B = LatentView::kBars;
    const double values[3] = {v.distance_to(0), v.distance_to(1), std::min(1.0, f.error / 4.0)};
    const char* labels[3] = {"A", "B", "err"};
    for (int i = 0; i < 3; ++i) {
        const double bx = B.x + i * 13.0, h = std::clamp(values[i], 0.0, 1.0) * B.h;
        set(g, grey(0.095));
        jgraphics_rectangle(g, bx, B.y, 10, B.h);
        jgraphics_fill(g);
        set(g, i == 2 ? teal(0.8) : grey(i == 0 ? 0.85 : 0.5));
        jgraphics_rectangle(g, bx, B.y + B.h - h, 10, h);
        jgraphics_fill(g);
        text(g, labels[i], bx + (i == 2 ? -2 : 2), B.y + B.h + 10, 7.5, grey(0.55));
    }

    // Morph strip: u (the fader), with d*w(u) and the excursion amount.
    const auto& M = LatentView::kMorph;
    text(g, "u", 4, M.y + 8, 8.5, grey(0.6));
    set(g, grey(0.095));
    jgraphics_rectangle(g, M.x, M.y, M.w, M.h);
    jgraphics_fill(g);
    set(g, teal(0.35));
    jgraphics_rectangle(g, M.x, M.y + M.h - 3, M.w * std::clamp(f.weight, 0.0, 1.0), 3);
    jgraphics_fill(g);
    const double hx = M.x + M.w * f.u;
    line(g, hx, M.y - 1, hx, M.y + M.h + 1, teal(), 2.0);
    std::snprintf(buf, sizeof buf, "%.2f  w %.2f  ex %.2f", f.u, f.weight, f.excursion);
    text(g, buf, 204, M.y + 8, 7.5, grey(0.7));

    // Fragment strip: each deck's RAM ring, oldest (left) to newest (right).
    const auto& S = LatentView::kStrip;
    static const char* const states[] = {"listen", "gen", "back", "clear"};
    for (int d = 0; d < 2; ++d) {
        const double y = S.y + d * 9.0;
        text(g, d == 0 ? "A" : "B", 4, y + 7, 8.0, grey(d == 0 ? 0.95 : 0.6));
        const double bw = S.w / static_cast<double>(LatentView::kBins);
        for (std::size_t b = 0; b < LatentView::kBins; ++b) {
            const bool held = (f.ring_held[d] >> b) & 1u, gen = (f.ring_generated[d] >> b) & 1u;
            set(g, gen ? teal(0.45) : held ? grey(0.35) : grey(0.095));
            jgraphics_rectangle(g, S.x + b * bw, y, bw - 0.6, 7);
            jgraphics_fill(g);
        }
        if (f.ring_choice[d] >= 0.0) {
            const double cx = S.x + S.w * std::clamp(f.ring_choice[d], 0.0, 1.0);
            line(g, cx, y - 0.5, cx, y + 7.5, teal(), 1.6);
        }
        text(g, states[f.continuation[d] & 3], 204, y + 7, 7.5, f.continuation[d] == 1 ? teal() : grey(0.5));
    }
}

// --- messages (any thread): decode, hand over, wake the main thread --------------------------------
void receive(t_latent* x, long argc, t_atom* argv) {
    double atoms[LatentView::kAtoms];
    if (argc < static_cast<long>(LatentView::kAtoms)) return;
    for (std::size_t i = 0; i < LatentView::kAtoms; ++i) atoms[i] = atom_getfloat(argv + i);
    LatentView::Frame frame;
    if (!LatentView::decode(atoms, LatentView::kAtoms, frame)) return;
    {
        std::lock_guard<std::mutex> guard(*x->lock);
        *x->incoming = frame;
        x->fresh = true;
    }
    qelem_set(x->qelem);
}
void latent_lview(t_latent* x, t_symbol*, long argc, t_atom* argv) { receive(x, argc, argv); }
void latent_list(t_latent* x, t_symbol*, long argc, t_atom* argv) { receive(x, argc, argv); }

// Main thread: take the newest frame, update the picture, redraw, report.
void latent_update(t_latent* x) {
    LatentView::Frame frame;
    {
        std::lock_guard<std::mutex> guard(*x->lock);
        if (!x->fresh) return;
        frame = *x->incoming;
        x->fresh = false;
    }
    x->view->push(frame);
    jbox_redraw(&x->box);
    t_atom out[5];
    atom_setfloat(out + 0, frame.u);
    atom_setfloat(out + 1, frame.weight);
    atom_setfloat(out + 2, frame.error);
    atom_setfloat(out + 3, x->view->distance_to(0));
    atom_setfloat(out + 4, x->view->distance_to(1));
    outlet_list(x->info_out, nullptr, 5, out);
}

void latent_reset(t_latent* x) {
    x->view->reset_view();
    jbox_redraw(&x->box);
}

// --- mouse (main thread) ---------------------------------------------------------------------
// The panel coordinates of a mouse point (the box may be drawn at another size).
void to_panel(t_latent* x, t_object* patcherview, t_pt pt, double& px, double& py) {
    t_rect rect;
    jbox_get_rect_for_view(reinterpret_cast<t_object*>(x), patcherview, &rect);
    px = pt.x * 264.0 / std::max(rect.width, 1.0);
    py = pt.y * 169.0 / std::max(rect.height, 1.0);
}

// A drag either on the plot (along the A -> B path) or on the morph strip (a plain fader); the region is
// chosen at mouse-down and kept for the whole drag.
bool in_morph_strip(double px, double py) {
    const auto& M = LatentView::kMorph;
    return py >= M.y - 3 && py <= M.y + M.h + 3 && px >= M.x - 6 && px <= M.x + M.w + 6;
}

bool gesture(t_latent* x, double px, double py) {
    double u = 0.0;
    if (x->drag_morph) u = LatentView::morph_u(px);
    else if (!x->view->nearest_u(px, py, u)) return false;
    outlet_float(x->u_out, u);
    return true;
}

void latent_mousedown(t_latent* x, t_object* patcherview, t_pt pt, long) {
    double px, py;
    to_panel(x, patcherview, pt, px, py);
    x->drag_morph = in_morph_strip(px, py);
    x->dragging = (x->drag_morph || LatentView::kPlot.contains(px, py)) && gesture(x, px, py);
    jbox_redraw(&x->box);
}

void latent_mousedrag(t_latent* x, t_object* patcherview, t_pt pt, long) {
    if (!x->dragging) return;
    double px, py;
    to_panel(x, patcherview, pt, px, py);
    gesture(x, px, py);
}

void latent_mouseup(t_latent* x, t_object*, t_pt, long) {
    x->dragging = false;
    jbox_redraw(&x->box);
}

void latent_mousedoubleclick(t_latent* x, t_object*, t_pt, long) { latent_reset(x); }

void latent_assist(t_latent*, void*, long m, long a, char* s) {
    if (m == ASSIST_INLET) snprintf(s, 256, "lview telemetry from xfade~ (via route lview); reset");
    if (m == ASSIST_OUTLET && a == 0) snprintf(s, 256, "(float) fader position from a drag: to the Position parameter");
    if (m == ASSIST_OUTLET && a == 1) snprintf(s, 256, "(list) u weight error distance-to-A distance-to-B");
}

void latent_getdrawparams(t_latent*, t_object*, t_jboxdrawparams* params) {
    params->d_bordercolor.alpha = 0;
    params->d_boxfillcolor.alpha = 0;
}

void latent_free(t_latent* x) {
    jbox_free(&x->box);
    qelem_free(x->qelem);
    delete x->view;
    delete x->incoming;
    delete x->lock;
}

void* latent_new(t_symbol*, long argc, t_atom* argv) {
    t_dictionary* d = object_dictionaryarg(argc, argv);
    if (!d) return nullptr;
    auto* x = static_cast<t_latent*>(object_alloc(latent_class));
    if (!x) return nullptr;
    const long flags = JBOX_DRAWFIRSTIN | JBOX_NODRAWBOX | JBOX_DRAWINLAST | JBOX_GROWBOTH | JBOX_DRAWBACKGROUND;
    jbox_new(&x->box, flags, argc, argv);
    x->box.b_firstin = reinterpret_cast<t_object*>(x);
    x->info_out = outlet_new(x, nullptr);   // outlets are created right to left
    x->u_out = floatout(x);
    x->view = new LatentView();
    x->incoming = new LatentView::Frame();
    x->lock = new std::mutex();
    x->fresh = false;
    x->dragging = false;
    x->drag_morph = false;
    x->qelem = qelem_new(x, reinterpret_cast<method>(latent_update));
    attr_dictionary_process(x, d);
    jbox_ready(&x->box);
    return x;
}

} // namespace

extern "C" C74_EXPORT void ext_main(void*) {
    t_class* c = class_new("xfade.latent", reinterpret_cast<method>(latent_new), reinterpret_cast<method>(latent_free),
                           sizeof(t_latent), nullptr, A_GIMME, 0);
    c->c_flags |= CLASS_FLAG_NEWDICTIONARY;
    jbox_initclass(c, JBOX_FIXWIDTH);
    class_addmethod(c, reinterpret_cast<method>(paint), "paint", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_getdrawparams), "getdrawparams", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_mousedown), "mousedown", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_mousedrag), "mousedrag", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_mouseup), "mouseup", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_mousedoubleclick), "mousedoubleclick", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_assist), "assist", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_lview), "lview", A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_list), "list", A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(latent_reset), "reset", 0);
    CLASS_ATTR_DEFAULT(c, "patching_rect", 0, "0. 0. 264. 169.");
    class_register(CLASS_BOX, c);
    latent_class = c;
}
