#pragma once

// Caricamento e salvataggio del preset JSON (config/presets/*.json).
// Il formato e' quello documentato in docs/ e consumato dalla web UI: non
// si cambia qui senza cambiare server.py.

#include <string>

#include "engine/config.h"

namespace namzero {

bool load_preset(const std::string& path, Config& cfg, std::string& err);

// Riscrive il preset aggiornando gli stati on/off e il volume dell'ampli (trim),
// preservando nome e campi che non conosciamo: un salvataggio non deve
// distruggere il file.
// gear_type: se non nullo, viene scritto nel blocco amp (viene dal modello
// caricato). Parametro e non stato globale perche' save_preset e' una funzione
// libera, chiamata anche dove lo slot ampli non esiste.
bool save_preset(const std::string& path, const Config& cfg, std::string& err,
                 const std::string* gear_type = nullptr);

}  // namespace namzero
