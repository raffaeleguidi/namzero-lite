#pragma once

#include <string>

namespace namzero {
namespace rt {

// Rende realtime il thread corrente. Da chiamare all'inizio del thread audio,
// prima del loop.
//
// period_frames e rate servono solo su macOS, dove la politica di scheduling
// si dichiara in termini del periodo audio; su Linux e Windows sono ignorati
// (li' conta la priorita' del thread). I valori di default coprono le chiamate
// che non li passano.
bool install(std::string& err, unsigned period_frames = 0, unsigned rate = 0);

// Solo mlockall, utile per il thread di controllo.
bool lock_memory(std::string& err);

}  // namespace rt
}  // namespace namzero
