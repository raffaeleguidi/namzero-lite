#include "engine/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "engine/data_root.h"
#include "engine/preset_io.h"
#include "engine/preset_json.h"
#include "json.hpp"

namespace namzero {

Engine::Engine() {
    // Identita' stabile per il canale GUI: pid del processo + contatore
    // in-process. Due istanze nello stesso host condividono il pid, quindi
    // il manager le distingue per iid: a riapertura dell'editor (o
    // riconnessione) l'iid resta lo stesso e la connessione si sostituisce
    // in modo pulito.
    static std::atomic<unsigned> seq{0};
    gui_iid_ = std::to_string(self_pid()) + "-" + std::to_string(++seq);
}

// ---- injection: il pezzo device dello snapshot (audio + LED) arriva dalla
// shell; il plugin fornisce il suo (device "host", rate del processo...).

void Engine::midi_note_unmatched(int num, int channel, bool is_pc) {
    g_midi_unmatched.fetch_add(1, std::memory_order_relaxed);
    g_midi_unmatched_num.store(num, std::memory_order_relaxed);
    g_midi_unmatched_channel.store(channel, std::memory_order_relaxed);
    g_midi_unmatched_kind.store(is_pc ? 1 : 0, std::memory_order_relaxed);
}

    // Un parametro o un comando che il motore non conosce veniva ignorato in
    // silenzio: la UI cambiava una manopola e non succedeva niente, senza un
    // indizio. Ora si scrive sul log. Con deduplica: la UI puo' mandare lo
    // stesso parametro molte volte (trascinamento della manopola), e senza
    // filtro si riempirebbe il journal di righe identiche.
    // Ogni messaggio distinto si stampa una volta sola: la UI puo' ripetere lo
    // stesso parametro molte volte (trascinamento della manopola) e senza
    // filtro il journal si riempirebbe. Non un solo "ultimo messaggio": con
    // due errori alternati si stamperebbe a ogni alternanza.

void Engine::log_unknown(const std::string& msg) {
        std::lock_guard<std::mutex> lk(unknown_mtx);
        if (!seen_unknown.insert(msg).second) return;
        std::fprintf(stderr, "%s\n", msg.c_str());
        std::fflush(stderr);
    }
void Engine::unknown_param(const std::string& slot, const std::string& key) {
        log_unknown("param sconosciuto: slot=\"" + slot + "\" key=\"" + key +
                    "\"");
    };

    // Unico punto che scrive master_gain: base (gain_db del preset) * volume
    // globale * boost. Va usato da startup, comandi boost/volume e MIDI, cosi'
    // i due guadagni non si perdono a vicenda.
void Engine::update_master() {
        const float vol = static_cast<float>(
            std::pow(10.0, static_cast<double>(volume_db.load(std::memory_order_relaxed)) / 20.0));
        const float boost = boost_on
                                ? static_cast<float>(std::pow(10.0, midi_cfg.boost_db / 20.0))
                                : 1.0f;
        master_gain.store(base_master_ * vol * boost, std::memory_order_relaxed);
}
    // Unico punto che scrive input_gain/input_trim_db: il valore in dB vive in
    // cfg.eq_input_db, qui si converte in guadagno lineare per il thread audio.
void Engine::update_input_trim() {
        const float db = static_cast<float>(cfg.eq_input_db);
        input_trim_db.store(db, std::memory_order_relaxed);
        input_gain.store(static_cast<float>(std::pow(
            10.0, static_cast<double>(db) / 20.0)), std::memory_order_relaxed);
}
    // Applica al DSP il set del tipo attivo. Un solo posto per lo switch di
    // tipo, il tasto "defaults" e la UI: cosi' le tre strade non possono
    // divergere. Il tipo va impostato prima, perche' e' lui a scegliere il set.
void Engine::push_mod_params() {
    ModSlot* mod_ptr = w.mod;
        if (mod_ptr == nullptr) return;
        const namzero::ModParams& p = cfg.mod_cur();
        mod_ptr->set_rate_hz(static_cast<float>(p.rate_hz));
        mod_ptr->set_depth(static_cast<float>(p.depth));
        mod_ptr->set_fx_mix(static_cast<float>(p.fx_mix));
        mod_ptr->set_feedback(static_cast<float>(p.feedback));
        mod_ptr->set_level_db(static_cast<float>(p.level_db));
    }
void Engine::push_drive_params() {
    DriveSlot* drive_ptr = w.drive;
        if (drive_ptr == nullptr) return;
        const namzero::DriveParams& p = cfg.drive_cur();
        drive_ptr->set_drive(static_cast<float>(p.amount));
        drive_ptr->set_tone(static_cast<float>(p.tone));
        drive_ptr->set_level_db(static_cast<float>(p.level_db));
        drive_ptr->set_blend(static_cast<float>(p.blend));
        drive_ptr->set_mid_db(static_cast<float>(p.mid_db));
        drive_ptr->set_low_db(static_cast<float>(p.low_db));
    }
void Engine::push_delay_params() {
    DelaySlot* delay_slot = w.delay;
        if (delay_slot == nullptr) return;
        const namzero::DelayParams& p = cfg.delay_cur();
        delay_slot->set_time_ms(static_cast<float>(p.time_ms));
        delay_slot->set_feedback(static_cast<float>(p.feedback));
        delay_slot->set_mix(static_cast<float>(p.mix));
        delay_slot->set_tone(static_cast<float>(p.tone));
    };

