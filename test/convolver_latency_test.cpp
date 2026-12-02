#include "dsp/partitioned_convolver.h"
#include <cstdio>
#include <vector>
int main() {
    // Verifica il contratto scritto in partitioned_convolver.h: "nessuna
    // latenza aggiuntiva". Non e' una finezza: se il convolutore ritardasse di
    // un blocco, "latenza catena: 0 campioni" sarebbe una bugia e il ritardo
    // totale sarebbe sottostimato proprio del valore che conta.
    //
    // IR = impulso puro: l'uscita deve essere l'ingresso, e la posizione del
    // primo campione non nullo dice esattamente il ritardo introdotto.
    int failures = 0;
    std::vector<float> ir(64, 0.0f);
    ir[0] = 1.0f;
    for (std::size_t block : {64u, 128u, 512u}) {
        namzero::PartitionedConvolver c;
        c.init(ir, block);
        std::vector<float> in(block * 4, 0.0f), out(in.size(), 0.0f);
        in[0] = 1.0f;  // impulso al campione 0
        // processo a blocchi, come fa la catena
        for (std::size_t i = 0; i < in.size(); i += block) {
            c.process(in.data() + i, out.data() + i, block);
        }
        int peak = -1;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (out[i] != 0.0f && peak < 0) peak = static_cast<int>(i);
        }
        std::printf("  block %3zu: picco all'uscita al campione %d -> ritardo %d campioni (%.2f ms)\n",
                    block, peak, peak, peak * 1000.0 / 48000.0);
        if (peak != 0) ++failures;
    }
    if (failures == 0) {
        std::printf("convolver_latency: nessun ritardo a nessuna dimensione di blocco\n");
    } else {
        std::printf("convolver_latency: %d blocchi introducono ritardo\n", failures);
    }
    return failures == 0 ? 0 : 1;
}
