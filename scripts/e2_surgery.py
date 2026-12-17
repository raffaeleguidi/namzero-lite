#!/usr/bin/env python3
"""E2 di PIANO_PLUGIN.md: sposta build_state/handle_ctl (+ helper) in Engine.

Legge src/main.cpp, genera src/engine/engine.cpp con i corpi spostati
(quasi verbatim, sostituzioni meccaniche documentate), e riscrive main.cpp
con la classe Engine + reference locali. Ogni taglio e' ancorato al testo
esatto della riga: se una riga non corrisponde, lo script esce senza scrivere.
"""
import re
import sys

MAIN = 'src/main.cpp'
ENGINE = 'src/engine/engine.cpp'

with open(MAIN, encoding='utf-8') as f:
    src = f.read()
lines = src.split('\n')


def find(pred, start=0):
    for i in range(start, len(lines)):
        if pred(lines[i]):
            return i
    sys.exit(f'ancora non trovata dopo la riga {start + 1}')


def block(sig_pred, end_text, start=0):
    """Ritorna (prima, ultima) 0-based di un blocco lambda dalla riga-firma
    alla riga di chiusura esatta `end_text`."""
    a = find(sig_pred, start)
    b = find(lambda l: l == end_text, a)
    return a, b


def cut(a, b):
    """Segna il blocco per la cancellazione e ritorna il testo."""
    text = '\n'.join(lines[a:b + 1])
    marks.append((a, b))
    return text


def cut_span(a, b):
    """Idem, estremi espliciti (inclusivi)."""
    return cut(a, b)


marks = []

# ---- estrazioni ------------------------------------------------------------
# Blocco globale (g_midi, g_boost_on, atomici MIDI, midi_note_unmatched)
a_glob = find(lambda l: l.startswith('// Puntatore globale alla config MIDI'))
a_ns = find(lambda l: l == 'namespace {', a_glob)
glob_text = cut_span(a_glob, a_ns - 1)

# update_master (lambda + commento sopra)
a_um = find(lambda l: l.lstrip().startswith('// Unico punto che scrive master_gain'))
b_um = block(lambda l: l == '    const auto update_master = [&]() {', '    };', a_um)
um_text = cut_span(a_um, b_um[1])

# switch_slot + pending_reload_after_save (dichiarazioni + commenti)
a_ss = find(lambda l: l.lstrip().startswith('// Slot richiesto da tasto o Program Change'))
b_ss = find(lambda l: l.startswith('    std::atomic<bool> pending_reload_after_save'), a_ss)
cut_span(a_ss, b_ss)

# push_mod/drive/delay_params
a_pm = find(lambda l: l.lstrip().startswith('// Applica al DSP il set del tipo attivo'))
b_pm = block(lambda l: l == '    auto push_delay_params = [&]() {', '    };', a_pm)
push_text = cut_span(a_pm, b_pm[1])

# build_state
a_bs = find(lambda l: l.lstrip().startswith('// Snapshot dello stato live per la UI'))
b_bs = block(lambda l: l == '    auto build_state = [&]() {', '    };', a_bs)
bs_text = cut_span(a_bs, b_bs[1])

# unknown log (commento + due lambda)
a_unk = find(lambda l: l.lstrip().startswith('// Un parametro o un comando che il motore'))
b_unk = block(lambda l: l == '    auto unknown_param = [&](const std::string& slot, const std::string& key) {', '    };', a_unk)
unk_text = cut_span(a_unk, b_unk[1])

# handle_ctl
a_hc = find(lambda l: l == '    auto handle_ctl = [&](const std::string& line) {')
b_hc = block(lambda l: l == '    auto handle_ctl = [&](const std::string& line) {', '    };', a_hc)
hc_text = cut_span(a_hc, b_hc[1])

# thread ctl
a_ct = find(lambda l: l.startswith('    std::thread ctl_thread([&]() {'))
b_ct = block(lambda l: l.startswith('    std::thread ctl_thread([&]() {'), '    });', a_ct)
ct_text = cut_span(a_ct, b_ct[1])

# dal testo di build_state: blocco audio e LED (riusati nel provider)
m = re.search(r'        s\["audio"\] = \{.*?\n        \};\n', bs_text, re.S)
if not m:
    sys.exit('blocco audio non trovato in build_state')
audio_block = m.group(0).replace('s["audio"]', 'h["audio"]')
m2 = re.search(r'            gb\["leds"\] = nlohmann::json::array\(\);\n'
               r'            for \(const auto& l : gboard_led_state\) \{\n'
               r'                gb\["leds"\]\.push_back\(\{\{"note", l\.note\}, \{"on", l\.on\}\}\);\n'
               r'            \}\n', bs_text)
if not m2:
    sys.exit('blocco led non trovato in build_state')