    // Snapshot dello stato live per la UI: si manda intero a ogni cambiamento.
std::string Engine::state_snapshot() {
    [[maybe_unused]] const std::size_t i_gate = w.i_gate;
    [[maybe_unused]] const std::size_t i_comp = w.i_comp;
    [[maybe_unused]] const std::size_t i_filter = w.i_filter;
    [[maybe_unused]] const std::size_t i_drive = w.i_drive;
    [[maybe_unused]] const std::size_t i_mod = w.i_mod;
    [[maybe_unused]] const std::size_t i_amp = w.i_amp;
    [[maybe_unused]] const std::size_t i_ir = w.i_ir;
    [[maybe_unused]] const std::size_t i_delay = w.i_delay;
    [[maybe_unused]] const std::size_t i_reverb = w.i_reverb;
    [[maybe_unused]] const std::size_t i_eq = w.i_eq;
    // Alias dei puntatori della catena: i corpi spostati da main.cpp usano
    // questi nomi, che ora vivono in ChainWiring.
    [[maybe_unused]] GateSlot* const gate_ptr = w.gate;
[[maybe_unused]] CompSlot* const comp_ptr = w.comp;
[[maybe_unused]] ModSlot* const filter_ptr = w.filter;
[[maybe_unused]] DriveSlot* const drive_ptr = w.drive;
[[maybe_unused]] ModSlot* const mod_ptr = w.mod;
[[maybe_unused]] NamSlot* const amp_ptr = w.amp;
[[maybe_unused]] IrSlot* const ir_ptr = w.ir;
[[maybe_unused]] DelaySlot* const delay_slot = w.delay;
[[maybe_unused]] ReverbSlot* const reverb_ptr = w.reverb;
[[maybe_unused]] LooperSlot* const looper_ptr = w.looper;
[[maybe_unused]] EqSlot* const eq_ptr = w.eq;
    nlohmann::json host;
    if (host_state_fn_) host = host_state_fn_();
        nlohmann::json s;
        s["slot"] = current_slot.load();
        s["preset"] = preset_path;
        s["boost"] = boost_on;
        s["boost_db"] = midi_cfg.boost_db;
        // G-Board vista dalla UI/test: ingressi configurati e note dei LED.
        // "leds" e' l'ultimo stato mandato (note reali, non numeri di CC).
        {
            nlohmann::json& gb = s["gboard"];
            gb["mod_cc"] = midi_cfg.gboard_mod_cc;
            gb["drive_cc"] = midi_cfg.gboard_drive_cc;
            gb["boost_cc"] = midi_cfg.gboard_boost_cc;
            gb["preset_pc"] = midi_cfg.gboard_preset_pc;
            gb["pc_effects"] = midi_cfg.gboard_pc_effects;
            gb["pc_effects_channel"] = midi_cfg.gboard_pc_effects_channel;
            gb["pc_preset_channel"] = midi_cfg.gboard_pc_preset_channel;
            gb["mod_led"] = midi_cfg.gboard_mod_led;
            gb["drive_led"] = midi_cfg.gboard_drive_led;
            gb["boost_led"] = midi_cfg.gboard_boost_led;
            gb["leds"] = nlohmann::json::array();
            for (const auto& l : host["gboard_leds"]) {
                gb["leds"].push_back(l);
            }
        }
        s["autoengage"] = {{"threshold", midi_cfg.wah_threshold},
                           {"release_threshold", midi_cfg.wah_release_threshold},
                           {"engage_ms", midi_cfg.wah_engage_ms},
                           {"release_ms", midi_cfg.wah_release_ms}};
        // Opzione globale del motore: la UI la mostra come interruttore.
        // "slim" e' quello effettivo, cosi' si vede cosa sta girando davvero.
        s["nam"] = {{"full", cfg.nam_full},
                    {"slim", cfg.nam_full ? 1.0 : cfg.amp_slim}};
        s["eq"]["on"] = cfg.eq_on;
        s["eq"]["gains"] = cfg.eq_gains;
        // volume = gain globale in dB (volume_db), master_gain = lineare
        // risultante (base * volume * boost): serve ai test e alla diagnostica.
        s["eq"]["volume"] = volume_db.load(std::memory_order_relaxed);
        s["eq"]["input"] = input_trim_db.load(std::memory_order_relaxed);
        s["master_gain"] = master_gain.load(std::memory_order_relaxed);
        s["input_gain"] = input_gain.load(std::memory_order_relaxed);
        // Misuratore di uscita, in dBFS. "level" e' l'RMS dell'ultimo blocco,
        // "peak" il massimo recente con decadimento lento: uniformare i preset
        // significa guardare il peak a parita' di pennata.
        {
            s["meter"] = {
                {"level_db", meter_level_db.load(std::memory_order_relaxed)},
                {"peak_db", meter_peak_db.load(std::memory_order_relaxed)},
            };
        }
        // Interfaccia audio: configurata vs realmente aperta. "fallback" e'
        // vero quando il device configurato non si e' aperto e si sta usando
        // "default"/"hw:XTONE"; "open" falso = motore in modalita' offline.
        s["audio"] = host.value("audio", nlohmann::json{
            {"open", false},
            {"config_device", cfg.device},
            {"error", std::string{}},
        });
        if (looper_ptr != nullptr) {
            s["looper"]["state"] = namzero::LooperSlot::state_name(looper_ptr->state());
            s["looper"]["pos"] = looper_ptr->position_seconds();
            s["looper"]["len"] = looper_ptr->length_seconds();
            s["looper"]["max"] = looper_ptr->max_seconds();
            s["looper"]["armed"] = looper_ptr->armed();
            s["looper"]["autostart"] = looper_ptr->autostart();
            // threshold_db e' il nome usato da comando/UI; nel blocco
            // presets.json la chiave e' looper.autostart_threshold_db.
            s["looper"]["threshold_db"] = looper_ptr->autostart_threshold_db();
            s["looper"]["autostart_threshold_db"] =
                looper_ptr->autostart_threshold_db();
        }
        auto& sl = s["slots"];
        sl["gate"]["on"] = cfg.gate_on;
        sl["gate"]["threshold"] = cfg.gate_threshold_db;
        sl["gate"]["attack"] = cfg.gate_attack_ms;
        sl["gate"]["release"] = cfg.gate_release_ms;
        sl["comp"]["on"] = cfg.comp_on;
        sl["comp"]["threshold"] = cfg.comp_threshold_db;
        sl["comp"]["ratio"] = cfg.comp_ratio;
        sl["comp"]["makeup"] = cfg.comp_makeup_db;
        sl["comp"]["attack"] = cfg.comp_attack_ms;
        sl["comp"]["release"] = cfg.comp_release_ms;
        sl["drive"]["on"] = cfg.drive_on;
        sl["drive"]["type"] = cfg.drive_type;
        sl["drive"]["amount"] = cfg.drive_cur().amount;
        sl["drive"]["tone"] = cfg.drive_cur().tone;
        sl["drive"]["blend"] = cfg.drive_cur().blend;
        sl["drive"]["level"] = cfg.drive_cur().level_db;
        sl["drive"]["mid"] = cfg.drive_cur().mid_db;
        sl["drive"]["low"] = cfg.drive_cur().low_db;
        sl["mod"]["on"] = cfg.mod_on;
        sl["mod"]["type"] = cfg.mod_type;
        sl["mod"]["rate"] = cfg.mod_cur().rate_hz;
        sl["mod"]["depth"] = cfg.mod_cur().depth;
        sl["mod"]["feedback"] = cfg.mod_cur().feedback;
        sl["mod"]["fx_mix"] = cfg.mod_cur().fx_mix;
        sl["mod"]["level"] = cfg.mod_cur().level_db;
        sl["mod"]["position"] = cfg.mod_position;
        sl["filter"]["on"] = cfg.filter_on;
        sl["filter"]["rate"] = cfg.filter_rate_hz;
        sl["filter"]["depth"] = cfg.filter_depth;
        sl["filter"]["q"] = cfg.filter_q;
        sl["filter"]["mix"] = cfg.filter_mix;
        sl["filter"]["low_hz"] = cfg.filter_low_hz;
        sl["filter"]["high_hz"] = cfg.filter_high_hz;
        sl["filter"]["position"] = cfg.filter_position;
        sl["amp"]["on"] = cfg.amp_on;
        sl["amp"]["file"] = cfg.amp_file;
        sl["amp"]["trim"] = cfg.amp_trim_db;
        sl["amp"]["input_db"] = cfg.amp_input_db;
        // Informazione dal file .nam, non dedotta dal nome: con un "amp_cab"
        // la cassa e' gia' nel modello, quindi accendere anche un'IR la
        // applicherebbe due volte. La UI lo mostra e puo' avvisare.
        if (amp_ptr != nullptr) {
            sl["amp"]["gear_type"] = amp_ptr->gear_type();
            const std::string& gt = amp_ptr->gear_type();
            sl["amp"]["has_cab"] = (gt == "amp_cab" || gt == "amp-cab" ||
                                    gt == "full-rig" || gt == "full_rig" ||
                                    gt == "cab");
        }
        sl["ir"]["on"] = cfg.ir_on;
        sl["ir"]["file"] = cfg.ir_file;
        sl["ir"]["output_db"] = cfg.ir_output_db;
        // I tap effettivi (dopo il troncamento al file), non quelli richiesti:
        // una IR piu' corta di 8192 tap non ne ha cosi' tanti, e la manopola
        // deve mostrare quello che il motore sta usando davvero.
        sl["ir"]["taps"] = ir_ptr != nullptr ? ir_ptr->taps() : cfg.ir_taps;
        sl["delay"]["on"] = cfg.delay_on;
        sl["delay"]["mode"] = cfg.delay_mode;
        sl["delay"]["time"] = cfg.delay_cur().time_ms;
        sl["delay"]["feedback"] = cfg.delay_cur().feedback;
        sl["delay"]["mix"] = cfg.delay_cur().mix;
        sl["delay"]["tone"] = cfg.delay_cur().tone;
        sl["reverb"]["on"] = cfg.reverb_on;
        sl["reverb"]["mix"] = cfg.reverb_mix;
        sl["reverb"]["size"] = cfg.reverb_size;
        sl["reverb"]["damp"] = cfg.reverb_damp;
        // Accordatore: lo snapshot contiene il riferimento impostato e quello
        // effettivo (base * 2^(transpose/12)). Se e' spento o non c'e' una nota
        // stabile, note/freq/cents restano neutri: la UI mostra "—".
        {
            const bool on = tuner_on.load(std::memory_order_relaxed);
            const bool muted = tuner_muted.load(std::memory_order_relaxed);
            const double ref = tuner_reference_hz.load(std::memory_order_relaxed);
            const int tr = tuner_transpose.load(std::memory_order_relaxed);
            nlohmann::json& t = s["tuner"];
            t["on"] = on;
            t["muted"] = muted;
            t["reference_hz"] = ref;
            t["transpose"] = tr;
            t["effective_reference_hz"] = namzero::tuner_effective_reference(ref, tr);
            namzero::TunerPitch p;
            {
                std::lock_guard<std::mutex> lk(tuner_mtx);
                p = tuner_reading;
            }
            const auto note = namzero::tuner_note_from_freq(p.freq, ref, tr);
            if (on && p.voiced && note.valid) {
                t["note"] = note.name + std::to_string(note.octave);
                // 0.1 Hz / 0.1 cent: abbastanza fine per l'ago, abbastanza
                // grossolano da non far ballare lo snapshot a ogni campione.
                t["cents"] = std::round(note.cents * 10.0) / 10.0;
                t["freq"] = std::round(p.freq * 10.0) / 10.0;
                t["confidence"] = std::round(p.confidence * 100.0) / 100.0;
            } else {
                t["note"] = "";
                t["cents"] = 0.0;
                t["freq"] = 0.0;
                t["confidence"] = 0.0;
            }
        }
        // Ultimo evento MIDI ricevuto (CC o Program Change): la UI lo usa per
        // il MIDI learn. Il campo e' assente finche' non arriva nulla, cosi'
        // "nessun evento" si distingue da "evento con numero 0". kind dice che
        // tipo di messaggio e' arrivato, num e' il suo numero; il campo
        // storico cc c'e' solo per i CC (vale num), come prima.
        {
            const uint64_t seq = g_midi_seq.load(std::memory_order_relaxed);
            if (seq > 0) {
                const int kind = g_midi_kind.load(std::memory_order_relaxed);
                const int num = g_midi_num.load(std::memory_order_relaxed);
                nlohmann::json last = {
                    {"seq", seq},
                    {"kind", kind == 1 ? "pc" : "cc"},
                    {"num", num},
                    {"value", g_midi_value.load(std::memory_order_relaxed)},
                    {"channel", g_midi_channel.load(std::memory_order_relaxed)},
                };
                // Campo storico della UI: c'e' solo per i CC, dove vale num.
                // Per un PC non esiste un CC a cui corrisponda: meglio
                // ometterlo che far leggere un numero finto.
                if (kind == 0) last["cc"] = num;
                s["midi_last"] = last;
            }
        }
        // Diagnostica MIDI: quanti eventi sono arrivati e l'ultimo che non ha
        // comandato niente. E' la risposta a "il pedale non fa nulla": o non
        // manda niente, o manda un numero diverso da quello configurato.
        s["midi_diag"] = {
            {"events", g_midi_events.load(std::memory_order_relaxed)},
            {"unmatched", g_midi_unmatched.load(std::memory_order_relaxed)},
            {"last_unmatched", g_midi_unmatched_num.load(std::memory_order_relaxed)},
            {"last_unmatched_channel", g_midi_unmatched_channel.load(std::memory_order_relaxed)},
            {"last_unmatched_kind",
             g_midi_unmatched_kind.load(std::memory_order_relaxed) == 1 ? "pc" : "cc"},
        };
        return s.dump();
}

void Engine::handle_command(const std::string& line) {
    [[maybe_unused]] const std::size_t i_gate = w.i_gate;
    [[maybe_unused]] const std::size_t i_comp = w.i_comp;
    [[maybe_unused]] const std::size_t i_filter = w.i_filter;
    [[maybe_unused]] const std::size_t i_drive = w.i_drive;
    [[maybe_unused]] const std::size_t i_mod = w.i_mod;
    [[maybe_unused]] const std::size_t i_amp = w.i_amp;
    [[maybe_unused]] const std::size_t i_ir = w.i_ir;
    [[maybe_unused]] const std::size_t i_delay = w.i_delay;
    [[maybe_unused]] const std::size_t i_reverb = w.i_reverb;
    [[maybe_unused]] const std::size_t i_eq = w.i_eq;
    // Alias dei puntatori della catena: i corpi spostati da main.cpp usano
    // questi nomi, che ora vivono in ChainWiring.
    [[maybe_unused]] GateSlot* const gate_ptr = w.gate;
[[maybe_unused]] CompSlot* const comp_ptr = w.comp;
[[maybe_unused]] ModSlot* const filter_ptr = w.filter;
[[maybe_unused]] DriveSlot* const drive_ptr = w.drive;
[[maybe_unused]] ModSlot* const mod_ptr = w.mod;
[[maybe_unused]] NamSlot* const amp_ptr = w.amp;
[[maybe_unused]] IrSlot* const ir_ptr = w.ir;
[[maybe_unused]] DelaySlot* const delay_slot = w.delay;
[[maybe_unused]] ReverbSlot* const reverb_ptr = w.reverb;
[[maybe_unused]] LooperSlot* const looper_ptr = w.looper;
[[maybe_unused]] EqSlot* const eq_ptr = w.eq;
        nlohmann::json j;
        try {
            j = nlohmann::json::parse(line);
        } catch (...) {
            return;
        }
        if (!j.is_object()) return;  // "null" o simili: niente da fare
        const std::string cmd = j.value("cmd", "");
        if (cmd == "state") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            // Lo stato va a tutti: chi si e' appena collegato (o ha aperto la
            // connessione insieme a un cambio preset) non deve aspettare.
            ctl.broadcast(state_snapshot());
        } else if (cmd == "ping") {
            // Keepalive della connessione SSE: nessuna azione, serve solo a
            // far vedere al motore che il client e' ancora vivo (idle 10 s).
        } else if (cmd == "tuner") {
            // Tre forme indipendenti, combinabili in un solo messaggio:
            // {"on":bool}, {"mute":bool}, {"reference_hz":float} (415..450),
            // {"transpose":int} (-6..+6). Nessun re-exec: l'analisi legge gli
            // atomici al giro successivo e lo snapshot cambia da solo.
            if (j.contains("on")) tuner_on.store(j.value("on", false));
            if (j.contains("mute")) tuner_muted.store(j.value("mute", false));
            if (j.contains("reference_hz")) {
                const double v = std::clamp(j.value("reference_hz",
                            tuner_reference_hz.load(std::memory_order_relaxed)),
                                            namzero::kTunerRefMin,
                                            namzero::kTunerRefMax);
                tuner_reference_hz.store(v, std::memory_order_relaxed);
            }
            if (j.contains("transpose")) {
                const int v = std::clamp(
                    static_cast<int>(std::lround(j.value("transpose", 0.0))),
                    namzero::kTunerTransposeMin, namzero::kTunerTransposeMax);
                tuner_transpose.store(v, std::memory_order_relaxed);
            }
        } else if (cmd == "slot") {
            // Il limite era 10 (array fisso). Ora vale il numero di slot del
            // file: oltre quello si ignora, perche' non c'e' niente da
            // caricare e il motore ri-eseguirebbe per poi non trovare il file.
            const int n = j.value("n", -1);
            if (n >= 0 && n < slot_count_fn_()) {
                pending_preset.store(n);
                current_slot.store(n);
            }
        } else if (cmd == "reload") {
            pending_preset.store(current_slot.load());
        } else if (cmd == "save_options") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            try {
                std::ifstream gin(resolve_data("config/presets.json"));
                if (!gin) throw std::runtime_error("presets.json non leggibile");
                nlohmann::json gj;
                gin >> gj;
                gj["gate"]["threshold_db"] = cfg.gate_threshold_db;
                gj["gate"]["attack_ms"] = cfg.gate_attack_ms;
                gj["gate"]["release_ms"] = cfg.gate_release_ms;
                gj["autoengage"]["threshold"] = midi_cfg.wah_threshold;
                gj["autoengage"]["release_threshold"] = midi_cfg.wah_release_threshold;
                gj["autoengage"]["engage_ms"] = midi_cfg.wah_engage_ms;
                gj["autoengage"]["release_ms"] = midi_cfg.wah_release_ms;
                gj["nam"]["full"] = cfg.nam_full;
                gj["boost"]["on"] = boost_on;
                gj["boost"]["db"] = midi_cfg.boost_db;
                gj["eq"]["on"] = cfg.eq_on;
                gj["eq"]["gains"] = cfg.eq_gains;
                gj["eq"]["volume_db"] = cfg.eq_volume_db;
                gj["eq"]["input_db"] = cfg.eq_input_db;
                // Looper: autostart, soglia e durata massima sono opzioni
                // generali, riscritte come le altre (il valore live vince).
                gj["looper"]["autostart"] = cfg.looper_autostart;
                gj["looper"]["autostart_threshold_db"] =
                    cfg.looper_autostart_threshold_db;
                gj["looper"]["max_seconds"] = cfg.looper_max_seconds;
                // Blocco tuner: solo riferimento e transpose (on/mute non si
                // persistono, vedi il commento all'avvio).
                nlohmann::json tuner_json;
                tuner_json["reference_hz"] =
                    tuner_reference_hz.load(std::memory_order_relaxed);
                tuner_json["transpose"] =
                    tuner_transpose.load(std::memory_order_relaxed);
                gj["tuner"] = tuner_json;
                // Interfaccia audio: la config live (non il fallback usato).
                gj["audio"] = audio_json(cfg);
                std::ofstream gout(resolve_data("config/presets.json"));
                if (!gout) throw std::runtime_error("presets.json non scrivibile");
                gout << gj.dump(2) << '\n';
                if (!gout) throw std::runtime_error("scrittura fallita");
                std::printf("  opzioni generali salvate\n");
            } catch (const std::exception& e) {
                std::printf("  opzioni: %s\n", e.what());
            }
            std::fflush(stdout);
        } else if (cmd == "save") {
            std::string e;
            if (save_preset(preset_path, cfg, e, w.amp_gear)) {
                std::printf("  preset salvato: %s\n", preset_path.c_str());
            } else {
                std::printf("  save: %s\n", e.c_str());
            }
            std::fflush(stdout);
        } else if (cmd == "rename") {
            std::string name = j.value("name", "");
            std::string clean;
            for (char ch : name) {
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
                    clean += ch;
                } else if (ch == ' ') {
                    clean += '_';
                }
            }
            if (clean.empty() || preset_path.empty()) {
                std::printf("  rename: nome non valido\n");
                std::fflush(stdout);
                return;
            }
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const std::string old_path = preset_path;
            const std::string old_name = old_path.substr(old_path.find_last_of('/') + 1);
            const std::string new_path =
                resolve_data("config/presets/") + clean + ".json";
            std::ifstream exists(new_path);
            if (exists.good()) {
                std::printf("  rename: %s esiste gia'\n", new_path.c_str());
                std::fflush(stdout);
                return;
            }
            if (std::rename(old_path.c_str(), new_path.c_str()) != 0) {
                std::printf("  rename: errore nel rinominare il file\n");
                std::fflush(stdout);
                return;
            }
            preset_path = new_path;
            try {
                std::ifstream gin(resolve_data("config/presets.json"));
                nlohmann::json pj;
                gin >> pj;
                for (auto& slot : pj["slots"]) {
                    if (slot.is_string()) {
                        const std::string v = slot.get<std::string>();
                        if (v.size() >= old_name.size() &&
                            v.compare(v.size() - old_name.size(), old_name.size(), old_name) == 0) {
                            slot = "presets/" + clean + ".json";
                        }
                    }
                }
                std::ofstream gout(resolve_data("config/presets.json"));
                gout << pj.dump(2) << '\n';
            } catch (...) {
                std::printf("  rename: presets.json non aggiornato\n");
            }
            std::printf("  rename: %s -> %s\n", old_path.c_str(), new_path.c_str());
            std::fflush(stdout);
        } else if (cmd == "file") {
            const std::string fslot = j.value("slot", "");
            std::string file = j.value("file", "");
            if (file.empty()) return;
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            std::string e;
            if (fslot == "amp") {
                // Il nome senza / va nel suo directory; un percorso relativo
                // si risolve contro la root dati (la cwd non e' nostra nel
                // plugin, e nel standalone root="." e' la cwd com'era prima).
                if (file.find('/') == std::string::npos) file = "models/" + file;
                if (!file.empty() && file[0] != '/') file = resolve_data(file);
                namzero::NamSlot probe;  // valida PRIMA di salvare
                // Con "Run A2 Full" la validazione deve usare la stessa
                // taglia che usera' il motore, non lo slim del preset.
                if (!probe.load(file, cfg.nam_full ? 1.0 : cfg.amp_slim, e)) {
                    std::printf("  file amp: %s\n", e.c_str());
                    std::fflush(stdout);
                    return;
                }
                cfg.amp_file = file;
            } else if (fslot == "ir") {
                if (file.find('/') == std::string::npos) file = "irs/" + file;
                if (!file.empty() && file[0] != '/') file = resolve_data(file);
                namzero::IrSlot probe;
                if (!probe.load(file, cfg.ir_taps, e)) {
                    std::printf("  file ir: %s\n", e.c_str());
                    std::fflush(stdout);
                    return;
                }
                cfg.ir_file = file;
            } else {
                return;
            }
            save_preset(preset_path, cfg, e, w.amp_gear);  // persiste la scelta solo se valida
            pending_preset.store(current_slot.load());  // ricarica con il nuovo file
        } else if (cmd == "defaults") {
            const std::string slot = j.value("slot", "");
            Config d;  // default compilati
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "gate") {
                cfg.gate_on = d.gate_on;
                cfg.gate_threshold_db = d.gate_threshold_db;
                cfg.gate_attack_ms = d.gate_attack_ms;
                cfg.gate_release_ms = d.gate_release_ms;
                gate_ptr->set_threshold_db(static_cast<float>(cfg.gate_threshold_db));
                gate_ptr->set_attack_ms(static_cast<float>(cfg.gate_attack_ms));
                gate_ptr->set_release_ms(static_cast<float>(cfg.gate_release_ms));
                if (i_gate != kNoSlot) set_enabled_on_active(i_gate, cfg.gate_on);
            } else if (slot == "comp") {
                cfg.comp_on = d.comp_on;
                cfg.comp_threshold_db = d.comp_threshold_db;
                cfg.comp_ratio = d.comp_ratio;
                cfg.comp_attack_ms = d.comp_attack_ms;
                cfg.comp_release_ms = d.comp_release_ms;
                cfg.comp_makeup_db = d.comp_makeup_db;
                comp_ptr->set_threshold_db(static_cast<float>(cfg.comp_threshold_db));
                comp_ptr->set_ratio(static_cast<float>(cfg.comp_ratio));
                comp_ptr->set_attack_ms(static_cast<float>(cfg.comp_attack_ms));
                comp_ptr->set_release_ms(static_cast<float>(cfg.comp_release_ms));
                comp_ptr->set_makeup_db(static_cast<float>(cfg.comp_makeup_db));
                if (i_comp != kNoSlot) set_enabled_on_active(i_comp, cfg.comp_on);
            } else if (slot == "drive") {
                // Il ↺ resetta il tipo attivo, quello i cui parametri sono a
                // schermo. Gli altri set restano: non si vedono, e cambiarli di
                // nascosto sarebbe peggio che non resettarli. Tipo e on/off non
                // si toccano.
                const std::size_t i = cfg.drive_cur_index();
                cfg.drive_params[i] = namzero::kDriveParamsDefaults[i];
                push_drive_params();
                run_leds();
            } else if (slot == "mod") {
                const std::size_t i = cfg.mod_cur_index();
                cfg.mod_params[i] = namzero::kModParamsDefaults[i];
                // mod_position non si ripristina: e' la posizione nella catena,
                // non un parametro dell'effetto (e cambiarla richiede un reload).
                push_mod_params();
                run_leds();
            } else if (slot == "filter") {
                cfg.filter_rate_hz = d.filter_rate_hz;
                cfg.filter_depth = d.filter_depth;
                cfg.filter_q = d.filter_q;
                cfg.filter_mix = d.filter_mix;
                cfg.filter_low_hz = d.filter_low_hz;
                cfg.filter_high_hz = d.filter_high_hz;
                cfg.filter_position = d.filter_position;
                filter_ptr->set_type(namzero::ModSlot::Type::kWah);
                filter_ptr->set_rate_hz(static_cast<float>(cfg.filter_rate_hz));
                filter_ptr->set_depth(static_cast<float>(cfg.filter_depth));
                filter_ptr->set_wah_q(static_cast<float>(cfg.filter_q));
                filter_ptr->set_wah_mix(static_cast<float>(cfg.filter_mix));
                filter_ptr->set_wah_low_hz(static_cast<float>(cfg.filter_low_hz));
                filter_ptr->set_wah_high_hz(static_cast<float>(cfg.filter_high_hz));
                filter_ptr->set_position(static_cast<float>(cfg.filter_position));
                // filter_on resta com'e': lo comandano l'espressione e il MIDI,
                // non l'editor dei parametri.
            } else if (slot == "amp") {
                cfg.amp_on = d.amp_on;
                cfg.amp_trim_db = d.amp_trim_db;
                cfg.amp_input_db = d.amp_input_db;
                if (amp_ptr != nullptr) {
                    amp_ptr->set_output_db(cfg.amp_trim_db);
                    amp_ptr->set_input_db(cfg.amp_input_db);
                }
                if (i_amp != kNoSlot) set_enabled_on_active(i_amp, cfg.amp_on);
            } else if (slot == "ir") {
                cfg.ir_on = d.ir_on;
                cfg.ir_output_db = d.ir_output_db;
                if (ir_ptr != nullptr) ir_ptr->set_output_db(cfg.ir_output_db);
                if (i_ir != kNoSlot) set_enabled_on_active(i_ir, cfg.ir_on);
            } else if (slot == "delay") {
                const std::size_t i = cfg.delay_cur_index();
                cfg.delay_params[i] = namzero::kDelayParamsDefaults[i];
                push_delay_params();
            } else if (slot == "reverb") {
                cfg.reverb_on = d.reverb_on;
                cfg.reverb_mix = d.reverb_mix;
                cfg.reverb_size = d.reverb_size;
                cfg.reverb_damp = d.reverb_damp;
                reverb_ptr->set_wet(static_cast<float>(cfg.reverb_mix));
                reverb_ptr->set_room_size(static_cast<float>(cfg.reverb_size));
                reverb_ptr->set_damp(static_cast<float>(cfg.reverb_damp));
                if (i_reverb != kNoSlot) set_enabled_on_active(i_reverb, cfg.reverb_on);
            } else if (slot == "boost") {
                namzero::MidiConfig dm;
                midi_cfg.boost_db = dm.boost_db;
                update_master();
            } else if (slot == "eq") {
                cfg.eq_on = d.eq_on;
                cfg.eq_gains = d.eq_gains;
                cfg.eq_volume_db = d.eq_volume_db;
                cfg.eq_input_db = d.eq_input_db;
                volume_db.store(static_cast<float>(cfg.eq_volume_db),
                                std::memory_order_relaxed);
                for (std::size_t i = 0; i < cfg.eq_gains.size(); ++i) {
                    eq_ptr->set_gain(static_cast<int>(i), static_cast<float>(cfg.eq_gains[i]));
                }
                set_enabled_on_active(i_eq, cfg.eq_on);
                update_master();
                update_input_trim();
            }
        } else if (cmd == "looper") {
            const std::string action = j.value("action", "");
            if (looper_ptr != nullptr) {
                if (action == "toggle") looper_ptr->command(namzero::LooperSlot::Command::kToggle);
                else if (action == "stop") looper_ptr->command(namzero::LooperSlot::Command::kStop);
                else if (action == "clear") looper_ptr->command(namzero::LooperSlot::Command::kClear);
                // Opzioni globali dell'autostart: si applicano subito allo slot
                // e restano in cfg per "Salva opzioni"/tasto s.
                if (j.contains("autostart")) {
                    if (!j["autostart"].is_boolean()) {
                        std::printf("  looper: autostart deve essere true/false\n");
                    } else {
                        const bool v = j["autostart"].get<bool>();
                        {
                            std::lock_guard<std::mutex> lk(ctrl_mtx);
                            cfg.looper_autostart = v;
                        }
                        looper_ptr->set_autostart(v);
                        std::printf("  looper: autostart %s\n", v ? "on" : "off");
                    }
                }
                // threshold_db e' il nome "live" della stessa soglia: la UI e i
                // test usano questo, il file presets.json usa
                // looper.autostart_threshold_db (accettato come alias). Se
                // arrivano entrambi vince threshold_db.
                const char* thr_key = nullptr;
                if (j.contains("threshold_db")) {
                    thr_key = "threshold_db";
                } else if (j.contains("autostart_threshold_db")) {
                    thr_key = "autostart_threshold_db";
                }
                if (thr_key != nullptr) {
                    if (!j[thr_key].is_number()) {
                        std::printf("  looper: %s deve essere un numero\n", thr_key);
                    } else {
                        const double raw = j[thr_key].get<double>();
                        double v = namzero::LooperSlot::kDefaultAutostartThresholdDb;
                        if (std::isfinite(raw)) {
                            v = std::clamp(raw,
                                           namzero::LooperSlot::kAutostartThresholdMinDb,
                                           namzero::LooperSlot::kAutostartThresholdMaxDb);
                        }
                        {
                            std::lock_guard<std::mutex> lk(ctrl_mtx);
                            cfg.looper_autostart_threshold_db = v;
                        }
                        looper_ptr->set_autostart_threshold_db(v);
                        std::printf("  looper: soglia autostart %.1f dBFS\n", v);
                    }
                }
                std::fflush(stdout);
            }
        } else if (cmd == "autoengage") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const std::string key = j.value("key", "");
            const double v = j.value("value", 0.0);
            if (key == "threshold") midi_cfg.wah_threshold = v;
            else if (key == "release_threshold") midi_cfg.wah_release_threshold = v;
            else if (key == "engage_ms") midi_cfg.wah_engage_ms = static_cast<int>(v);
            else if (key == "release_ms") midi_cfg.wah_release_ms = static_cast<int>(v);
            ae_rev.fetch_add(1, std::memory_order_relaxed);
        } else if (cmd == "boost") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            boost_on = j.value("on", boost_on);
            update_master();
            run_leds();
        } else if (cmd == "eq") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            // Tre forme: {"cmd":"eq","on":bool}, {"cmd":"eq","band":0..4,
            // "gain":db} e {"cmd":"eq","volume":db}. Nessuna fa re-exec: lo
            // slot e' sempre in catena e i guadagni sono atomici.
            if (j.contains("on")) {
                cfg.eq_on = j.value("on", cfg.eq_on);
                set_enabled_on_active(i_eq, cfg.eq_on);
            }
            if (j.contains("band")) {
                const int band = j.value("band", -1);
                if (band >= 0 && band < namzero::EqSlot::kBandCount) {
                    const double gain = std::clamp(
                        j.value("gain", cfg.eq_gains[static_cast<std::size_t>(band)]),
                        static_cast<double>(namzero::EqSlot::kMinDb),
                        static_cast<double>(namzero::EqSlot::kMaxDb));
                    cfg.eq_gains[static_cast<std::size_t>(band)] = gain;
                    eq_ptr->set_gain(band, static_cast<float>(gain));
                }
            }
            // Terza forma: {"cmd":"eq","volume":dB}. Volume globale: clamp
            // -24..+24 e gain master ricalcolato subito (anche a EQ spento).
            if (j.contains("volume")) {
                const double vol = std::clamp(
                    j.value("volume", cfg.eq_volume_db), kVolumeMinDb, kVolumeMaxDb);
                cfg.eq_volume_db = vol;
                volume_db.store(static_cast<float>(vol), std::memory_order_relaxed);
                update_master();
            }
            // Quarta forma: {"cmd":"eq","input":dB} (alias input_db). Input
            // trim globale: clamp -24..+24 e guadagno d'ingresso aggiornato.
            if (j.contains("input") || j.contains("input_db")) {
                const char* key = j.contains("input") ? "input" : "input_db";
                const double in = std::clamp(
                    j.value(key, cfg.eq_input_db),
                    kInputTrimMinDb, kInputTrimMaxDb);
                cfg.eq_input_db = in;
                update_input_trim();
            }
        } else if (cmd == "set") {
            const std::string slot = j.value("slot", "");
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "mod") {
                if (j.contains("type")) {
                    const std::string type = j["type"].get<std::string>();
                    if (namzero::mod_type_index(type) >= 0) {
                        cfg.mod_type = type;
                        mod_ptr->set_type(mod_type_enum(namzero::mod_type_index(cfg.mod_type)));
                        // Il tipo scelto porta i suoi parametri (non quelli
                        // dell'effetto che si stava usando).
                        push_mod_params();
                    } else {
                        std::printf("  mod: tipo \"%s\" non valido (", type.c_str());
                        for (std::size_t i = 0; i < namzero::kModTypeCount; ++i) {
                            std::printf("%s%s", i == 0 ? "" : "/",
                                        namzero::kModTypeNames[i]);
                        }
                        std::printf(")\n");
                        std::fflush(stdout);
                    }
                }
                // La posizione nella catena si applica solo ricaricando: si
                // salva il preset e si chiede il re-exec, come il comando file.
                if (j.contains("position")) {
                    const std::string position = j["position"].get<std::string>();
                    if (position != "pre_amp" && position != "post_ir") {
                        std::printf("  mod: posizione \"%s\" non valida (pre_amp/post_ir)\n",
                                    position.c_str());
                        std::fflush(stdout);
                    } else if (position != cfg.mod_position) {
                        cfg.mod_position = position;
                        std::string e;
                        if (!preset_path.empty() && save_preset(preset_path, cfg, e, w.amp_gear)) {
                            std::printf("  mod: posizione %s, ricarico il preset\n",
                                        position.c_str());
                            std::fflush(stdout);
                            pending_preset.store(current_slot.load());
                        } else {
                            std::printf("  mod: posizione %s non salvata (%s)\n",
                                        position.c_str(),
                                        preset_path.empty() ? "nessun preset" : e.c_str());
                            std::fflush(stdout);
                        }
                    }
                }
                cfg.mod_on = j.value("on", cfg.mod_on);
                if (i_mod != kNoSlot) set_enabled_on_active(i_mod, cfg.mod_on);
                run_leds();
            } else if (slot == "drive") {
                if (j.contains("type")) {
                    cfg.drive_type = j["type"].get<std::string>();
                    drive_ptr->set_type(drive_type_enum(namzero::drive_type_index(cfg.drive_type)));
                    push_drive_params();
                }
                cfg.drive_on = j.value("on", cfg.drive_on);
                if (i_drive != kNoSlot) set_enabled_on_active(i_drive, cfg.drive_on);
                run_leds();
            } else if (slot == "gate") {
                cfg.gate_on = j.value("on", cfg.gate_on);
                if (i_gate != kNoSlot) set_enabled_on_active(i_gate, cfg.gate_on);
            } else if (slot == "comp") {
                cfg.comp_on = j.value("on", cfg.comp_on);
                if (i_comp != kNoSlot) set_enabled_on_active(i_comp, cfg.comp_on);
            } else if (slot == "amp") {
                cfg.amp_on = j.value("on", cfg.amp_on);
                if (i_amp != kNoSlot) set_enabled_on_active(i_amp, cfg.amp_on);
            } else if (slot == "ir") {
                cfg.ir_on = j.value("on", cfg.ir_on);
                if (i_ir != kNoSlot) set_enabled_on_active(i_ir, cfg.ir_on);
            } else if (slot == "reverb") {
                cfg.reverb_on = j.value("on", cfg.reverb_on);
                if (i_reverb != kNoSlot) set_enabled_on_active(i_reverb, cfg.reverb_on);
            } else if (slot == "delay") {
                if (j.contains("mode")) {
                    cfg.delay_mode = j["mode"].get<std::string>();
                    delay_slot->set_mode(delay_mode_enum(namzero::delay_mode_index(cfg.delay_mode)));
                    push_delay_params();
                }
                cfg.delay_on = j.value("on", cfg.delay_on);
                if (i_delay != kNoSlot) set_enabled_on_active(i_delay, cfg.delay_on);
            }
            // Un solo punto, fuori dai singoli casi: prima solo mod e drive
            // aggiornavano i LED, quindi accendendo il delay dalla UI il LED
            // restava spento. I LED riflettono lo stato degli slot, e questo
            // comando e' l'unica strada con cui la UI li cambia.
            run_leds();
        } else if (cmd == "param") {
            const std::string slot = j.value("slot", "");
            const std::string key = j.value("key", "");
            // Il valore puo' essere numerico (manopole) o stringa (type del
            // filter): si legge solo se e' un numero, cosi' nlohmann non lancia.
            const double v = (j.contains("value") && j["value"].is_number())
                                 ? j["value"].get<double>()
                                 : 0.0;
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "boost") {
                // Il boost non e' uno slot della catena: e' un guadagno del
                // master. Il parametro arriva dalla manopola della web UI.
                if (key == "db") {
                    midi_cfg.boost_db = std::clamp(v, 0.0, 24.0);
                    update_master();
                }
            } else if (slot == "gate") {
                if (key == "threshold") { cfg.gate_threshold_db = v; gate_ptr->set_threshold_db(static_cast<float>(v)); }
                else if (key == "attack") { cfg.gate_attack_ms = v; gate_ptr->set_attack_ms(static_cast<float>(v)); }
                else if (key == "release") { cfg.gate_release_ms = v; gate_ptr->set_release_ms(static_cast<float>(v)); }
            } else if (slot == "comp") {
                if (key == "threshold") { cfg.comp_threshold_db = v; comp_ptr->set_threshold_db(static_cast<float>(v)); }
                else if (key == "ratio") { cfg.comp_ratio = v; comp_ptr->set_ratio(static_cast<float>(v)); }
                else if (key == "makeup") { cfg.comp_makeup_db = v; comp_ptr->set_makeup_db(static_cast<float>(v)); }
                else if (key == "attack") { cfg.comp_attack_ms = v; comp_ptr->set_attack_ms(static_cast<float>(v)); }
                else if (key == "release") { cfg.comp_release_ms = v; comp_ptr->set_release_ms(static_cast<float>(v)); }
            } else if (slot == "drive") {
                if (key == "amount") { cfg.drive_cur().amount = v; drive_ptr->set_drive(static_cast<float>(v)); }
                else if (key == "tone") { cfg.drive_cur().tone = v; drive_ptr->set_tone(static_cast<float>(v)); }
                else if (key == "blend") { cfg.drive_cur().blend = v; drive_ptr->set_blend(static_cast<float>(v)); }
                else if (key == "level") { cfg.drive_cur().level_db = v; drive_ptr->set_level_db(static_cast<float>(v)); }
                else if (key == "mid") { cfg.drive_cur().mid_db = v; drive_ptr->set_mid_db(static_cast<float>(v)); }
                else if (key == "low") { cfg.drive_cur().low_db = v; drive_ptr->set_low_db(static_cast<float>(v)); }
            } else if (slot == "mod") {
                if (key == "rate") { cfg.mod_cur().rate_hz = v; mod_ptr->set_rate_hz(static_cast<float>(v)); }
                else if (key == "depth") { cfg.mod_cur().depth = v; mod_ptr->set_depth(static_cast<float>(v)); }
                else if (key == "feedback") { cfg.mod_cur().feedback = v; mod_ptr->set_feedback(static_cast<float>(v)); }
                else if (key == "fx_mix") { cfg.mod_cur().fx_mix = v; mod_ptr->set_fx_mix(static_cast<float>(v)); }
                else if (key == "level") {
                    cfg.mod_cur().level_db = std::clamp(v, -24.0, 24.0);
                    mod_ptr->set_level_db(static_cast<float>(cfg.mod_cur().level_db));
                }
            } else if (slot == "filter") {
                if (key == "rate") { cfg.filter_rate_hz = v; filter_ptr->set_rate_hz(static_cast<float>(v)); }
                else if (key == "depth") { cfg.filter_depth = v; filter_ptr->set_depth(static_cast<float>(v)); }
                else if (key == "q") { cfg.filter_q = v; filter_ptr->set_wah_q(static_cast<float>(v)); }
                else if (key == "mix") {
                    cfg.filter_mix = std::clamp(v, 0.0, 1.0);
                    filter_ptr->set_wah_mix(static_cast<float>(cfg.filter_mix));
                }
                else if (key == "low_hz") { cfg.filter_low_hz = v; filter_ptr->set_wah_low_hz(static_cast<float>(v)); }
                else if (key == "high_hz") { cfg.filter_high_hz = v; filter_ptr->set_wah_high_hz(static_cast<float>(v)); }
                else if (key == "position") { cfg.filter_position = v; filter_ptr->set_position(static_cast<float>(v)); }
            } else if (slot == "amp") {
                // amp_ptr e' null quando il modello non si e' caricato (slot in
                // bypass): i valori vanno comunque salvati nella config, ma non
                // c'e' uno slot a cui applicarli.
                if (key == "trim" || key == "output_db") {
                    cfg.amp_trim_db = v;
                    if (amp_ptr != nullptr) amp_ptr->set_output_db(v);
                } else if (key == "input_db") {
                    cfg.amp_input_db = v;
                    if (amp_ptr != nullptr) amp_ptr->set_input_db(v);
                } else {
                    unknown_param(slot, key);
                }
            } else if (slot == "ir") {
                if (key == "output_db") {
                    cfg.ir_output_db = v;
                    if (ir_ptr != nullptr) ir_ptr->set_output_db(v);
                } else if (key == "taps") {
                    // I tap cambiano la lunghezza del convolutore, quindi il
                    // filtro va ricostruito: non e' un parametro applicabile
                    // a caldo come il volume. Ricostruirlo mentre il thread
                    // audio processa sarebbe una corsa, e il costo (FFT e
                    // allocazioni) non puo' stare nel loop.
                    //
                    // Si salva e si ri-esegue, come per il cambio di file IR:
                    // il processo nuovo carica la IR con la nuova lunghezza.
                    // La UI manda questo valore solo al rilascio della
                    // manopola, non durante il trascinamento, altrimenti
                    // sarebbe un re-exec ogni 60 ms.
                    const unsigned taps = static_cast<unsigned>(
                        std::clamp(v, 64.0, 8192.0));
                    cfg.ir_taps = taps;
                    // Fuori dal lock: save_preset e il re-exec non vanno fatti
                    // mentre si tiene ctrl_mtx (il processo nuovo lo ricrea).
                    pending_reload_after_save.store(true);
                } else {
                    unknown_param(slot, key);
                }
            } else if (slot == "delay") {
                if (key == "time") { cfg.delay_cur().time_ms = v; delay_slot->set_time_ms(static_cast<float>(v)); }
                else if (key == "feedback") { cfg.delay_cur().feedback = v; delay_slot->set_feedback(static_cast<float>(v)); }
                else if (key == "mix") { cfg.delay_cur().mix = v; delay_slot->set_mix(static_cast<float>(v)); }
                else if (key == "tone") { cfg.delay_cur().tone = v; delay_slot->set_tone(static_cast<float>(v)); }
            } else if (slot == "reverb") {
                if (key == "mix") { cfg.reverb_mix = v; reverb_ptr->set_wet(static_cast<float>(v)); }
                else if (key == "size") { cfg.reverb_size = v; reverb_ptr->set_room_size(static_cast<float>(v)); }
                else if (key == "damp") { cfg.reverb_damp = v; reverb_ptr->set_damp(static_cast<float>(v)); }
                else unknown_param(slot, key);
            } else {
                unknown_param(slot, key);
            }
        } else {
            // Comando che il motore non conosce: prima veniva ignorato in
            // silenzio, e un refuso della UI sembrava un comando che non aveva
            // effetto. Con la deduplica sul messaggio (sotto) non si riempie il
            // journal se la UI lo ripete.
            log_unknown("comando sconosciuto: \"" + cmd + "\"");
        }
        // Dopo il rilascio di ctrl_mtx (il lock del ramo param e' locale): i
        // parametri che richiedono di ricostruire uno slot si applicano qui.
        if (pending_reload_after_save.exchange(false)) {
            std::string e;
            {
                // Il lock e' per save_preset (legge cfg e w.amp_gear), non per il
                // re-exec: pending_preset lo legge il thread principale.
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                save_preset(preset_path, cfg, e, w.amp_gear);
            }
            pending_preset.store(current_slot.load());
        }
    }

