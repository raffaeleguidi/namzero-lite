#pragma once

#include <array>
#include <cstddef>
#include <string>

namespace namzero {

// Tipi di modulazione, in ordine di ciclo. La stessa tabella serve a validare i
// preset, al tasto `w`, alla mappa `mod_select` di midi.json e ai Program Change
// del G-Board.
//
// Il wah NON e' un tipo di mod: vive nel blocco FILTER separato, prima del
// drive, e si accende solo con l'auto-engage dell'espressione. Un preset che
// contiene ancora "wah" viene letto come tremolo spento (compatibilita').
//
// `chorus` sta in FONDO di proposito: l'indice e' quello delle tabelle G-Board
// storiche (gboard.mod_cc/mod_led/mod_pc, quattro elementi) e delle selezioni
// per nome in midi.json. Inserirlo in mezzo cambierebbe l'indice dei tipi che
// lo seguono, e con esso il significato dei loro LED.
constexpr const char* kModTypeNames[] = {"tremolo", "univibe", "flanger", "phaser",
                                         "chorus"};
constexpr std::size_t kModTypeCount = sizeof(kModTypeNames) / sizeof(kModTypeNames[0]);

inline int mod_type_index(const std::string& name) {
    for (std::size_t i = 0; i < kModTypeCount; ++i) {
        if (name == kModTypeNames[i]) return static_cast<int>(i);
    }
    return -1;
}

// Parametri di un tipo di modulazione. Ogni tipo ha il suo set: passando da
// un tipo all'altro il motore carica questi valori, invece di trascinare
// quelli del tipo precedente (un flanger con il rate del tremolo suona come
// un vibrato nervoso, un tremolo con il feedback del flanger non tremola).
// La posizione nella catena non sta qui: e' una proprieta' dello slot, non
// dell'effetto, e cambiarla richiede un reload.
struct ModParams {
    double rate_hz = 4.5;
    double depth = 0.6;
    double fx_mix = 0.5;
    double feedback = 0.0;
    double level_db = 0.0;
};

// Default per tipo, nello stesso ordine di kModTypeNames. Sono scelti perche'
// il pedale sia riconoscibile appena lo si sceglie: rate e feedback sono quelli
// del tipo, non quelli del tremolo. level_db +3 dB recupera la perdita misurata
// di univibe/flanger/phaser a fx_mix 0.5 (vedi docs/presets.md); il tremolo si
// normalizza da solo e resta a 0.
//
// chorus: 0.6 Hz e' il chorus lento e largo del CE-2 (rate basso = "lush"),
// 0.60 di depth da' la corsa tipica, fx_mix 0.5 e' il mix fisso del pedale.
// `feedback` non e' usato: il CE-2 non ce l'ha, e il valore resta 0 perche'
// alzarlo non cambierebbe niente.
inline constexpr std::array<ModParams, kModTypeCount> kModParamsDefaults{{
    ModParams{4.5, 0.60, 0.50, 0.00, 0.0},   // tremolo: fx_mix/feedback non usati
    ModParams{1.0, 0.60, 0.50, 0.00, 3.0},   // univibe
    ModParams{0.5, 0.60, 0.50, 0.35, 3.0},   // flanger
    ModParams{0.8, 0.60, 0.50, 0.20, 3.0},   // phaser
    ModParams{0.6, 0.60, 0.50, 0.00, 3.0},   // chorus: feedback non usato
}};

}  // namespace namzero
