#include "dsp/partitioned_convolver.h"
#include <cstdio>
#include <vector>

// Verifica il contratto del convolutore sulla latenza: UN blocco, dichiarato
// da latency_samples(), e nessun campione perso.
//
// Perche' e' cambiato: prima il contratto era "latenza zero" e si otteneva
// emettendo l'uscita del blocco precedente mentre si accumulava il corrente.
// Era vero solo se il periodo era multiplo del blocco. Su WASAPI il periodo lo
// impone il sistema (480 frame a 48 kHz = 7,5 blocchi da 64): in quel caso
// l'uscita correva avanti all'ingresso e i campioni in eccesso venivano
// buttati, un buco ogni periodo. Il sintomo sul campo era "l'IR fa click".
//
// Un test che verificasse solo la latenza non l'avrebbe visto: serve anche
// verificare che con periodi NON multipli l'uscita resti l'ingresso ritardato,
// senza buchi. E' il test/convolver_blocks_test.cpp che lo fa; qui si controlla
// la latenza dichiarata e la sua costanza.
int main() {
    int failures = 0;
    std::vector<float> ir(64, 0.0f);
    ir[0] = 1.0f;  // impulso puro: l'uscita deve essere l'ingresso, ritardato

    for (std::size_t block : {64u, 128u, 512u}) {
        namzero::PartitionedConvolver c;
        if (!c.init(ir, block)) {
            std::printf("  init fallita con block %zu\n", block);
            ++failures;
            continue;
        }
        const std::size_t lat = c.latency_samples();
        if (lat != block) {
            std::printf("  block %3zu: latency_samples() dice %zu, atteso %zu\n",
                        block, lat, block);
            ++failures;
        }

        // Impulso al campione 0, processo a blocchi interi: il primo campione
        // non nullo in uscita deve stare esattamente a `lat`.
        std::vector<float> in(block * 8, 0.0f), out(in.size(), 0.0f);
        in[0] = 1.0f;
        for (std::size_t i = 0; i < in.size(); i += block) {
            c.process(in.data() + i, out.data() + i, block);
        }
        long peak = -1;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (out[i] != 0.0f) { peak = static_cast<long>(i); break; }
        }
        std::printf("  block %3zu: picco in uscita al campione %ld -> ritardo %ld "
                    "(%.2f ms a 48 kHz), dichiarato %zu\n",
                    block, peak, peak, peak * 1000.0 / 48000.0, lat);
        if (peak != static_cast<long>(lat)) ++failures;
    }

    if (failures == 0) {
        std::printf("convolver_latency: un blocco dichiarato, e il picco arriva li'\n");
    } else {
        std::printf("convolver_latency: %d controlli falliti\n", failures);
    }
    return failures == 0 ? 0 : 1;
}
