#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "dsp/partitioned_convolver.h"
#include "dsp/slot.h"

namespace namzero {

// Slot IR: convoluzione partizionata FFT.
// Costa circa un ventesimo della forma diretta a parita' di lunghezza. Aggiunge
// UN blocco di latenza (64 campioni, 1,33 ms a 48 kHz), che latency_frames()
// dichiara: e' il prezzo per accettare periodi non multipli del blocco, che su
// WASAPI sono la norma (il periodo lo impone il sistema, 480 frame = 7,5
// blocchi).
//
// Il file si carica al suo rate nativo (qualunque) e si ricampiona in
// prepare() al rate del motore: in un DAW a 44,1 kHz le IR a 48 kHz non
// venivano piu' caricate (PIANO_PLUGIN.md I2). A 48 kHz e' identita', quindi
// il comportamento del standalone non cambia.
class IrSlot final : public Slot {
public:
    // Carica un WAV e ne tronca la lunghezza a max_taps (al rate del file).
    bool load(const std::string& path, std::size_t max_taps, std::string& err);

    void prepare(double sample_rate, std::size_t max_frames) override;
    void process(float* interleaved, std::size_t frames) override;
    void reset() override;
    const char* name() const override { return "ir"; }

    // Un blocco, e solo se l'IR e' caricata: un filtro spento non ritarda il
    // segnale, ma lo slot esiste sempre in catena. Si dichiara il valore
    // vero del convolutore solo quando sta effettivamente convolvendo.
    std::size_t latency_frames() const override {
        return left_.ready() ? left_.latency_samples() : 0;
    }

    std::size_t taps() const { return taps_; }

    // Volume di uscita della IR, in dB. Ha senso perche' le catture sono
    // normalizzate in modo disomogeneo: due casse diverse possono uscire a
    // livelli molto diversi, e senza un livello qui si finisce per compensare
    // col volume dell'ampli, che invece ne cambia il carattere.
    void set_output_db(double db) { output_db_ = db; }
    double output_db() const { return output_db_; }

private:
    static constexpr std::size_t kBlock = 64;

    std::size_t taps_ = 0;
    double output_db_ = 0.0;
    std::size_t block_ = 0;
    std::size_t capacity_ = 0;

    // Campioni grezzi del file e loro rate: la convoluzione si costruisce in
    // prepare(), sul ricampionamento al rate del motore (identita' a 48 kHz).
    std::vector<float> source_;
    double source_rate_ = 48000.0;
    double prepared_rate_ = 0.0;

    PartitionedConvolver left_;
    PartitionedConvolver right_;

    std::vector<float> in_l_;
    std::vector<float> in_r_;
    std::vector<float> out_l_;
    std::vector<float> out_r_;
};

}  // namespace namzero
