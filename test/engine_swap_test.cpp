// E6: continuita' del cambio preset in-process. Due preset diversi, la catena
// si sostituisce sotto i blocchi: niente NaN, niente scatto campione-su-
// campione oltre soglia, la vecchia catena viene ritirata (niente perdite) e
// il cfg risultante e' quello del file nuovo. A 48 kHz e 44,1 kHz.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "engine/engine.h"
#include "engine/preset_io.h"

namespace {

void write_file(const std::string& path, const std::string& content) {
    std::ofstream out(path);
    out << content;
}

}  // namespace

int main() {
    int failures = 0;
    auto check = [&](const char* name, bool ok) {
        if (!ok) {
            std::printf("  FAIL %s\n", name);
            ++failures;
        } else {
            std::printf("  ok   %s\n", name);
        }
    };

    char tpl[] = "/tmp/nz-swap-test.XXXXXX";
    char* dir = mkdtemp(tpl);
    const std::string root = dir;
    std::system(("mkdir -p '" + root + "/config/presets'").c_str());

    // p0: drive acceso e spinto; p1: tutto spento. Il passaggio deve essere
    // sfumato, non un gradino.
    write_file(root + "/config/presets/p0.json", R"({"version":1,"slots":{
        "drive":{"on":true,"type":"klon","params":{"klon":{"amount":0.9}}}}})");
    write_file(root + "/config/presets/p1.json", R"({"version":1,"slots":{
        "drive":{"on":false}}})");
    write_file(root + "/config/presets.json",
               R"({"version":1,"slots":["presets/p0.json","presets/p1.json"],
                   "start_slot":0})");

    for (const double rate : {48000.0, 44100.0}) {
        namzero::Engine e;
        e.set_data_root(root);
        e.set_leds_applier([]() {});
        e.set_slot_counter([]() { return 2; });
        e.set_preset_locator([&](int i) -> std::string {
            if (i == 0) return root + "/config/presets/p0.json";
            if (i == 1) return root + "/config/presets/p1.json";
            return {};
        });

        // Preset iniziale: p0
        std::string err;
        check("p0 caricato",
              namzero::load_preset(root + "/config/presets/p0.json", e.cfg, err));
        e.current_slot.store(0);
        e.preset_path = root + "/config/presets/p0.json";
        e.prepare_for(rate, 64);

        const std::size_t frames = 64;
        std::vector<float> buf(frames * 2);
        double phase = 0.0;
        const double omega = 2.0 * 3.14159265358979 * 220.0 / rate;
        bool had_signal = false;
        for (int b = 0; b < 100; ++b) {
            for (std::size_t i = 0; i < frames; ++i) {
                const float v = static_cast<float>(0.5 * std::sin(phase));
                phase += omega;
                buf[i * 2] = v;
                buf[i * 2 + 1] = v;
            }
            e.process_chain(buf.data(), frames);
            for (float v : buf) {
                if (std::fabs(v) > 1e-4f) had_signal = true;
            }
        }
        check("segnale in assenza di swap", had_signal);

        // Cambio preset: p1 (drive off). Il crossfade e' 25 ms: circa
        // rate*0.025/64 blocchi.
        e.pending_preset.store(1);
        e.service_pending_swap();
        check("cfg aggiornato al file nuovo", !e.cfg.drive_on);

        bool nan = false;
        double max_step = 0.0;
        float prev = buf[frames * 2 - 1];  // l'ultimo campione PRE-swap
        int worst_b = -1;
        std::size_t worst_i = 0;
        const int swap_blocks = static_cast<int>(rate * 0.030 / frames) + 2;
        for (int b = 0; b < swap_blocks; ++b) {
            for (std::size_t i = 0; i < frames; ++i) {
                const float v = static_cast<float>(0.5 * std::sin(phase));
                phase += omega;
                buf[i * 2] = v;
                buf[i * 2 + 1] = v;
            }
            e.process_chain(buf.data(), frames);
            for (std::size_t i = 0; i < frames * 2; ++i) {
                const float v = buf[i];
                if (std::isnan(v)) nan = true;
                const double step = static_cast<double>(std::fabs(v - prev));
                if (step > max_step) {
                    max_step = step;
                    worst_b = b;
                    worst_i = i;
                }
                prev = v;
            }
        }
        std::printf("    [rate %.0f: max_step %.4f @blocco %d/%d]\n", rate,
                    max_step, worst_b, swap_blocks);
        check("niente NaN durante lo swap", !nan);
        // Il drive e' spento nel preset nuovo: il segnale esce piu' piccolo
        // del vecchio, la svolta sfumata non produce salti percettibili.
        check("nessun scatto oltre soglia", max_step < 0.35);

        // La vecchia catena va ritirata dal controllo (nel plugin lo fa il
        // tick del GuiClient): qui un giro basta.
        bool retired = false;
        while (auto old = e.swap_retire_one()) retired = true;
        check("catena vecchia ritirata", retired);

        // Di nuovo su p0: il secondo swap ri-usa lo stesso percorso.
        e.pending_preset.store(0);
        e.service_pending_swap();
        check("ritorno a p0", e.cfg.drive_on);

        // I toggle del dispatcher devono agire sulla catena ATTIVA (il bug
        // E6: agivano sul membro `chain`, vuoto nel plugin). Si accende il
        // comp via comando e si verifica lo stato dell'attiva.
        e.handle_command(R"({"cmd":"set","slot":"comp","on":true})");
        check("toggle comp via comando -> attiva",
              e.active_chain()->enabled(e.w.i_comp) == true);
        e.handle_command(R"({"cmd":"set","slot":"comp","on":false})");
        check("toggle comp off -> attiva",
              e.active_chain()->enabled(e.w.i_comp) == false);
    }

    std::printf(failures == 0 ? "tutti i controlli passati\n" : "%d FALLITI\n",
                failures);
    return failures == 0 ? 0 : 1;
}
