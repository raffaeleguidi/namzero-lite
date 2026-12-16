#include "engine/preset_io.h"

#include <cstdio>
#include <fstream>

#include "control/slot_params.h"
#include "engine/preset_json.h"

namespace namzero {

bool load_preset(const std::string& path, Config& cfg, std::string& err) {
    nlohmann::json j;
    try {
        std::ifstream in(path);
        if (!in) {
            err = "impossibile aprire " + path;
            return false;
        }
        in >> j;
    } catch (const std::exception& e) {
        err = std::string("JSON non valido: ") + e.what();
        return false;
    }
    if (!j.is_object()) {
        err = "il preset deve essere un oggetto JSON";
        return false;
    }

    if (j.contains("audio") && j["audio"].is_object()) {
        const auto& a = j["audio"];
        get_str(a, "device", cfg.device);
        if (a.contains("rate") && a["rate"].is_number_integer()) {
            cfg.rate = a["rate"].get<unsigned>();
        }
        if (a.contains("period_frames") && a["period_frames"].is_number_integer()) {
            cfg.period = a["period_frames"].get<unsigned>();
        }
        if (a.contains("periods") && a["periods"].is_number_integer()) {
            cfg.periods = a["periods"].get<unsigned>();
        }
        cfg.gain_db = get_num(a, "gain_db", cfg.gain_db);
    }

    auto g = slot_or_empty(j, "gate");
    if (!g.empty()) {
        cfg.gate_on = get_bool(g, "on", cfg.gate_on);
        cfg.gate_threshold_db = get_num(g, "threshold_db", cfg.gate_threshold_db);
        cfg.gate_attack_ms = get_num(g, "attack_ms", cfg.gate_attack_ms);
        cfg.gate_release_ms = get_num(g, "release_ms", cfg.gate_release_ms);
    }

    auto c = slot_or_empty(j, "comp");
    if (!c.empty()) {
        cfg.comp_on = get_bool(c, "on", cfg.comp_on);
        cfg.comp_threshold_db = get_num(c, "threshold_db", cfg.comp_threshold_db);
        cfg.comp_ratio = get_num(c, "ratio", cfg.comp_ratio);
        cfg.comp_attack_ms = get_num(c, "attack_ms", cfg.comp_attack_ms);
        cfg.comp_release_ms = get_num(c, "release_ms", cfg.comp_release_ms);
        cfg.comp_makeup_db = get_num(c, "makeup_db", cfg.comp_makeup_db);
    }

    auto d = slot_or_empty(j, "drive");
    if (!d.empty()) {
        cfg.drive_on = get_bool(d, "on", cfg.drive_on);
        get_str(d, "type", cfg.drive_type);
        // Un set per tipo. I campi al primo livello (formato storico) valgono
        // per il tipo attivo; "params" contiene i set di tutti i tipi e vince.
        namzero::load_drive_params(
            d,
            namzero::drive_type_index(cfg.drive_type) >= 0 ? cfg.drive_type : "fuzz",
            cfg.drive_params);
        // Campi rimossi insieme all'ottava del fuzz: un preset vecchio non deve
        // rompersi, ma lo diciamo invece di ignorarlo in silenzio.
        for (const char* removed : {"octave", "octave_on"}) {
            if (d.contains(removed)) {
                std::fprintf(stderr,
                             "preset: drive.%s rimosso (ottava del fuzz non piu' "
                             "supportata), ignorato\n",
                             removed);
            }
        }
    }

    auto md = slot_or_empty(j, "mod");
    if (!md.empty()) {
        cfg.mod_on = get_bool(md, "on", cfg.mod_on);
        if (md.contains("type") && md["type"].is_string()) {
            cfg.mod_type = md["type"].get<std::string>();
            // Compatibilita': il wah non e' piu' un tipo di mod. Un preset
            // vecchio con "wah" diventa tremolo spento, senza fallire; i
            // parametri del wah si leggono dal blocco "filter".
            if (cfg.mod_type == "wah") {
                std::fprintf(stderr,
                             "preset: mod.type \"wah\" non piu' supportato, "
                             "uso tremolo spento (il wah sta nel blocco filter)\n");
                cfg.mod_type = "tremolo";
                cfg.mod_on = false;
            }
        }
        namzero::load_mod_params(
            md,
            namzero::mod_type_index(cfg.mod_type) >= 0 ? cfg.mod_type : "tremolo",
            cfg.mod_params);
        // mod.position e' la posizione nella catena. I preset vecchi avevano
        // qui un numero (la posizione del pedale wah): si ignora.
        if (md.contains("position") && md["position"].is_string()) {
            cfg.mod_position = md["position"].get<std::string>();
        }
    }

    // FILTER (wah) fisso prima del drive. Il flag on del file viene ignorato:
    // si accende solo l'auto-engage dell'espressione.
    auto fl = slot_or_empty(j, "filter");
    if (!fl.empty()) {
        // Il whammy e il suo range sono stati rimossi: il filter resta wah.
        // Un preset vecchio con questi campi non deve fallire, ma va avvisato.
        if (fl.contains("type")) {
            if (!fl["type"].is_string() || fl["type"].get<std::string>() != "wah") {
                std::fprintf(stderr,
                             "preset: filter.type non piu' supportato (solo wah), "
                             "uso wah\n");
            }
        }
        if (fl.contains("range")) {
            std::fprintf(stderr,
                         "preset: filter.range rimosso (era del whammy), ignorato\n");
        }
        cfg.filter_rate_hz = get_num(fl, "rate_hz", get_num(fl, "rate", cfg.filter_rate_hz));
        cfg.filter_depth = get_num(fl, "depth", cfg.filter_depth);
        cfg.filter_q = get_num(fl, "q", cfg.filter_q);
        cfg.filter_mix = get_num(fl, "mix", cfg.filter_mix);
        cfg.filter_low_hz = get_num(fl, "low_hz", cfg.filter_low_hz);
        cfg.filter_high_hz = get_num(fl, "high_hz", cfg.filter_high_hz);
        cfg.filter_position = get_num(fl, "position", cfg.filter_position);
    }
    cfg.filter_on = false;

    auto amp = slot_or_empty(j, "amp");
    if (!amp.empty()) {
        cfg.amp_on = get_bool(amp, "on", cfg.amp_on);
        if (get_str(amp, "file", cfg.amp_file)) cfg.amp_on = true;
        cfg.amp_slim = get_num(amp, "slim", cfg.amp_slim);
        cfg.amp_trim_db = get_num(amp, "trim_db", cfg.amp_trim_db);
        cfg.amp_input_db = get_num(amp, "input_db", cfg.amp_input_db);
    }

    auto ir = slot_or_empty(j, "ir");
    if (!ir.empty()) {
        cfg.ir_on = get_bool(ir, "on", cfg.ir_on);
        // Il file da solo accendeva l'IR: serviva ai preset vecchi, che non
        // avevano "on". Ma cosi' un "on": false esplicito veniva ignorato, e
        // l'IR tornava accesa a ogni ricaricamento del preset. Ora il campo
        // "on", se c'e', vince; il file accende solo in sua assenza.
        const bool ir_has_on = ir.contains("on") && ir["on"].is_boolean();
        if (get_str(ir, "file", cfg.ir_file) && !ir_has_on) cfg.ir_on = true;
        if (ir.contains("taps") && ir["taps"].is_number_integer()) {
            cfg.ir_taps = ir["taps"].get<unsigned>();
        }
        cfg.ir_output_db = get_num(ir, "output_db", cfg.ir_output_db);
    }

    auto dl = slot_or_empty(j, "delay");
    if (!dl.empty()) {
        cfg.delay_on = get_bool(dl, "on", cfg.delay_on);
        if (dl.contains("mode") && dl["mode"].is_string()) {
            cfg.delay_mode = dl["mode"].get<std::string>();
        } else if (get_bool(dl, "ping_pong", false)) {
            cfg.delay_mode = "ping_pong";  // compatibilita' con la prima versione
        }
        namzero::load_delay_params(
            dl,
            namzero::delay_mode_index(cfg.delay_mode) >= 0 ? cfg.delay_mode
                                                           : "stereo",
            cfg.delay_params);
    }

    auto rv = slot_or_empty(j, "reverb");
    if (!rv.empty()) {
        cfg.reverb_on = get_bool(rv, "on", cfg.reverb_on);
        cfg.reverb_mix = get_num(rv, "mix", cfg.reverb_mix);
        cfg.reverb_size = get_num(rv, "size", cfg.reverb_size);
        cfg.reverb_damp = get_num(rv, "damp", cfg.reverb_damp);
    }

    // La mappa MIDI non si legge dai preset: vive in midi.json. Se un preset
    // vecchio la contiene lo diciamo, invece di ignorarla in silenzio.
    if (j.contains("midi")) {
        std::fprintf(stderr,
                     "preset: blocco \"midi\" ignorato (la mappa sta in config/midi.json)\n");
    }

    if (j.contains("stats") && j["stats"].is_boolean()) {
        cfg.stats = j["stats"].get<bool>();
    }
    return true;
}

bool save_preset(const std::string& path, const Config& cfg, std::string& err,
                 const std::string* gear_type) {
    nlohmann::json j = nlohmann::json::object();
    {
        std::ifstream in(path);
        if (in) {
            try {
                in >> j;
            } catch (...) {
                j = nlohmann::json::object();
            }
        }
    }
    if (!j.is_object()) j = nlohmann::json::object();
    j["version"] = 1;
    if (!j.contains("slots") || !j["slots"].is_object()) j["slots"] = nlohmann::json::object();

    // Salvataggio completo: tutto lo stato live, non solo gli on/off. La UI
    // modifica i parametri dal vivo (socket di controllo) e poi salva qui.
    auto& slots = j["slots"];
    slots["gate"]["on"] = cfg.gate_on;
    slots["comp"]["on"] = cfg.comp_on;
    slots["comp"]["threshold_db"] = cfg.comp_threshold_db;
    slots["comp"]["ratio"] = cfg.comp_ratio;
    slots["comp"]["attack_ms"] = cfg.comp_attack_ms;
    slots["comp"]["release_ms"] = cfg.comp_release_ms;
    slots["comp"]["makeup_db"] = cfg.comp_makeup_db;
    slots["drive"]["on"] = cfg.drive_on;
    slots["drive"]["type"] = cfg.drive_type;
    // Tutti i set, uno per tipo: e' quello che lo switch dal vivo applica e che
    // deve sopravvivere al riavvio. I campi storici al primo livello spariscono,
    // altrimenti sarebbero una seconda copia che puo' divergere da "params".
    for (const char* legacy : {"amount", "tone", "level_db", "blend", "mid_db",
                               "low_db"}) {
        slots["drive"].erase(legacy);
    }
    slots["drive"]["params"] = namzero::save_drive_params(cfg.drive_params);
    // Un salvataggio pulisce anche i campi delle feature rimosse, cosi' i
    // preset vecchi non se li trascinano per sempre.
    slots["drive"].erase("octave");
    slots["drive"].erase("octave_on");
    slots["mod"]["on"] = cfg.mod_on;
    slots["mod"]["type"] = cfg.mod_type;
    slots["mod"]["position"] = cfg.mod_position;
    for (const char* legacy : {"rate_hz", "depth", "fx_mix", "feedback",
                               "level_db"}) {
        slots["mod"].erase(legacy);
    }
    slots["mod"]["params"] = namzero::save_mod_params(cfg.mod_params);
    // Il filter si salva sempre spento: si accende solo col pedale.
    slots["filter"]["on"] = false;
    slots["filter"].erase("type");
    slots["filter"].erase("range");
    slots["filter"]["rate_hz"] = cfg.filter_rate_hz;
    slots["filter"]["depth"] = cfg.filter_depth;
    slots["filter"]["q"] = cfg.filter_q;
    slots["filter"]["mix"] = cfg.filter_mix;
    slots["filter"]["low_hz"] = cfg.filter_low_hz;
    slots["filter"]["high_hz"] = cfg.filter_high_hz;
    slots["filter"]["position"] = cfg.filter_position;
    slots["amp"]["on"] = cfg.amp_on;
    slots["amp"]["file"] = cfg.amp_file;
    if (gear_type != nullptr && !gear_type->empty()) {
        // Conservato nel preset: cosi' la UI sa se la cassa e' inclusa anche
        // senza ricaricare il modello, e il dato sopravvive al salvataggio.
        slots["amp"]["gear_type"] = *gear_type;
    } else {
        slots["amp"].erase("gear_type");
    }
    slots["amp"]["slim"] = cfg.amp_slim;
    slots["amp"]["trim_db"] = cfg.amp_trim_db;
    slots["amp"]["input_db"] = cfg.amp_input_db;
    slots["ir"]["on"] = cfg.ir_on;
    slots["ir"]["file"] = cfg.ir_file;
    slots["ir"]["output_db"] = cfg.ir_output_db;
    // I tap vanno salvati: senza, un cambio dalla manopola si applicava al
    // processo in memoria ma il file restava al valore vecchio, e la modifica
    // spariva al riavvio successivo.
    slots["ir"]["taps"] = cfg.ir_taps;
    slots["delay"]["on"] = cfg.delay_on;
    slots["delay"]["mode"] = cfg.delay_mode;
    for (const char* legacy : {"time_ms", "feedback", "mix", "tone"}) {
        slots["delay"].erase(legacy);
    }
    slots["delay"]["params"] = namzero::save_delay_params(cfg.delay_params);
    slots["reverb"]["on"] = cfg.reverb_on;
    slots["reverb"]["mix"] = cfg.reverb_mix;
    slots["reverb"]["size"] = cfg.reverb_size;
    slots["reverb"]["damp"] = cfg.reverb_damp;

    std::ofstream out(path);
    if (!out) {
        err = "impossibile scrivere " + path;
        return false;
    }
    out << j.dump(2) << "\n";
    return true;
}

}  // namespace namzero
