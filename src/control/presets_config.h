#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace namzero {

// Il blocco FILTER fisso prima del drive e' solo wah: il tipo non e' piu'
// configurabile. Un preset vecchio con "type": "whammy" viene letto come wah
// con un avviso (la migrazione sta in main.cpp).

// Parametri del gate validi per tutti i preset: il singolo preset dice solo se
// il gate e' acceso. Valori di partenza pensati per non tagliare le code:
// soglia bassa e release lungo.
struct GateSettings {
    double threshold_db = -70.0;
    double attack_ms = 2.0;
    double release_ms = 3000.0;
};

// config/presets.json: elenco degli slot, uno per preset.
//
// Non c'e' piu' un limite fisso: lo slot e' l'indice nel vettore, quindi si
// aggiungono e tolgono preset senza ricompilare. La G-Board ha 8 tasti, quindi
// i Program Change raggiungono solo i primi 8; gli altri si scelgono dalla UI.
struct PresetsConfig {
    GateSettings gate;
    std::vector<std::string> slots;  // vuoto = slot libero
    int start_slot = -1;             // -1 = ultimo usato
};

bool load_presets_config(const std::string& path, PresetsConfig& out, std::string& err);

}  // namespace namzero