# ---- trasformazioni per engine.cpp -----------------------------------------
bs_body = bs_text

# host: una sola chiamata per snapshot, all'inizio del metodo.
bs_body = bs_body.replace('    auto build_state = [&]() {\n',
                          'std::string Engine::state_snapshot() {\n'
                          '    nlohmann::json host;\n'
                          '    if (host_state_fn_) host = host_state_fn_();\n', 1)
# audio dal provider (default minimo se il provider non c'e')
audio_repl = (
    '        s["audio"] = host.value("audio", nlohmann::json{\n'
    '            {"open", false},\n'
    '            {"config_device", cfg.device},\n'
    '            {"error", std::string{}},\n'
    '        });\n'
)
bs_body = re.sub(r'        s\["audio"\] = \{.*?\n        \};\n', audio_repl, bs_body, 1, flags=re.S)
# LED dal provider
leds_repl = (
    '            gb["leds"] = nlohmann::json::array();\n'
    '            for (const auto& l : host["gboard_leds"]) {\n'
    '                gb["leds"].push_back(l);\n'
    '            }\n'
)
bs_body = re.sub(
    r'            gb\["leds"\] = nlohmann::json::array\(\);\n'
    r'            for \(const auto& l : gboard_led_state\) \{\n'
    r'                gb\["leds"\]\.push_back\(\{\{"note", l\.note\}, \{"on", l\.on\}\}\);\n'
    r'            \}\n', leds_repl, bs_body, 1)
bs_body = bs_body.rstrip('\n')
if bs_body.endswith('\n    };'):
    bs_body = bs_body[:-len('    };')] + '}'
elif bs_body.endswith('    };'):
    bs_body = bs_body[:-len('    };')] + '}'
else:
    sys.exit('chiusura build_state inattesa: %r' % bs_body[-40:])

# handle_ctl -> handle_command
hc_body = hc_text
hc_body = hc_body.replace('    auto handle_ctl = [&](const std::string& line) {',
                          'void Engine::handle_command(const std::string& line) {', 1)
hc_body = hc_body.replace('ctl.broadcast(build_state());',
                          'ctl.broadcast(state_snapshot());')
hc_body = hc_body.replace('g_midi->', 'midi_cfg.')
hc_body = hc_body.replace('slot_count()', 'slot_count_fn_()')
hc_body = hc_body.replace('apply_leds();', 'run_leds();')
hc_body = hc_body.replace('amp_gear', 'w.amp_gear')
hc_body = hc_body.replace('switch_slot', 'pending_preset')
hc_body = hc_body.replace('j.value("reference_hz", tuner_ref),',
                          'j.value("reference_hz",\n'
                          '                            tuner_reference_hz.load(std::memory_order_relaxed)),')
hc_body = hc_body.replace('std::ifstream gin("config/presets.json");',
                          'std::ifstream gin(resolve_data("config/presets.json"));')
hc_body = hc_body.replace('std::ofstream gout("config/presets.json");',
                          'std::ofstream gout(resolve_data("config/presets.json"));')
hc_body = hc_body.replace('const std::string new_path = "config/presets/" + clean + ".json";',
                          'const std::string new_path =\n'
                          '                resolve_data("config/presets/") + clean + ".json";')
hc_body = hc_body.replace('file = "models/" + file;', 'file = resolve_data("models/" + file);')
hc_body = hc_body.replace('file = "irs/" + file;', 'file = resolve_data("irs/" + file);')
if hc_body.rstrip().endswith('    };'):
    idx = hc_body.rstrip().rfind('    };')
    hc_body = hc_body[:idx] + '    }' + hc_body[idx + len('    };'):]

# update_master
um_body = um_text
um_body = um_body.replace('    const auto update_master = [&]() {',
                          'void Engine::update_master() {', 1)
um_body = um_body.replace('base_master ', 'base_master_ ')
um_body = um_body.replace('g_boost_on', 'boost_on')
um_body = um_body.rstrip('\n')
if not um_body.endswith('    };'):
    sys.exit('chiusura update_master inattesa')
um_body = um_body[:-len('    };')] + '}'

# push_* (con alias locali sui puntatori in w)
def wrap_push(text, sig, alias, method):
    text = text.replace(sig, alias + '\n' + method, 1)
    return text

push_body = push_text
push_body = push_body.replace('    auto push_mod_params = [&]() {',
                              'void Engine::push_mod_params() {\n'
                              '    ModSlot* mod_ptr = w.mod;', 1)
push_body = push_body.replace('    auto push_drive_params = [&]() {',
                              'void Engine::push_drive_params() {\n'
                              '    DriveSlot* drive_ptr = w.drive;', 1)
push_body = push_body.replace('    auto push_delay_params = [&]() {',
                              'void Engine::push_delay_params() {\n'
                              '    DelaySlot* delay_slot = w.delay;', 1)
