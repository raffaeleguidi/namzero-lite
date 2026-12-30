#pragma once

// Pianello di controllo del motore (PIANO_PLUGIN.md, passo 1 E2): catena,
// stato del preset, comandi della UI e socket di controllo. La shell del
// standalone (src/main.cpp) tiene device audio, MIDI da device, LED G-Board,
// tastiera e il re-exec; il plugin terrà solo il wrapper. I comandi JSON sono
// lo stesso protocollo di sempre: il dispatcher vive qui, in un solo posto.
//
// I membri portano gli stessi nomi che avevano le variabili in main.cpp: i
// corpi spostati (build_state -> state_snapshot, handle_ctl -> handle_command)
// restano verbatim e main.cpp si lega ai membri con reference locali.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "control/control_socket.h"
#include "control/midi_config.h"
#include "dsp/chain.h"
#include "dsp/meter.h"
#include "dsp/tuner.h"
#include "engine/chain_build.h"
#include "engine/gui_client.h"
#include "engine/swap.h"

namespace namzero {

class Engine {
public:
    Engine();

    // Identita' stabile dell'istanza per il canale GUI: "pid-N" con N =
    // contatore in-process. Il pid da solo non basta a distinguere due
    // Engine nello stesso host (il processo e' uno, le istanze sono N).
    const std::string& gui_iid() const { return gui_iid_; }

    // ---- stato condiviso con la shell (reference locali in main.cpp) ----
    Config cfg;
    Chain chain;
    ChainWiring w;
    MidiConfig midi_cfg;
    std::string preset_path;

    std::atomic<int> current_slot{0};
    // Slot richiesto da tasto, Program Change o comando "slot": il consumatore
    // decide cosa farne (standalone: execv; plugin: swap in-process, E6).
    std::atomic<int> pending_preset{-1};
    std::atomic<int> ae_rev{0};  // cambia quando la UI tocca l'auto-engage

    // Gain master: base (gain_db del preset) * volume globale * boost.
    // base_master_ va impostato dalla shell dopo il caricamento del preset.
    float base_master_ = 1.0f;
    std::atomic<float> master_gain{1.0f};
    // Volume globale (eq.volume_db): si somma sempre al gain master.
    std::atomic<float> volume_db{6.0f};
    // Input trim globale (eq.input_db): guadagno lineare applicato all'ingresso
    // PRIMA della catena, piu' il valore in dB per lo snapshot.
    std::atomic<float> input_trim_db{0.0f};
    std::atomic<float> input_gain{1.0f};
    // Il boost e' un'opzione generale: protetto da ctrl_mtx come prima.
    bool boost_on = false;

    std::atomic<bool> tuner_on{false};
    std::atomic<bool> tuner_muted{false};
    std::atomic<double> tuner_reference_hz{kTunerRefDefault};
    std::atomic<int> tuner_transpose{0};
    // Ultima lettura grezza del rilevatore: il thread di analisi la scrive, il
    // thread ctl la legge per lo snapshot (nota e cent li' calcolati).
    std::mutex tuner_mtx;
    TunerPitch tuner_reading;

    // Misuratore di uscita in dBFS, pubblicato dal thread audio della shell.
    std::atomic<float> meter_level_db{Meter::kFloor};
    std::atomic<float> meter_peak_db{Meter::kFloor};

    // Ultimo evento MIDI ricevuto e diagnostica (MIDI learn della web UI).
    std::atomic<uint64_t> g_midi_seq{0};
    std::atomic<int> g_midi_kind{0};     // 0 = CC, 1 = Program Change
    std::atomic<int> g_midi_num{-1};
    std::atomic<int> g_midi_value{0};
    std::atomic<int> g_midi_channel{0};
    std::atomic<uint64_t> g_midi_events{0};
    std::atomic<uint64_t> g_midi_unmatched{0};
    std::atomic<int> g_midi_unmatched_num{-1};
    std::atomic<int> g_midi_unmatched_channel{0};
    std::atomic<int> g_midi_unmatched_kind{0};
    void midi_note_unmatched(int num, int channel, bool is_pc);

