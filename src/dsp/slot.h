#pragma once

#include <cstddef>

namespace namzero {

// Interfaccia comune di uno slot della catena.
// process() lavora in-place su un buffer interleaved stereo in float.
class Slot {
public:
    virtual ~Slot() = default;

    virtual void prepare(double sample_rate, std::size_t max_frames) = 0;
    virtual void process(float* interleaved, std::size_t frames) = 0;
    virtual void reset() = 0;
    virtual const char* name() const = 0;

    // Latenza introdotta dallo slot, in campioni. La somma sulla catena va
    // dichiarata all'utente: e' quella che si somma al round-trip.
    // Campioni di ritardo introdotti dallo slot. Zero per quasi tutti: il
    // convolutore e' overlap-save e il primo blocco lo riempie senza
    // aggiungere ritardo, i filtri IIR sono a fase non lineare ma causali.
    // Gli slot che ritardano per progetto (delay, looper) non sono "latenza":
    // sono l'effetto, e contarla qui la confonderebbe con il ritardo della
    // catena. Serve a chi vuole sapere quanto la catena sposta il segnale nel
    // tempo, non a misurare l'effetto.
    virtual std::size_t latency_frames() const { return 0; }
};

}  // namespace namzero
