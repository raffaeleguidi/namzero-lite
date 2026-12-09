#pragma once

#include <array>
#include <cstdio>
#include <functional>
#include <string>

#include "json.hpp"

#include "control/delay_modes.h"
#include "control/drive_types.h"
#include "control/mod_types.h"

namespace namzero {

// Lettura e scrittura dei set di parametri per variante degli slot multi
// effetto (mod, drive, delay).
//
// Formato nuovo, dentro il blocco dello slot nel preset:
//
//   "mod": {
//     "on": true, "type": "flanger", "position": "post_ir",
//     "params": {
//       "tremolo": { "rate_hz": 4.5, ... },
//       "univibe": { ... },
//       "flanger": { ... },
//       "phaser":  { ... }
//     }
//   }
//
// Formato storico (un solo set, quello del tipo attivo, al primo livello):
//
//   "mod": { "on": true, "type": "tremolo", "rate_hz": 4.5, ... }
//
// I due convivono in lettura: i campi al primo livello finiscono nel set del
// tipo attivo, poi "params" sovrascrive. Un preset vecchio quindi continua a
// suonare uguale, e gli altri tipi partono dai loro default. In scrittura si
// produce solo il formato nuovo (tutti i set), e i campi storici vengono
// rimossi: tenerli sarebbe una seconda copia che puo' divergere.

namespace slot_params_detail {

inline bool number(const nlohmann::json& obj, const std::string& where,
                   const char* key, double& out) {
    if (!obj.contains(key)) return true;  // assente: resta il valore corrente
    if (!obj[key].is_number()) {
        std::fprintf(stderr, "preset: %s.%s deve essere un numero, ignorato\n",
                     where.c_str(), key);
        return true;
    }
    out = obj[key].get<double>();
    return true;
}

inline void read_mod(const nlohmann::json& obj, ModParams& p,
                     const std::string& where) {
    number(obj, where, "rate_hz", p.rate_hz);
    number(obj, where, "depth", p.depth);
    number(obj, where, "fx_mix", p.fx_mix);
    number(obj, where, "feedback", p.feedback);
    number(obj, where, "level_db", p.level_db);
}

inline void read_drive(const nlohmann::json& obj, DriveParams& p,
                       const std::string& where) {
    number(obj, where, "amount", p.amount);
    number(obj, where, "tone", p.tone);
    number(obj, where, "level_db", p.level_db);
    number(obj, where, "blend", p.blend);
    number(obj, where, "mid_db", p.mid_db);
    number(obj, where, "low_db", p.low_db);
}

inline void read_delay(const nlohmann::json& obj, DelayParams& p,
                       const std::string& where) {
    number(obj, where, "time_ms", p.time_ms);
    number(obj, where, "feedback", p.feedback);
    number(obj, where, "mix", p.mix);
    number(obj, where, "tone", p.tone);
}

// Legge il blocco "params" (se c'e') e applica ogni set al tipo omonimo.
// `slot` serve solo ai messaggi: un tipo sconosciuto e' quasi sempre un refuso
// e va detto, invece di sparire in silenzio.
template <typename Params, std::size_t N>
void read_sets(const nlohmann::json& block, const char* slot,
               int (*index_of)(const std::string&),
               const std::function<void(const nlohmann::json&, Params&,
                                        const std::string&)>& read,
               std::array<Params, N>& out) {
    if (!block.contains("params")) return;
    const auto& params = block["params"];
    if (!params.is_object()) {
        std::fprintf(stderr, "preset: %s.params deve essere un oggetto, ignorato\n",
                     slot);
        return;
    }
    for (auto it = params.begin(); it != params.end(); ++it) {
        const int idx = index_of(it.key());
        if (idx < 0) {
            std::fprintf(stderr, "preset: %s.params.%s sconosciuto, ignorato\n",
                         slot, it.key().c_str());
            continue;
        }
        if (!it.value().is_object()) {
            std::fprintf(stderr, "preset: %s.params.%s deve essere un oggetto, ignorato\n",
                         slot, it.key().c_str());
            continue;
        }
        read(it.value(), out[static_cast<std::size_t>(idx)],
             std::string(slot) + ".params." + it.key());
    }
}

}  // namespace slot_params_detail

// --- mod -------------------------------------------------------------------

// `active` e' il tipo attivo gia' validato: i suoi campi storici al primo
// livello del blocco sono il set di partenza di quel tipo.
inline void load_mod_params(const nlohmann::json& block, const std::string& active,
                            std::array<ModParams, kModTypeCount>& out) {
    out = kModParamsDefaults;
    const int a = mod_type_index(active);
    if (a >= 0) {
        slot_params_detail::read_mod(block, out[static_cast<std::size_t>(a)], "mod");
    }
    slot_params_detail::read_sets<ModParams>(block, "mod", mod_type_index,
                                             slot_params_detail::read_mod, out);
}

inline nlohmann::json save_mod_params(const std::array<ModParams, kModTypeCount>& sets) {
    nlohmann::json params = nlohmann::json::object();
    for (std::size_t i = 0; i < kModTypeCount; ++i) {
        const ModParams& p = sets[i];
        params[kModTypeNames[i]] = {
            {"rate_hz", p.rate_hz}, {"depth", p.depth}, {"fx_mix", p.fx_mix},
            {"feedback", p.feedback}, {"level_db", p.level_db},
        };
    }
    return params;
}

// --- drive -----------------------------------------------------------------

inline void load_drive_params(const nlohmann::json& block, const std::string& active,
                              std::array<DriveParams, kDriveTypeCount>& out) {
    out = kDriveParamsDefaults;
    const int a = drive_type_index(active);
    if (a >= 0) {
        slot_params_detail::read_drive(block, out[static_cast<std::size_t>(a)], "drive");
    }
    slot_params_detail::read_sets<DriveParams>(block, "drive", drive_type_index,
                                               slot_params_detail::read_drive, out);
}

inline nlohmann::json save_drive_params(const std::array<DriveParams, kDriveTypeCount>& sets) {
    nlohmann::json params = nlohmann::json::object();
    for (std::size_t i = 0; i < kDriveTypeCount; ++i) {
        const DriveParams& p = sets[i];
        params[kDriveTypeNames[i]] = {
            {"amount", p.amount}, {"tone", p.tone}, {"level_db", p.level_db},
            {"blend", p.blend}, {"mid_db", p.mid_db}, {"low_db", p.low_db},
        };
    }
    return params;
}

// --- delay -----------------------------------------------------------------

inline void load_delay_params(const nlohmann::json& block, const std::string& active,
                              std::array<DelayParams, kDelayModeCount>& out) {
    out = kDelayParamsDefaults;
    const int a = delay_mode_index(active);
    if (a >= 0) {
        slot_params_detail::read_delay(block, out[static_cast<std::size_t>(a)], "delay");
    }
    slot_params_detail::read_sets<DelayParams>(block, "delay", delay_mode_index,
                                               slot_params_detail::read_delay, out);
}

inline nlohmann::json save_delay_params(const std::array<DelayParams, kDelayModeCount>& sets) {
    nlohmann::json params = nlohmann::json::object();
    for (std::size_t i = 0; i < kDelayModeCount; ++i) {
        const DelayParams& p = sets[i];
        params[kDelayModeNames[i]] = {
            {"time_ms", p.time_ms}, {"feedback", p.feedback},
            {"mix", p.mix}, {"tone", p.tone},
        };
    }
    return params;
}

}  // namespace namzero