    // Serializza le mutazioni di cfg/chain fra shell e dispatcher.
    std::mutex ctrl_mtx;

    // Chiede, fuori dal lock di controllo, di salvare il preset e ricaricarlo
    // (parametri che ricostruiscono uno slot, es. i tap della IR).
    std::atomic<bool> pending_reload_after_save{false};

    // ---- injection dalla shell ----
    // Pezzo di stato che appartiene al device (audio aperto, xrun, LED
    // G-Board): la shell lo fornisce come JSON {"audio": {...},
    // "gboard_leds": [...]} e lo snapshot lo incorpora. Il plugin fornisce
    // quello del host (device="host", rate del processo...).
    void set_host_provider(std::function<nlohmann::json()> fn) {
        host_state_fn_ = std::move(fn);
    }
    // Numero di preset validi (dal presets.json della shell).
    void set_slot_counter(std::function<int()> fn) {
        slot_count_fn_ = std::move(fn);
    }
    // L'applicazione dei LED e' un effetto del device (G-Board): la shell
    // passa la sua apply_leds e il dispatcher la chiama dal proprio thread,
    // come faceva la lambda handle_ctl prima dell'estrazione.
    void set_leds_applier(std::function<void()> fn) {
        leds_fn_ = std::move(fn);
    }
    // Radice dei dati (modelli, IR, preset). "." = cwd, il comportamento del
    // device; il plugin passera' la sua root per-utente (E3).
    void set_data_root(const std::string& root) { data_root_ = root; }
    const std::string& data_root() const { return data_root_; }
    std::string resolve_data(const std::string& rel) const {
        return (data_root_.empty() || data_root_ == ".") ? rel
                                                         : data_root_ + "/" + rel;
    }

    // ---- socket per la GUI ----
    // Il plugin e' sempre CLIENT verso il server GUI (porta fissa kGuiPort,
    // vedi gui_client.h): sulla stessa connessione passano lo stato spinto e
    // i comandi. Funziona dentro gli host sandboxati, dove il listener non e'
    // possibile (GarageBand: connessioni rifiutate, 2026-12-17).
    void start_gui_client(unsigned port = kGuiPort) {
        if (!gui_client_) {
            gui_client_ = std::make_unique<GuiClient>();
            gui_client_->start(this, port);
        }
    }
    void stop_gui_client() {
        if (gui_client_) {
            gui_client_->stop();
            gui_client_.reset();
        }
    }
    bool gui_client_connected() const {
        return gui_client_ && gui_client_->connected();
    }
    static int self_pid();

    // ---- ciclo audio e cambio preset in-process (E6) ----
    // Costruisce la catena dal cfg corrente e la installa come attiva. Chiamo
    // al prepareToPlay del wrapper (e a ogni cambio di rate del host): la
    // costruzione avviene fuori dal thread audio.
    void prepare_for(double sample_rate, std::size_t max_frames);
    // Processa un blocco attraverso la catena pubblicata, con il crossfade
    // se una nuova catena e' in arrivo. Solo thread audio.
    void process_chain(float* interleaved, std::size_t frames);
    // slot -> file del preset (relativo o assoluto). Vuoto = slot assente.
    void set_preset_locator(std::function<std::string(int)> fn) {
        preset_locator_ = std::move(fn);
    }

    // Toggle on/off di uno slot dal dispatcher: agisce sulla catena che sta
    // suonando (swap nel plugin; il membro `chain` nel standalone, che non
    // usa lo swap). Il nome lungo perche' nel corpo spostato verbatim il
    // vecchio `chain.set_enabled` e' il bug che non toccava l'audio del
    // plugin (E6: la catena processata vive nel ChainSwap).
    void set_enabled_on_active(std::size_t index, bool on) {
        Chain* c = swap_.audio_current();
        if (c == nullptr) c = &chain;
        c->set_enabled(index, on);
    }

