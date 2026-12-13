#pragma once

#include <complex>
#include <cstddef>
#include <vector>

#include "dsp/fft.h"

namespace namzero {

// Convoluzione partizionata uniforme (overlap-save, blocchi di dimensione fissa).
//
// Costo per blocco: 2 FFT di dimensione 2*block + P moltiplicazioni spettrali,
// contro i (tap * block) prodotti della forma diretta. Con block 64 e 1024 tap
// si passa da ~131.000 moltiplicazioni a ~6.000.
//
// Latenza: UN blocco (block campioni, 1,33 ms a 64/48 kHz), dichiarata da
// latency_samples(). Non e' un dettaglio: per accettare qualunque lunghezza di
// `frames` servono due code (ingresso e uscita), e l'uscita deve partire piena
// di un blocco. Prima si provava a restare a latenza zero emettendo l'uscita
// del blocco precedente mentre si accumulava il corrente, ma quando `frames`
// non e' multiplo di `block` (tipico su WASAPI, dove il periodo lo impone il
// sistema: 480 frame = 7,5 blocchi da 64) l'uscita correva avanti all'ingresso
// e i campioni in eccesso venivano buttati: un buco ogni periodo, cioe' un
// click a 100 Hz. Vedi test/convolver_blocks_test.cpp.
class PartitionedConvolver {
public:
    bool init(const std::vector<float>& ir, std::size_t block);
    void reset();

    // Streaming: accetta qualsiasi lunghezza, bufferizza internamente.
    void process(const float* in, float* out, std::size_t frames);

    bool ready() const { return block_ != 0 && parts_ != 0; }
    std::size_t block_size() const { return block_; }
    std::size_t parts() const { return parts_; }

    // Ritardo introdotto, in campioni: un blocco. Chi somma le latenze della
    // catena deve contarlo (Slot::latency_frames di IrSlot lo riporta).
    std::size_t latency_samples() const { return block_; }

private:
    void step();

    std::size_t block_ = 0;
    std::size_t nfft_ = 0;
    std::size_t parts_ = 0;
    std::size_t cur_ = 0;

    std::vector<std::complex<float>> h_;      // spettri delle partizioni
    std::vector<std::complex<float>> x_;      // spettri di ingresso recenti
    std::vector<std::complex<float>> frame_;
    std::vector<std::complex<float>> acc_;

    std::vector<float> prev_;
    std::vector<float> in_buf_;
    std::vector<float> out_buf_;
    std::size_t in_count_ = 0;

    // Coda di uscita: l'uscita prodotta in anticipo rispetto a `frames`.
    // Capacita' 2 blocchi: uno di partenza (la latenza dichiarata) piu' uno
    // prodotto mentre si svuota. Oltre non puo' crescere, perche' si emette
    // esattamente un campione per ogni campione consumato.
    std::vector<float> outq_;
    std::size_t outq_head_ = 0;
    std::size_t outq_count_ = 0;
};

}  // namespace namzero
