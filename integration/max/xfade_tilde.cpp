// xfade~ — the XFADE transition instrument as a Max/MSP object, for the Max for Live device.
//
// A thin shell around xfade::host::DeviceHost (all logic and tests live there):
//   inlets   1–2 signal: track A left/right (the left inlet also takes every message)
//            3–4 signal: track B left/right (from the XFADE Send device, via receive~)
//   outlets  1–2 signal: the transition mix
//            3   status messages, ~30 per second: state, strategy, generator, bridge, gr, peak,
//                ina, inb (input peaks, dB), latent, model, killed, gen_a, gen_b, predictor;
//                and `lview <60 numbers>` — the latent visualiser's picture (LatentView::encode), for
//                xfade.latent (via [route lview])
// Messages:
//   float / position <0..1>   the fader (0 = A, 1 = B)
//   curve <0..3>              Linear, Equal power, Dipped, Fast cut
//   mode <0..5>               Auto, Rhythm (T01), Spectral (T02), Dub (T03), Off (DJ mixer only), Euclid (T04)
//   euclidauto <0/1>          Auto may choose Euclid for large tempo gaps with a shared cycle (default 0)
//   adaptive <0/1>            correlation-aware fade law
//   latent <0/1>, depth <0..1>   PCA latent layer on/off and depth
//   trajectory <0/1>          latent path: Linear / DJ-informed (bass late, brightness early)
//   excursion <0..1>          the POC's bass/brightness dip mid-transition (0 = off)
//   model <folder>            load a latent model folder (model.txt [+ sensitivity.txt]); no arg = unload
//   continue <0/1>            continue a finished track until the fader is fully on the other deck
//   cmode <0/1>               continuation: Neural (learned) / Granular (baseline)
//   livegrid <0/1>            use Live's tempo and beat for continuation (only if scene tempos are set)
//   variation <0..1>          continuation: 0 runs on through the track, 1 re-cuts freely
//   memory <0/1>              continuation memory: Keep (real audio is the source) / Recycle (write-back)
//   tempohint <0/1>           Live's tempo as each track's tempo hint, latched as it starts (default 0)
//   tempov <1/2>              tempo tracker version (default 2); a change rebuilds the engine, click-free
//   dubv <1|2>                Dub (T03) version: 1 = v1 (default), 2 = tape echo + controlled space;
//                             applies from the next dub transition
//   dubspace <0..1>           Dub v2's Space <-> Time dial: 0 = all tape echo, 1 = all reverb (default 0.3);
//                             ramped, safe to move or automate at any time
//   transport <ppq> <bpm> <ticks>   from [transport], for livegrid and tempohint
//   grainadr <a> <d> <r> [body]     T04 Euclidean grains: attack 1–50 ms, decay 0–2000 ms (0 = off),
//                                   release 0–0.9 of the grain, body 0–1 (default 0.5); defaults 1 0 0 0.5
//   grainneural <0..1>              how much of each grain is generated (continuation) material; 0 = real
//   kill                      silence the Bridge for this transition
//   abort                     return to a conventional crossfade until the fader rests
//
// Threads: controls go straight to DeviceHost atomics (safe from Overdrive); model loading is deferred
// to the main thread; status and engine clean-up run on a main-thread clock.

#include "ext.h"
#include "ext_obex.h"
#include "z_dsp.h"

#include <string>

#include "device_host.hpp"
#include "latent_view.hpp"

