// FrameRing: il riallineamento quando il produttore va avanti del consumatore.
//
// Perche' esiste: in CoreAudio e WASAPI il device scrive nell'anello e il
// motore legge un periodo per volta. Se il motore e' in ritardo - all'avvio,
// mentre prepara MIDI e socket, o durante uno stallo - l'anello accumula e da
// solo non si svuota mai: si legge sempre `frames`, quindi l'eccedenza resta
// e diventa LATENZA permanente. Sul campo (Windows, periodo 1056 frame = 22 ms,
// buffer 3168) bastava un accumulo pieno per avere ~66 ms di ritardo in piu'.
// `discard()` e' quello che permette di riallineare; qui si verifica che
// scarti esattamente quello che deve e nient'altro.

#include <cstdio>
#include <vector>

#include "audio/frame_ring.h"

namespace {

int g_fail = 0;
void check(const char* cosa, bool ok, long long dettaglio = 0) {
    if (ok) {
        std::printf("  ok   %s\n", cosa);
    } else {
        std::printf("  FAIL %s (%lld)\n", cosa, dettaglio);
        ++g_fail;
    }
}

}  // namespace

int main() {
    constexpr std::size_t kCanale = namzero::FrameRing::kChannels;

    std::printf("discard scarta esattamente n frame\n");
    {
        namzero::FrameRing r;
        r.reset(1000);
        std::vector<int32_t> dati(500 * kCanale);
        for (std::size_t i = 0; i < 500; ++i) {
            dati[i * kCanale] = static_cast<int32_t>(i);
            dati[i * kCanale + 1] = static_cast<int32_t>(i);
        }
        r.push(dati.data(), 500);
        check("500 dentro", r.used() == 500, static_cast<long long>(r.used()));

        const std::size_t scartati = r.discard(200);
        check("discard(200) ne scarta 200", scartati == 200, static_cast<long long>(scartati));
        check("restano 300", r.used() == 300, static_cast<long long>(r.used()));

        // Il primo campione letto deve essere quello in posizione 200: se
        // discard sbagliasse l'indice si sentirebbe un salto di audio.
        std::vector<int32_t> out(4 * kCanale);
        r.pop(out.data(), 1);
        check("il primo campione dopo lo scarto e' il 200", out[0] == 200, static_cast<long long>(out[0]));
    }

    std::printf("\ndiscard oltre il contenuto si ferma a quello che c'e'\n");
    {
        namzero::FrameRing r;
        r.reset(1000);
        std::vector<int32_t> dati(10 * kCanale, 7);
        r.push(dati.data(), 10);
        check("scarta solo 10", r.discard(999) == 10);
        check("anello vuoto", r.used() == 0, static_cast<long long>(r.used()));
        check("non va sotto zero", r.discard(5) == 0);
    }

    std::printf("\ndiscard non lascia l'anello in uno stato rotto\n");
    {
        namzero::FrameRing r;
        r.reset(64);
        std::vector<int32_t> dati(64 * kCanale, 1);
        r.push(dati.data(), 64);
        r.discard(32);
        // Dopo lo scarto si deve poter riempire di nuovo fino alla capacita'.
        const std::size_t liberi = r.free_frames();
        check("spazio coerente dopo lo scarto", liberi == r.capacity - 32,
              static_cast<long long>(liberi));
        std::vector<int32_t> altri(liberi * kCanale, 2);
        check("si riempie tutto lo spazio libero", r.push(altri.data(), liberi) == liberi);
        check("pieno", r.used() == r.capacity, static_cast<long long>(r.used()));
        check("il pieno non accetta altro", r.push(dati.data(), 1) == 0);
    }

    std::printf("\nil caso reale: accumulo da 3 periodi a 1\n");
    {
        // Periodo 1056, buffer 3 periodi come nel log Windows.
        constexpr std::size_t periodo = 1056;
        namzero::FrameRing r;
        r.reset(periodo * 3);
        std::vector<int32_t> dati(periodo * 3 * kCanale, 0);
        r.push(dati.data(), periodo * 3);
        check("anello pieno (3 periodi)", r.used() == periodo * 3,
              static_cast<long long>(r.used()));

        const std::size_t accumulo = r.used();
        r.discard(accumulo - periodo);
        check("scende a un periodo", r.used() == periodo,
              static_cast<long long>(r.used()));
        // 2 periodi di ritardo in meno: 2112 frame = 44 ms a 48 kHz.
        std::printf("       (ritardo rimosso: %zu frame = %.0f ms a 48 kHz)\n",
                    accumulo - periodo, (accumulo - periodo) * 1000.0 / 48000.0);
    }

    if (g_fail != 0) {
        std::printf("\nframe_ring: %d controlli falliti\n", g_fail);
        return 1;
    }
    std::printf("\nframe_ring: riallineamento corretto\n");
    return 0;
}