# le tre chiusure "    };" -> "    }"
push_body = push_body.replace('\n    };\n', '\n    }\n')

# log_unknown / unknown_param
unk_body = unk_text
# togli le dichiarazioni dei membri (sta in engine.h)
unk_body = unk_body.replace('    std::mutex unknown_mtx;\n', '')
unk_body = unk_body.replace('    std::set<std::string> seen_unknown;\n', '')
unk_body = unk_body.replace('    auto log_unknown = [&](const std::string& msg) {',
                            'void Engine::log_unknown(const std::string& msg) {', 1)
unk_body = unk_body.replace(
    '    auto unknown_param = [&](const std::string& slot, const std::string& key) {',
    'void Engine::unknown_param(const std::string& slot, const std::string& key) {', 1)
unk_body = unk_body.replace('\n    };\n', '\n    }\n')

# midi_note_unmatched dal blocco globale
mm = re.search(r'static void midi_note_unmatched\(int num, int channel, bool is_pc\) \{\n(.*?)\n\}', glob_text, re.S)
if not mm:
    sys.exit('midi_note_unmatched non trovato')
mm_body = 'void Engine::midi_note_unmatched(int num, int channel, bool is_pc) {\n' + mm.group(1) + '\n}'

# thread ctl -> start_ctl_loop
ct_body = ct_text
ct_body = ct_body.replace('    std::thread ctl_thread([&]() {',
                          'void Engine::start_ctl_loop() {\n'
                          '    ctl_stop_.store(false, std::memory_order_relaxed);\n'
                          '    ctl_thread_ = std::thread([this]() {', 1)
ct_body = ct_body.replace('while (g_running.load()) {', 'while (!ctl_stop_.load()) {')
ct_body = ct_body.replace('handle_ctl(in.line);', 'handle_command(in.line);')
ct_body = ct_body.replace('snap = build_state();', 'snap = state_snapshot();')
# chiusura: "    });" -> "    });\n}\n\nvoid Engine::stop_ctl() {...}"
ct_body = ct_body.rstrip('\n')
if not ct_body.endswith('    });'):
    sys.exit('chiusura ctl_thread inattesa')
ct_body = ct_body + ('\n}\n\n'
                     'void Engine::stop_ctl() {\n'
                     '    ctl_stop_.store(true, std::memory_order_relaxed);\n'
                     '    if (ctl_thread_.joinable()) ctl_thread_.join();\n'
                     '    ctl.close();\n'
                     '}\n')

engine_cpp = '''#include "engine/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "engine/preset_io.h"
#include "json.hpp"

namespace namzero {

// ---- injection: il pezzo device dello snapshot (audio + LED) arriva dalla
// shell; il plugin fornisce il suo (device "host", rate del processo...).

''' + mm_body + '\n\n' + unk_body + '\n\n' + um_body + '\n' + push_body + '\n\n' + bs_body + '\n\n' + hc_body + '\n\n' + ct_body + '''

}  // namespace namzero
'''

with open(ENGINE, 'w', encoding='utf-8') as f:
    f.write(engine_cpp)

# ---- main.cpp: cancellazioni e sostituzioni --------------------------------
for a, b in sorted(marks, reverse=True):
    lines[a:b + 1] = []

src = '\n'.join(lines)

# binding di Engine all'inizio di main()
main_sig = 'int main(int argc, char** argv) {'
i = src.find(main_sig)
if i < 0:
    sys.exit('main non trovato')
bind = main_sig + '''

    // ---- Engine (E2 di PIANO_PLUGIN.md): il pianello di controllo vive in
    // src/engine; qui restano i reference con gli stessi nomi di prima, cosi'
    // il resto del file non cambia.
    namzero::Engine engine;
    auto& cfg = engine.cfg;
    auto& midi_cfg = engine.midi_cfg;
    auto& chain = engine.chain;
    auto g_midi = &engine.midi_cfg;   // era un puntatore globale, ora locale
    auto& g_boost_on = engine.boost_on;
    auto& preset_path = engine.preset_path;
    auto& current_slot = engine.current_slot;
    auto& switch_slot = engine.pending_preset;
    auto& master_gain = engine.master_gain;
    auto& volume_db = engine.volume_db;
    auto& tuner_on = engine.tuner_on;
    auto& tuner_muted = engine.tuner_muted;
    auto& tuner_reference_hz = engine.tuner_reference_hz;
    auto& tuner_transpose = engine.tuner_transpose;
    auto& tuner_mtx = engine.tuner_mtx;
    auto& tuner_reading = engine.tuner_reading;
    auto& meter_level_db = engine.meter_level_db;
    auto& meter_peak_db = engine.meter_peak_db;
    auto& ae_rev = engine.ae_rev;
    auto& ctrl_mtx = engine.ctrl_mtx;'''