namespace {

t_class* xfade_class = nullptr;
constexpr double kStatusIntervalMs = 33.0;

struct t_xfade {
    t_pxobject ob;
    xfade::host::DeviceHost* host;
    void* status_out;
    t_clock* clock;
    float latent_weight;       // from the last status, for the lview message
    int continuation[2];
};

void xfade_status_tick(t_xfade* x) {
    x->host->collect_garbage();
    xfade::host::Status s;
    if (x->host->poll_status(s)) {
        t_atom a[1];
        const auto sym = [&](const char* name, const char* value) {
            atom_setsym(a, gensym(value));
            outlet_anything(x->status_out, gensym(name), 1, a);
        };
        const auto num = [&](const char* name, double value) {
            atom_setfloat(a, value);
            outlet_anything(x->status_out, gensym(name), 1, a);
        };
        sym("state", xfade::transition::state_name(s.state));
        sym("strategy", xfade::transition::strategy_name(s.strategy));
        sym("generator", xfade::host::generator_name(s.generator));
        num("bridge", s.bridge_gain);
        num("gr", s.limiter_gr_db);
        num("peak", s.output_peak_db);
        num("ina", s.input_a_db);
        num("inb", s.input_b_db);
        num("latent", s.latent_weight);
        num("model", s.latent_loaded ? 1 : 0);
        num("killed", s.bridge_killed ? 1 : 0);
        static const char* const states[] = {"Listening", "Generating", "Handing back", "Clearing"};
        sym("gen_a", states[static_cast<int>(s.continuation[0]) & 3]);
        sym("gen_b", states[static_cast<int>(s.continuation[1]) & 3]);
        sym("predictor", xfade::generate::predictor_name(s.predictor));
        x->latent_weight = s.latent_weight;
        x->continuation[0] = static_cast<int>(s.continuation[0]);
        x->continuation[1] = static_cast<int>(s.continuation[1]);
    }
    // The latent visualiser's picture (computed by the analysis worker; ~31 per second).
    xfade::analysis::LatentTelemetry t;
    if (x->host->poll_telemetry(t)) {
        using xfade::host::LatentView;
        const auto v = LatentView::encode(t, x->latent_weight, x->continuation[0], x->continuation[1]);
        t_atom atoms[LatentView::kAtoms];
        for (std::size_t i = 0; i < LatentView::kAtoms; ++i) {
            const bool exact = (i >= LatentView::kRingHeld && i < LatentView::kRingChoice) || i < 4 ||
                               i >= LatentView::kContinuation;
            if (exact) atom_setlong(atoms + i, static_cast<t_atom_long>(v[i]));   // bitmasks and enums
            else atom_setfloat(atoms + i, v[i]);
        }
        outlet_anything(x->status_out, gensym("lview"), static_cast<short>(LatentView::kAtoms), atoms);
    }
    clock_fdelay(x->clock, kStatusIntervalMs);
}

void xfade_float(t_xfade* x, double f) {
    if (proxy_getinlet(reinterpret_cast<t_object*>(x)) == 0) x->host->set_position(static_cast<float>(f));
}
void xfade_position(t_xfade* x, double f) { x->host->set_position(static_cast<float>(f)); }
void xfade_curve(t_xfade* x, long i) { x->host->set_curve(static_cast<int>(i)); }
void xfade_mode(t_xfade* x, long i) { x->host->set_mode(static_cast<int>(i)); }
void xfade_adaptive(t_xfade* x, long i) { x->host->set_adaptive(i != 0); }
void xfade_latent(t_xfade* x, long i) { x->host->set_latent(i != 0); }
void xfade_depth(t_xfade* x, double f) { x->host->set_latent_depth(static_cast<float>(f)); }
void xfade_kill(t_xfade* x) { x->host->kill_bridge(); }
void xfade_trajectory(t_xfade* x, long i) { x->host->set_latent_trajectory(static_cast<int>(i)); }
void xfade_excursion(t_xfade* x, double f) { x->host->set_latent_excursion(static_cast<float>(f)); }
void xfade_continue(t_xfade* x, long i) { x->host->set_continuation(i != 0); }
void xfade_cmode(t_xfade* x, long i) { x->host->set_continuation_mode(static_cast<int>(i)); }
void xfade_livegrid(t_xfade* x, long i) { x->host->set_live_grid(i != 0); }
void xfade_tempohint(t_xfade* x, long i) { x->host->set_tempo_hint(i != 0); }
void xfade_euclidauto(t_xfade* x, long i) { x->host->set_euclid_in_auto(i != 0); }
// Main thread (deferred): rebuilding the engine allocates.
void xfade_tempov_deferred(t_xfade* x, t_symbol*, long argc, t_atom* argv) {
    if (argc >= 1) x->host->set_tempo_version(static_cast<int>(atom_getlong(argv)));
}
void xfade_tempov(t_xfade* x, long v) {
    t_atom a;
    atom_setlong(&a, v);
    defer_low(x, reinterpret_cast<method>(xfade_tempov_deferred), gensym("tempov"), 1, &a);
}
void xfade_variation(t_xfade* x, double f) { x->host->set_variation(static_cast<float>(f)); }
void xfade_memory(t_xfade* x, long i) { x->host->set_memory(static_cast<int>(i)); }
void xfade_dubv(t_xfade* x, long i) { x->host->set_dub_version(static_cast<int>(i)); }
void xfade_dubspace(t_xfade* x, double f) { x->host->set_dub_space(static_cast<float>(f)); }
void xfade_grainneural(t_xfade* x, double f) { x->host->set_grain_neural(static_cast<float>(f)); }
void xfade_grainadr(t_xfade* x, t_symbol*, long argc, t_atom* argv) {
    // grainadr <attack ms> <decay ms> <release 0..0.9> [body 0..1]; missing values keep the defaults.
    const xfade::bridge::GrainShape d{};
    const auto arg = [&](long i, float fallback) { return argc > i ? static_cast<float>(atom_getfloat(argv + i)) : fallback; };
    x->host->set_grain_adr(arg(0, d.attack_ms), arg(1, d.decay_ms), arg(2, d.release), arg(3, d.body));
}
void xfade_transport(t_xfade* x, t_symbol*, long argc, t_atom* argv) {
    if (argc >= 3) x->host->set_transport(atom_getfloat(argv), atom_getfloat(argv + 1), atom_getfloat(argv + 2));
}
void xfade_abort(t_xfade* x) { x->host->abort(); }

// Main thread (deferred): file I/O and engine building.
void xfade_model_deferred(t_xfade* x, t_symbol*, long argc, t_atom* argv) {
    if (argc < 1 || atom_gettype(argv) != A_SYM || atom_getsym(argv)->s_name[0] == '\0') {
        x->host->unload_latent();
        object_post(reinterpret_cast<t_object*>(x), "latent model unloaded");
        return;
    }
    // Max hands paths as "Macintosh HD:/Users/..."; the engine wants POSIX "/Users/...".
    char native[MAX_PATH_CHARS];
    path_nameconform(atom_getsym(argv)->s_name, native, PATH_STYLE_NATIVE, PATH_TYPE_ABSOLUTE);
    std::string error;
    if (x->host->load_latent(native, error))
        object_post(reinterpret_cast<t_object*>(x), "latent model loaded: %s", native);
    else
        object_error(reinterpret_cast<t_object*>(x), "latent model not loaded: %s", error.c_str());
}
void xfade_model(t_xfade* x, t_symbol* s, long argc, t_atom* argv) {
    defer_low(x, reinterpret_cast<method>(xfade_model_deferred), s, static_cast<short>(argc), argv);
}

void xfade_perform64(t_xfade* x, t_object*, double** ins, long, double** outs, long, long frames, long, void*) {
    x->host->process(ins, outs, static_cast<std::size_t>(frames));
}

void xfade_dsp64(t_xfade* x, t_object* dsp64, short*, double samplerate, long, long) {
    x->host->prepare(samplerate); // builds an engine only when the rate changes
    object_method(dsp64, gensym("dsp_add64"), x, reinterpret_cast<method>(xfade_perform64), 0, nullptr);
}

void xfade_assist(t_xfade*, void*, long m, long a, char* s) {
    static const char* const inlets[] = {"(signal) Track A left; messages", "(signal) Track A right",
                                         "(signal) Track B left", "(signal) Track B right"};
    static const char* const outlets[] = {"(signal) Mix left", "(signal) Mix right", "Status messages"};
    if (m == ASSIST_INLET && a >= 0 && a < 4) snprintf(s, 256, "%s", inlets[a]);
    if (m == ASSIST_OUTLET && a >= 0 && a < 3) snprintf(s, 256, "%s", outlets[a]);
}

void* xfade_new(t_symbol*, long, t_atom*) {
    auto* x = static_cast<t_xfade*>(object_alloc(xfade_class));
    if (!x) return nullptr;
    dsp_setup(reinterpret_cast<t_pxobject*>(x), 4);
    x->ob.z_misc |= Z_NO_INPLACE; // inputs are read in full before outputs are written, but be explicit
    x->status_out = outlet_new(x, nullptr); // outlets are created right to left
    outlet_new(x, "signal");
    outlet_new(x, "signal");
    x->host = new xfade::host::DeviceHost();
    x->latent_weight = 0.0f;
    x->continuation[0] = x->continuation[1] = 0;
    x->clock = clock_new(x, reinterpret_cast<method>(xfade_status_tick));
    clock_fdelay(x->clock, kStatusIntervalMs);
    return x;
}

void xfade_free(t_xfade* x) {
    dsp_free(reinterpret_cast<t_pxobject*>(x)); // leaves the DSP chain first: no perform after this
    clock_unset(x->clock);
    object_free(x->clock);
    delete x->host;
}

} // namespace

extern "C" C74_EXPORT void ext_main(void*) {
    t_class* c = class_new("xfade~", reinterpret_cast<method>(xfade_new), reinterpret_cast<method>(xfade_free),
                           sizeof(t_xfade), nullptr, A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_float), "float", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_position), "position", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_curve), "curve", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_mode), "mode", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_adaptive), "adaptive", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_latent), "latent", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_depth), "depth", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_model), "model", A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_kill), "kill", 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_trajectory), "trajectory", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_excursion), "excursion", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_continue), "continue", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_cmode), "cmode", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_livegrid), "livegrid", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_tempohint), "tempohint", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_euclidauto), "euclidauto", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_tempov), "tempov", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_variation), "variation", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_memory), "memory", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_dubv), "dubv", A_LONG, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_dubspace), "dubspace", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_transport), "transport", A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_grainadr), "grainadr", A_GIMME, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_grainneural), "grainneural", A_FLOAT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_abort), "abort", 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_dsp64), "dsp64", A_CANT, 0);
    class_addmethod(c, reinterpret_cast<method>(xfade_assist), "assist", A_CANT, 0);
    class_dspinit(c);
    class_register(CLASS_BOX, c);
    xfade_class = c;
}