    // Opzioni globali di presets.json: gate, boost, eq, tuner, looper, nam,
    // autoengage. Le applica a cfg/midi_cfg/atomici con la stessa precedenza
    // del standalone (il valore del file vince sui default compilati; on/mute
    // del tuner NON si persistono). Chiamata dal wrapper al costruttore e a
    // ogni cambio preset in-process (service_pending_swap).
    void apply_globals_from_file();
    // La catena attiva dichiara la sua latenza (per setLatencySamples).
    std::size_t chain_latency() const;
    // Chiamato dal controllo dopo ogni installazione: il wrapper aggiorna
    // setLatencySamples e qualunque cosa dipenda dalla catena.
    void set_chain_changed_hook(std::function<void()> fn) {
        chain_changed_ = std::move(fn);
    }
    // La catena attiva (per latenza, wiring, e verifica dello stato degli
    // slot). Nel plugin e' quella posseduta dal ChainSwap.
    Chain* active_chain() { return swap_.audio_current(); }
    const Chain* active_chain() const { return swap_.audio_current(); }

    // Consuma la richiesta pendente e pubblica la catena nuova; poi ritira
    // una catena finita per blocco (la distruzione avviene qui, fuori dal
    // thread audio).
    void service_pending_swap();
    std::unique_ptr<Chain> swap_retire_one() { return swap_.collect_retired(); }

    // ---- protocollo ----
    // Snapshot JSON dello stato live: stessa forma di build_state.
    std::string state_snapshot();
    // Un comando JSON dalla UI (stesso protocollo). Gli esiti che toccano il
    // processo (re-exec, ricariche) finiscono in pending_preset, che la shell
    // consuma: la Engine non esce mai dal processo da sola.
    void handle_command(const std::string& line);

    void update_master();
    void update_input_trim();
    void push_mod_params();
    void push_drive_params();
    void push_delay_params();

    // ---- socket di controllo ----
    // Due passi come nel standalone: open a startup, loop piu' avanti (dopo
    // che chain e device sono pronti).
    bool open_ctl(const std::string& path, std::string& err) {
        return ctl.listen(path, err);
    }
    bool open_ctl_loopback(const std::string& port_file, std::string& err,
                           std::string& endpoint) {
        return ctl.listen_loopback(port_file, err, endpoint);
    }
    void start_ctl_loop();
    void stop_ctl();

private:
    void run_leds() {
        if (leds_fn_) leds_fn_();
    }

    ControlSocket ctl;
    std::thread ctl_thread_;
    std::atomic<bool> ctl_stop_{false};
    std::unique_ptr<GuiClient> gui_client_;

    std::function<nlohmann::json()> host_state_fn_;
    std::function<int()> slot_count_fn_;
    std::function<void()> leds_fn_;
    std::function<std::string(int)> preset_locator_;
    std::function<void()> chain_changed_;
    std::string data_root_ = ".";
    std::string gui_iid_;

    // Swap in-process (E6): le catene del plugin vivono qui, non nel membro
    // `chain` (che resta della shell standalone).
    ChainSwap swap_;
    double current_rate_ = 48000.0;
    std::size_t current_max_frames_ = 512;
    std::vector<float> scratch_in_;   // copia dell'input per la vecchia catena
    std::vector<float> scratch_old_;  // uscita della vecchia durante il fade

    // Messaggi sconosciuti (parametri e comandi) con deduplica: la UI puo'
    // ripeterli a raffica (trascinamento manopole) senza riempire il log.
    std::mutex unknown_mtx;
    std::set<std::string> seen_unknown;
    void log_unknown(const std::string& msg);
    void unknown_param(const std::string& slot, const std::string& key);
};

}  // namespace namzero
