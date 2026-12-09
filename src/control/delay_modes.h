#pragma once

#include <array>
#include <cstddef>
#include <string>

namespace namzero {

// Modi del delay. L'ordine combacia con DelaySlot::Mode (kStereo, kPingPong,
// kPingPongStereo): la stessa tabella serve a validare i preset, al tasto `p`,
// alla mappa delay_select di midi.json e al ripristino dello stato.
constexpr const char* kDelayModeNames[] = {"stereo", "ping_pong", "ping_pong_stereo"};
constexpr std::size_t kDelayModeCount = sizeof(kDelayModeNames) / sizeof(kDelayModeNames[0]);

inline int delay_mode_index(const std::string& name) {
    for (std::size_t i = 0; i < kDelayModeCount; ++i) {
        if (name == kDelayModeNames[i]) return static_cast<int>(i);
    }
    return -1;
}

// Parametri di un modo del delay. Ogni modo ha il suo set: il ping-pong vuole
// un tempo e una retroazione diversi dallo stereo, e passando da uno all'altro
// non si porta dietro i valori del precedente. La modalita' (il routing) sta
// fuori, come il tipo per drive e mod.
struct DelayParams {
    double time_ms = 350.0;
    double feedback = 0.35;
    double mix = 0.25;
    double tone = 0.5;
};

// Default per modo, nello stesso ordine di kDelayModeNames. Lo stereo resta il
// valore storico; il ping-pong parte piu' lungo e con piu' retroazione (e' un
// effetto piu' largo e va sentito), il ping-pong stereo ancora di piu' e con
// piu' mix, perche' la retroazione incrociata da sola lo rende meno presente.
inline constexpr std::array<DelayParams, kDelayModeCount> kDelayParamsDefaults{{
    DelayParams{350.0, 0.35, 0.25, 0.50},   // stereo
    DelayParams{400.0, 0.42, 0.25, 0.45},   // ping_pong
    DelayParams{450.0, 0.45, 0.30, 0.45},   // ping_pong_stereo
}};

}  // namespace namzero
