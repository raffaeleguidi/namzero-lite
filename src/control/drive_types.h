#pragma once

#include <array>
#include <cstddef>
#include <string>

namespace namzero {

// Tipi di drive, in ordine di ciclo. La stessa tabella serve a validare i
// preset, al tasto `k`, alla mappa `drive_select` di midi.json e al ripristino
// dello stato.
constexpr const char* kDriveTypeNames[] = {"fuzz", "klon", "tubescreamer"};
constexpr std::size_t kDriveTypeCount = sizeof(kDriveTypeNames) / sizeof(kDriveTypeNames[0]);

inline int drive_type_index(const std::string& name) {
    for (std::size_t i = 0; i < kDriveTypeCount; ++i) {
        if (name == kDriveTypeNames[i]) return static_cast<int>(i);
    }
    return -1;
}

// Parametri di un tipo di drive. Ogni tipo ha il suo set: passando dal fuzz al
// klon non si trascina il guadagno del fuzz (che e' tarato per un'altra
// curva di clipping), e tornando indietro si ritrova quello che si era
// regolato. I campi non usati da un tipo restano nel suo set: cosi' cambiare
// tipo e tornare indietro non perde niente.
struct DriveParams {
    double amount = 0.15;
    double tone = 0.5;
    double level_db = 0.0;
    double blend = 0.40;   // solo klon
    double mid_db = 4.0;   // solo klon
    double low_db = 5.0;   // solo fuzz
};

// Default per tipo, nello stesso ordine di kDriveTypeNames. Il fuzz tiene i
// valori storici del boost; klon e tubescreamer partono piu' spinti perche'
// il loro clipping e' piu' dolce e a 0.15 non si sentirebbero accesi. level_db
// resta 0: il klon ha gia' il suo makeup di +3 dB nel DSP.
inline constexpr std::array<DriveParams, kDriveTypeCount> kDriveParamsDefaults{{
    DriveParams{0.15, 0.50, 0.0, 0.40, 4.0, 5.0},   // fuzz
    DriveParams{0.30, 0.55, 0.0, 0.40, 4.0, 0.0},   // klon
    DriveParams{0.30, 0.50, 0.0, 0.40, 4.0, 0.0},   // tubescreamer
}};

}  // namespace namzero