void Engine::start_ctl_loop() {
    ctl_stop_.store(false, std::memory_order_relaxed);
    ctl_thread_ = std::thread([this]() {
        std::string last;
        std::uint64_t seen_clients = 0;
        while (!ctl_stop_.load()) {
            std::vector<namzero::CtlLine> lines;
            ctl.poll(lines);
            for (const auto& in : lines) {
                try {
                    handle_command(in.line);
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "ctl: %s\n", e.what());
                }
            }
            std::string snap;
            {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                snap = state_snapshot();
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
}

void Engine::stop_ctl() {
    ctl_stop_.store(true, std::memory_order_relaxed);
    if (ctl_thread_.joinable()) ctl_thread_.join();
    ctl.close();
}

int Engine::self_pid() {
#if !defined(_WIN32)
    return static_cast<int>(::getpid());
#else
    return static_cast<int>(::GetCurrentProcessId());
#endif
}

namespace {

// Abilitazioni iniziali di una catena appena costruita: la stessa serie che
// faceva il costruttore del wrapper (e main.cpp a startup). Si applica
// PRIMA dell'installazione, quando la catena non e' ancora visibile al
// thread audio.
void apply_enables(Chain& chain, const Config& cfg, const ChainWiring& w) {
    // Si applica alla catena NUOVA passata, prima che sia visibile al thread
    // audio: NON al swap corrente (questo e' il figlio di E6).
    chain.set_enabled(w.i_gate, cfg.gate_on);
    chain.set_enabled(w.i_comp, cfg.comp_on);
    chain.set_enabled(w.i_filter, false);  // il filter parte mai acceso
    chain.set_enabled(w.i_amp, w.has_amp);
    chain.set_enabled(w.i_drive, cfg.drive_on);
    if (w.i_mod != kNoSlot) chain.set_enabled(w.i_mod, cfg.mod_on);
    if (w.i_ir != kNoSlot) chain.set_enabled(w.i_ir, cfg.ir_on);
    chain.set_enabled(w.i_delay, cfg.delay_on);
    chain.set_enabled(w.i_reverb, cfg.reverb_on);
    chain.set_enabled(w.i_eq, cfg.eq_on);
}

}  // namespace

void Engine::apply_globals_from_file() {
    // Le opzioni generali vivono in presets.json: stesso file, stessa
    // precedenza del standalone (il valore del file vince sui default; i
    // valori scritti male si avvisano e si usano i default). Il percorso e'
    // risolto con la root dati (nel plugin la cwd non e' nostra).
    const std::string path = resolve_data("config/presets.json");
    nlohmann::json j;
    {
        std::ifstream in(path);
        if (!in) return;
        try {
            in >> j;
        } catch (...) {
            return;  // il JSON rotto e' gia' segnalato dal caricamento slot
        }
    }
    if (!j.is_object()) return;

    // Gate globale
    if (j.contains("gate") && j["gate"].is_object()) {
        const auto& g = j["gate"];
        cfg.gate_threshold_db = get_num(g, "threshold_db", cfg.gate_threshold_db);
        cfg.gate_attack_ms = get_num(g, "attack_ms", cfg.gate_attack_ms);
        cfg.gate_release_ms = get_num(g, "release_ms", cfg.gate_release_ms);
    }
    // Boost (e la sua db)
    if (j.contains("boost") && j["boost"].is_object()) {
        const auto& b = j["boost"];
        boost_on = b.value("on", boost_on);
        midi_cfg.boost_db = b.value("db", midi_cfg.boost_db);
    }
    // Auto-engage del wah
    if (j.contains("autoengage") && j["autoengage"].is_object()) {
        const auto& a = j["autoengage"];
        midi_cfg.wah_threshold = get_num(a, "threshold", midi_cfg.wah_threshold);
        midi_cfg.wah_release_threshold =
            get_num(a, "release_threshold", midi_cfg.wah_release_threshold);
        midi_cfg.wah_engage_ms = static_cast<int>(
            get_num(a, "engage_ms", midi_cfg.wah_engage_ms));
        midi_cfg.wah_release_ms = static_cast<int>(
            get_num(a, "release_ms", midi_cfg.wah_release_ms));
        if (a.contains("invert") && a["invert"].is_boolean()) {
            midi_cfg.wah_invert = a["invert"].get<bool>();
        }
        ae_rev.fetch_add(1, std::memory_order_relaxed);
    }
    // "Run A2 Full": opzione generale, vince sullo slim del preset.
    if (j.contains("nam") && j["nam"].is_object()) {
        const auto& n = j["nam"];
        if (n.contains("full") && n["full"].is_boolean()) {
            cfg.nam_full = n["full"].get<bool>();
        }
    }
    // EQ globale
    if (j.contains("eq") && j["eq"].is_object()) {
        const auto& eq = j["eq"];
        cfg.eq_on = get_bool(eq, "on", cfg.eq_on);
        cfg.eq_volume_db = std::clamp(get_num(eq, "volume_db", cfg.eq_volume_db),
                                      kVolumeMinDb, kVolumeMaxDb);
        cfg.eq_input_db = std::clamp(
            get_num(eq, eq.contains("input_db") ? "input_db" : "input_trim_db",
                    cfg.eq_input_db),
            kInputTrimMinDb, kInputTrimMaxDb);
        if (eq.contains("gains") && eq["gains"].is_array()) {
            for (std::size_t i = 0; i < cfg.eq_gains.size() && i < eq["gains"].size(); ++i) {
                if (eq["gains"][i].is_number()) {
                    cfg.eq_gains[i] = std::clamp(
                        eq["gains"][i].get<double>(),
                        static_cast<double>(EqSlot::kMinDb),
                        static_cast<double>(EqSlot::kMaxDb));
                }
            }
        }
    }
    volume_db.store(static_cast<float>(cfg.eq_volume_db),
                    std::memory_order_relaxed);
    update_input_trim();
    // Accordatore: solo riferimento e transpose (on/mute non si persistono).
    if (j.contains("tuner") && j["tuner"].is_object()) {
        const auto& t = j["tuner"];
        if (t.contains("reference_hz") && t["reference_hz"].is_number()) {
            tuner_reference_hz.store(
                std::clamp(t["reference_hz"].get<double>(), kTunerRefMin,
                           kTunerRefMax),
                std::memory_order_relaxed);
        }
        if (t.contains("transpose") && t["transpose"].is_number()) {
            tuner_transpose.store(
                std::clamp(static_cast<int>(std::lround(t["transpose"].get<double>())),
                           kTunerTransposeMin, kTunerTransposeMax),
                std::memory_order_relaxed);
        }
    }
    // Looper: autostart, soglia, durata massima.
    if (j.contains("looper") && j["looper"].is_object()) {
        const auto& l = j["looper"];
        if (l.contains("autostart") && l["autostart"].is_boolean()) {
            cfg.looper_autostart = l["autostart"].get<bool>();
        }
        if (l.contains("autostart_threshold_db") &&
            l["autostart_threshold_db"].is_number()) {
            cfg.looper_autostart_threshold_db = std::clamp(
                l["autostart_threshold_db"].get<double>(),
                LooperSlot::kAutostartThresholdMinDb,
                LooperSlot::kAutostartThresholdMaxDb);
        }
        if (l.contains("max_seconds") && l["max_seconds"].is_number()) {
            cfg.looper_max_seconds = std::max(
                1.0, l["max_seconds"].get<double>());
        }
    }
}

void Engine::prepare_for(double sample_rate, std::size_t max_frames) {
    current_rate_ = sample_rate;
    current_max_frames_ = max_frames;
    swap_.set_fade(static_cast<std::size_t>(sample_rate * 0.025));  // 25 ms
    scratch_in_.assign(max_frames * 2, 0.0f);
    scratch_old_.assign(max_frames * 2, 0.0f);

    auto next = std::make_unique<Chain>();
    std::string err;
    ChainWiring nw;
    build_chain(cfg, *next, nw, err, data_root_);
    next->prepare(sample_rate, max_frames);
    apply_enables(*next, cfg, nw);
    w = nw;
    swap_.install_immediate(std::move(next));
    volume_db.store(static_cast<float>(cfg.eq_volume_db),
                    std::memory_order_relaxed);
    update_input_trim();
    base_master_ = static_cast<float>(std::pow(10.0, cfg.gain_db / 20.0));
    update_master();
    if (chain_changed_) chain_changed_();
}

void Engine::process_chain(float* interleaved, std::size_t frames) {
    Chain* started_old = swap_.audio_promote();
    Chain* cur = swap_.audio_current();
    if (cur == nullptr) {
        // Nessuna catena installata (non dovrebbe: prepare_for prima del
        // primo blocco). Silenzio esplicito invece di memoria random.
        std::fill(interleaved, interleaved + frames * 2, 0.0f);
        return;
    }
    if (!swap_.fade_active() && started_old == nullptr) {
        cur->process(interleaved, frames);
        return;
    }
    // In transizione: la vecchia va nutrita con l'input ORIGINALE, quindi si
    // copia l'input prima che la catena nuova lo sovrascriva.
    Chain* old = started_old != nullptr ? started_old : swap_.audio_old();
    if (old == nullptr) {
        cur->process(interleaved, frames);
        return;
    }
    if (frames * 2 > scratch_in_.size()) {
        // Blocco piu' grande del prepare: si ripiega sul massimo preparato
        // (mai allocare qui). Non dovrebbe capitare.
        frames = scratch_in_.size() / 2;
    }
    std::copy(interleaved, interleaved + frames * 2, scratch_in_.begin());
    cur->process(interleaved, frames);          // il nuovo scrive in loco
    std::copy(scratch_in_.begin(), scratch_in_.begin() + static_cast<long>(frames * 2),
              scratch_old_.begin());
    old->process(scratch_old_.data(), frames);  // la vecchia sul buffer suo

    // Rampa lineare 0->1 sul nuovo: stessa pendenza del bypass degli slot.
    const std::size_t len = swap_.fade_len();
    std::size_t pos = swap_.fade_pos();
    for (std::size_t i = 0; i < frames * 2; ++i) {
        const float g = static_cast<float>(pos) / static_cast<float>(len);
        interleaved[i] = interleaved[i] * g + scratch_old_[i] * (1.0f - g);
        if (pos < len) ++pos;
    }
    swap_.fade_advance(frames);
}

void Engine::service_pending_swap() {
    const int wanted = pending_preset.exchange(-1, std::memory_order_acq_rel);
    if (wanted < 0) return;
    const std::string file =
        preset_locator_ ? preset_locator_(wanted) : std::string();
    if (file.empty()) {
        log_unknown("preset slot " + std::to_string(wanted) +
                    " assente: resta il preset corrente");
        return;
    }
    Config fresh;
    std::string err;
    if (!load_preset(file, fresh, err)) {
        log_unknown("preset " + file + ": " + err);
        return;
    }
    // Le opzioni generali seguono il file di sempre (il valore di presets.json
    // vince sul preset: e' la stessa precedenza dell'avvio del standalone).
    cfg = std::move(fresh);
    apply_globals_from_file();
    // La catena nuova si costruisce in pace (thread di controllo): i file del
    // modello/IR si caricano qui, fuori dal thread audio.
    auto next = std::make_unique<Chain>();
    ChainWiring nw;
    build_chain(cfg, *next, nw, err, data_root_);
    next->prepare(current_rate_, current_max_frames_);
    apply_enables(*next, cfg, nw);
    swap_.install(std::move(next));

    w = nw;
    preset_path = file;
    current_slot.store(wanted, std::memory_order_relaxed);
    volume_db.store(static_cast<float>(cfg.eq_volume_db),
                    std::memory_order_relaxed);
    update_input_trim();
    base_master_ = static_cast<float>(std::pow(10.0, cfg.gain_db / 20.0));
    update_master();
    // Traccia l'ultimo slot usato, come fa il standalone (best-effort: la
    // root dati puo' non essere scrivibile da un host sandboxato).
    {
        std::ofstream out(data_join(data_root_, "config/.last_slot"));
        if (out) out << wanted << "\n";
    }
    if (chain_changed_) chain_changed_();
}

std::size_t Engine::chain_latency() const {
    const Chain* c = swap_.audio_current();
    std::size_t latency = c != nullptr ? c->latency_frames() : 0;
    // Il resampling attorno al modello (I2) aggiunge latenza propria: va
    // dichiarata al host insieme a quella del convolutore.
    if (w.amp != nullptr) latency += w.amp->resampler_latency();
    return latency;
}



}  // namespace namzero