src = src.replace(main_sig, bind, 1)

# base_master vive in Engine
src = src.replace(
    '    const float base_master = static_cast<float>(std::pow(10.0, cfg.gain_db / 20.0));\n',
    '    engine.base_master_ = static_cast<float>(std::pow(10.0, cfg.gain_db / 20.0));\n', 1)

# tuner: le dichiarazioni diventano store (i binding esistono gia')
src = src.replace(
    '    std::atomic<double> tuner_reference_hz{tuner_ref};\n'
    '    std::atomic<int> tuner_transpose{tuner_tr};\n'
    '    std::atomic<bool> tuner_on{false};\n'
    '    std::atomic<bool> tuner_muted{false};\n',
    '    tuner_reference_hz.store(tuner_ref, std::memory_order_relaxed);\n'
    '    tuner_transpose.store(tuner_tr, std::memory_order_relaxed);\n', 1)
src = src.replace('    std::mutex tuner_mtx;\n    namzero::TunerPitch tuner_reading;\n', '', 1)
src = src.replace('    g_midi = &midi_cfg;\n', '', 1)

# socket di controllo: Engine
src = src.replace('namzero::ControlSocket ctl;\n', '', 1)
src = src.replace('ctl.listen_loopback(ctl_path, cerr_, endpoint)',
                  'engine.open_ctl_loopback(ctl_path, cerr_, endpoint)')
src = src.replace('const bool ctl_ok = ctl.listen(ctl_path, cerr_);',
                  'const bool ctl_ok = engine.open_ctl(ctl_path, cerr_);')

# wiring Engine (dopo la prima apply_leds(), che e' quella iniziale)
first_leds = src.find('    apply_leds();')
if first_leds < 0:
    sys.exit('apply_leds iniziale non trovata')
end_leds = first_leds + len('    apply_leds();')
provider = '''

    // Il dispatcher (Engine) chiama questi dal suo thread, come faceva la
    // lambda handle_ctl prima dell'estrazione: stesse identita' di thread,
    // quindi stampe e ordine dei LED restano identici.
    engine.set_leds_applier(apply_leds);
    engine.set_slot_counter(slot_count);
    // Il pezzo device dello snapshot: la Engine lo incorpora com'e'.
''' + audio_block + '''        h["gboard_leds"] = nlohmann::json::array();
        for (const auto& l : gboard_led_state) {
            h["gboard_leds"].push_back({{"note", l.note}, {"on", l.on}});
        }
        return h;
    });'''
src = src[:end_leds] + provider + src[end_leds:]

# capture list di kb_thread: le lambda push_* non esistono piu'
src = src.replace('&push_mod_params, &push_drive_params, &push_delay_params,', '&engine,', 1)
# il thread ctl non esiste piu': lo apre Engine
src = src.replace('''    std::thread ctl_thread([&]() {
        std::string last;
        std::uint64_t seen_clients = 0;
        while (g_running.load()) {
            std::vector<namzero::CtlLine> lines;
            ctl.poll(lines);
            for (const auto& in : lines) {
                try {
                    handle_ctl(in.line);
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "ctl: %s\\n", e.what());
                }
            }
            std::string snap;
            {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                snap = build_state();
            }
            // Broadcast: snapshot a TUTTI i client, anche a chi si e' appena
            // collegato (accepted_total cambia anche se il client e' gia'
            // uscito) e a ogni cambiamento di stato.
            const std::uint64_t accepted = ctl.accepted_total();
            if (ctl.connected() && (accepted != seen_clients || snap != last)) {
                ctl.broadcast(snap);
                last = snap;
            }
            seen_clients = accepted;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
''', '    // Il thread di controllo e la sua logica di broadcast sono in Engine\n'
     '    // (E2): qui resta solo l\'apertura, gia\' fatta sopra con open_ctl.\n'
     '    engine.start_ctl_loop();\n', 1)
src = src.replace('if (ctl_thread.joinable()) ctl_thread.join();', 'engine.stop_ctl();', 1)

# chiamate agli helper spostati
src = src.replace('update_master()', 'engine.update_master()')
src = src.replace('push_mod_params()', 'engine.push_mod_params()')
src = src.replace('push_drive_params()', 'engine.push_drive_params()')
src = src.replace('push_delay_params()', 'engine.push_delay_params()')
src = src.replace('midi_note_unmatched(', 'engine.midi_note_unmatched(')

# include della Engine
src = src.replace('#include "engine/preset_io.h"',
                  '#include "engine/engine.h"\n#include "engine/preset_io.h"', 1)

with open(MAIN, 'w', encoding='utf-8') as f:
    f.write(src)

print('ok: engine.cpp generato, main.cpp riscritto')
