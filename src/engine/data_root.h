#pragma once

// Radice dei dati (modelli, IR, preset, config) con la precedenza decisa nel
// piano (D7 di PIANO_PLUGIN.md):
//   1. NAMZERO_ROOT esplicito (il launcher la imposta per la web UI);
//   2. ./config nella cwd (device e sviluppo: systemd avvia il motore nella
//      root dati, nessuna regressione);
//   3. root per-utente, con copia della config factory al primo avvio.
// Il 3 serve alle istanze plugin, che non hanno un launcher: girano nel
// processo dell'host e non hanno cwd affidabile.

#include <string>

namespace namzero {

// Ritorna la root (senza slash finale). err contiene il motivo della copia
// factory mancante (non fatale: la root resta usabile).
std::string data_root(std::string& err);

// Converte un percorso relativo ("config/presets.json", "models/x.nam") in
// assoluto rispetto alla root passata. root vuota o "." = com'e'.
std::string data_join(const std::string& root, const std::string& rel);

}  // namespace namzero
