#include "engine/chain_build.h"

#include <cstdio>
#include <memory>

#include "engine/data_root.h"

namespace namzero {

void build_chain(const Config& cfg, Chain& chain, ChainWiring& w, std::string& err,
                 const std::string& data_root) {
    // I file citati dal preset sono relativi alla root dati (nel preset il
    // nome resta relativo, cosi' e' portabile fra macchine): qui si converte
    // al percorso assoluto della root passata. Con "." il comportamento e'
    // identico a prima dell'estrazione.
    const auto resolve = [&](const std::string& file) {
        if (file.empty() || file[0] == '/' || data_root == ".") return file;
        return data_join(data_root, file);
    };

    // Ordine della catena: gate -> comp -> drive -> amp -> ir -> reverb.
    // Gli indici si memorizzano man mano: gli slot opzionali sposterebbero gli altri.

    // I parametri vanno applicati allo slot: senza queste chiamate il gate (e
    // il comp) restavano sui default compilati, qualunque cosa dicesse il preset.
    w.i_gate = chain.size();
    {
        auto gt = std::make_unique<namzero::GateSlot>();
        w.gate = gt.get();
        gt->set_threshold_db(static_cast<float>(cfg.gate_threshold_db));
        gt->set_attack_ms(static_cast<float>(cfg.gate_attack_ms));
        gt->set_release_ms(static_cast<float>(cfg.gate_release_ms));
        chain.add(std::move(gt));
    }
    w.i_comp = chain.size();
    {
        auto cp = std::make_unique<namzero::CompSlot>();
        w.comp = cp.get();
        cp->set_threshold_db(static_cast<float>(cfg.comp_threshold_db));
        cp->set_ratio(static_cast<float>(cfg.comp_ratio));
        cp->set_attack_ms(static_cast<float>(cfg.comp_attack_ms));
        cp->set_release_ms(static_cast<float>(cfg.comp_release_ms));
        cp->set_makeup_db(static_cast<float>(cfg.comp_makeup_db));
        chain.add(std::move(cp));
    }
    // FILTER (wah) fisso: seconda istanza di ModSlot, sempre in catena.
    // Nei preset e' spento (lo accende solo l'auto-engage dell'espressione), ma
    // esiste da subito cosi' il pedale puo' comandarlo in qualunque momento.
    w.i_filter = chain.size();
    {
        auto fl = std::make_unique<namzero::ModSlot>();
        w.filter = fl.get();
        fl->set_type(namzero::ModSlot::Type::kWah);
        fl->set_rate_hz(static_cast<float>(cfg.filter_rate_hz));
        fl->set_depth(static_cast<float>(cfg.filter_depth));
        fl->set_wah_q(static_cast<float>(cfg.filter_q));
        fl->set_wah_mix(static_cast<float>(cfg.filter_mix));
        fl->set_wah_low_hz(static_cast<float>(cfg.filter_low_hz));
        fl->set_wah_high_hz(static_cast<float>(cfg.filter_high_hz));
        fl->set_position(static_cast<float>(cfg.filter_position));
        chain.add(std::move(fl));
    }

    w.i_drive = chain.size();
    {
        auto dr = std::make_unique<namzero::DriveSlot>();
        w.drive = dr.get();
        dr->set_type(drive_type_enum(namzero::drive_type_index(cfg.drive_type)));
        dr->set_drive(static_cast<float>(cfg.drive_cur().amount));
        dr->set_tone(static_cast<float>(cfg.drive_cur().tone));
        dr->set_level_db(static_cast<float>(cfg.drive_cur().level_db));
        dr->set_blend(static_cast<float>(cfg.drive_cur().blend));
        dr->set_mid_db(static_cast<float>(cfg.drive_cur().mid_db));
        dr->set_low_db(static_cast<float>(cfg.drive_cur().low_db));
        chain.add(std::move(dr));
    }

    // Il mod sta prima dell'amplificatore (default) o dopo la IR: la catena si
    // costruisce all'avvio, quindi la scelta si applica caricando il preset.
    const bool mod_pre_amp = cfg.mod_position == "pre_amp";
    auto add_mod = [&]() {
        w.i_mod = chain.size();
        auto mod = std::make_unique<namzero::ModSlot>();
        w.mod = mod.get();
        mod->set_type(mod_type_enum(namzero::mod_type_index(cfg.mod_type)));
        mod->set_rate_hz(static_cast<float>(cfg.mod_cur().rate_hz));
        mod->set_depth(static_cast<float>(cfg.mod_cur().depth));
        mod->set_fx_mix(static_cast<float>(cfg.mod_cur().fx_mix));
        mod->set_feedback(static_cast<float>(cfg.mod_cur().feedback));
        mod->set_level_db(static_cast<float>(cfg.mod_cur().level_db));
        chain.add(std::move(mod));
    };
    if (mod_pre_amp) add_mod();

    w.i_amp = chain.size();
    // gear_type del modello caricato: serve allo stato live e al salvataggio
    // del preset. Puntatore e non copia, cosi' e' nullptr quando l'amp non e'
    // caricato (modello assente -> slot in bypass).
    // has_amp dice se il preset lo RICHIEDE (comportamento storico: lo stato
    // "on" e la descrizione della catena lo riportano anche se il load e'
    // fallito); w.amp resta nullptr quando il load e' fallito.
    const bool has_amp = cfg.amp_on && !cfg.amp_file.empty();
    w.has_amp = has_amp;
    // slim effettivo: con "Run A2 Full" si chiede sempre la taglia massima,
    // qualunque valore abbia il preset. 1.0 e' il massimo per contratto di
    // SlimmableModel, quindi vale per ogni A2 slimmable.
    const double amp_slim_eff = cfg.nam_full ? 1.0 : cfg.amp_slim;
    if (has_amp) {
        auto amp = std::make_unique<namzero::NamSlot>();
        const std::string amp_path = resolve(cfg.amp_file);
        if (!amp->load(amp_path, amp_slim_eff, err)) {
            // Un modello assente non deve fermare il motore. Uscire con errore
            // lasciava la web UI senza socket di controllo: finestra aperta,
            // controlli muti, e nessun indizio che il problema fosse un file
            // mancante. Si prosegue con lo slot in bypass: la catena resta
            // usabile e la UI puo' caricare il modello o cambiare preset.
            std::fprintf(stderr,
                         "amp: %s\n"
                         "     lo slot ampli e' in BYPASS: carica il modello "
                         "(Impostazioni > File) o\n"
                         "     scegli un preset il cui modello esista.\n",
                         err.c_str());
            chain.add(std::make_unique<namzero::GainSlot>(0.0f));
        } else {
            w.amp = amp.get();
            w.amp_gear = &w.amp->gear_type();
            w.amp->set_output_db(cfg.amp_trim_db);
            w.amp->set_input_db(cfg.amp_input_db);
            if (!w.amp->gear_type().empty()) {
                std::printf("amp: gear_type=%s\n", w.amp->gear_type().c_str());
            }
            std::printf("amp: %s | slim %.2f%s%s | gain modello %.2f | trim %+.1f dB\n",
                        amp_path.c_str(), amp_slim_eff,
                        cfg.nam_full ? " (A2 Full)" : "",
                        w.amp->slimmable() ? "" : " (non slimmable)", w.amp->model_gain(),
                        cfg.amp_trim_db);
            chain.add(std::move(amp));
        }
    } else {
        chain.add(std::make_unique<namzero::GainSlot>(0.0f));
    }

    w.has_ir = cfg.ir_on && !cfg.ir_file.empty();
    if (w.has_ir) {
        w.i_ir = chain.size();
        auto ir = std::make_unique<namzero::IrSlot>();
        w.ir = ir.get();
        const std::string ir_path = resolve(cfg.ir_file);
        if (!ir->load(ir_path, cfg.ir_taps, err)) {
            // Stesso criterio del modello ampli: si avvisa e si va avanti senza
            // IR, invece di far morire il motore per un file mancante.
            // (Nella fabbrica originale il puntatore restava impostato prima
            // del load e pendeva se il load falliva: qui lo si azzera. Il
            // guard "!= nullptr" dei lettori lo tratta come assente.)
            std::fprintf(stderr,
                         "IR: %s\n"
                         "     lo slot IR e' disattivato per questo preset.\n",
                         err.c_str());
            w.i_ir = kNoSlot;
            w.ir = nullptr;
        } else {
            ir->set_output_db(cfg.ir_output_db);
            std::printf("IR: %s | %zu tap (%.1f ms @ 48 kHz) | out %+.1f dB\n",
                        ir_path.c_str(), ir->taps(),
                        static_cast<double>(ir->taps()) * 1000.0 / 48000.0,
                        cfg.ir_output_db);
            chain.add(std::move(ir));
        }
    }

    if (!mod_pre_amp) add_mod();

    // Delay e riverbero esistono sempre, anche se spenti: cosi' il tasto di
    // bypass funziona con qualunque preset, invece di non fare nulla in silenzio.
    w.i_delay = chain.size();
    {
        auto dl = std::make_unique<namzero::DelaySlot>();
        w.delay = dl.get();
        dl->set_time_ms(static_cast<float>(cfg.delay_cur().time_ms));
        dl->set_feedback(static_cast<float>(cfg.delay_cur().feedback));
        dl->set_mix(static_cast<float>(cfg.delay_cur().mix));
        dl->set_tone(static_cast<float>(cfg.delay_cur().tone));
        if (cfg.delay_mode == "ping_pong") {
            dl->set_mode(namzero::DelaySlot::Mode::kPingPong);
        } else if (cfg.delay_mode == "ping_pong_stereo") {
            dl->set_mode(namzero::DelaySlot::Mode::kPingPongStereo);
        } else {
            dl->set_mode(namzero::DelaySlot::Mode::kStereo);
        }
        chain.add(std::move(dl));
    }

    w.i_reverb = chain.size();
    {
        auto rv = std::make_unique<namzero::ReverbSlot>();
        w.reverb = rv.get();
        rv->set_wet(static_cast<float>(cfg.reverb_mix));
        rv->set_room_size(static_cast<float>(cfg.reverb_size));
        rv->set_damp(static_cast<float>(cfg.reverb_damp));
        chain.add(std::move(rv));
    }

    // Looper a fine catena: buffer preallocato all'avvio (default 60 s stereo,
    // configurabile con looper.max_seconds). Autostart e soglia sono opzioni
    // globali lette da presets.json e modificabili dal vivo.
    {
        auto lp = std::make_unique<namzero::LooperSlot>(cfg.looper_max_seconds);
        w.looper = lp.get();
        w.looper->set_autostart(cfg.looper_autostart);
        w.looper->set_autostart_threshold_db(cfg.looper_autostart_threshold_db);
        chain.add(std::move(lp));
    }

    // EQ globale a 5 bande: sempre presente, ultimo stadio della catena (dopo
    // riverbero e looper), prima del gain master/boost. L'on/off passa da
    // chain.set_enabled come gli altri slot.
    w.i_eq = chain.size();
    {
        auto eq = std::make_unique<namzero::EqSlot>();
        w.eq = eq.get();
        for (std::size_t i = 0; i < cfg.eq_gains.size(); ++i) {
            eq->set_gain(static_cast<int>(i), static_cast<float>(cfg.eq_gains[i]));
        }
        chain.add(std::move(eq));
    }
}

}  // namespace namzero
