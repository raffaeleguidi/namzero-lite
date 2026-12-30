#pragma once

// Stato del preset e tabelle dei tipi. Vive in namespace namzero perche' e'
// motore, non shell del standalone: lo stesso Config e' quello che il plugin
// (vedi PIANO_PLUGIN.md) carichera' dal suo stato. I campi del blocco "audio"
// (device, buffer) restano qui perche' il formato del preset e' uno solo, ma
// una Engine in host non li usa: il device lo possiede chi la ospita.

#include <array>
#include <cstddef>
#include <string>

#include "json.hpp"

#include "control/delay_modes.h"
#include "control/drive_types.h"
#include "control/mod_types.h"
#include "dsp/delay_slot.h"
#include "dsp/drive_slot.h"
#include "dsp/looper_slot.h"
#include "dsp/mod_slot.h"

namespace namzero {

// Indice di slot assente dalla catena: mod e IR sono condizionali (l'IR
// richiede un file caricabile, il mod dipende da pre_amp/post_ir).
constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

// Tutta la configurazione del motore in un posto solo: i flag da riga di
// comando e il file preset sono due modi di riempire questa struttura.
struct Config {
    // audio
    std::string device = "hw:XTONE";
    unsigned rate = 48000;
    unsigned period = 64;
    unsigned periods = 3;
    unsigned input_channel = 0;
    unsigned output_channel = 0;
    // Flag CLI: se impostati vincono sul blocco audio di presets.json.
    bool cli_device_set = false;
    bool cli_buffer_set = false;
    bool cli_periods_set = false;
    bool cli_input_set = false;
    bool cli_output_set = false;
    double gain_db = 0.0;

    // slot
    bool gate_on = false;
    double gate_threshold_db = -55.0;
    double gate_attack_ms = 2.0;
    double gate_release_ms = 120.0;

    bool comp_on = false;
    double comp_threshold_db = -18.0;
    double comp_ratio = 3.0;
    double comp_attack_ms = 10.0;
    double comp_release_ms = 150.0;
    double comp_makeup_db = 3.0;

    bool drive_on = false;
    std::string drive_type = "fuzz";  // fuzz | klon | tubescreamer
    // Un set per tipo: scegliendo un tipo si carica il suo, e il salvataggio
    // li scrive tutti. Vedi control/drive_types.h per i default.
    std::array<namzero::DriveParams, namzero::kDriveTypeCount> drive_params =
        namzero::kDriveParamsDefaults;

    bool mod_on = false;
    std::string mod_type = "tremolo";  // indice in namzero::kModTypeNames
    // Un set per tipo. rate/depth/feedback cambiano molto fra i tipi, quindi
    // non possono essere un valore solo che si trascina da uno all'altro.
    std::array<namzero::ModParams, namzero::kModTypeCount> mod_params =
        namzero::kModParamsDefaults;
    // Dove sta il mod nella catena: prima dell'amplificatore (default, come un
    // pedale vero) oppure dopo la IR. Si applica al caricamento del preset.
    // E' una proprieta' dello slot, non del tipo attivo.
    std::string mod_position = "pre_amp";  // pre_amp | post_ir

    // Set del tipo attivo. Gli indici vengono da mod_type_index/drive_type_index/
    // delay_mode_index, gia' validati al caricamento della config.
    std::size_t mod_cur_index() const {
        const int i = namzero::mod_type_index(mod_type);
        return static_cast<std::size_t>(i < 0 ? 0 : i);
    }
    namzero::ModParams& mod_cur() { return mod_params[mod_cur_index()]; }
    const namzero::ModParams& mod_cur() const { return mod_params[mod_cur_index()]; }

    std::size_t drive_cur_index() const {
        const int i = namzero::drive_type_index(drive_type);
        return static_cast<std::size_t>(i < 0 ? 0 : i);
    }
    namzero::DriveParams& drive_cur() { return drive_params[drive_cur_index()]; }
    const namzero::DriveParams& drive_cur() const {
        return drive_params[drive_cur_index()];
    }

    // FILTER (wah) fisso prima del drive. Nei preset e' sempre spento: lo
    // accende solo l'auto-engage dell'espressione. rate/depth non sono usati
    // dal wah ma restano configurabili (e nello stato/param della UI).
    bool filter_on = false;
    double filter_rate_hz = 1.0;
    double filter_depth = 0.5;
    double filter_q = 3.0;
    double filter_mix = 1.0;          // quota di wet
    double filter_low_hz = 350.0;
    double filter_high_hz = 2200.0;
    double filter_position = 0.5;

    bool amp_on = false;
    std::string amp_file;
    double amp_slim = 0.49;
    // Opzione globale (presets.json -> "nam"."full"): usa sempre il
    // sottomodello piu' grande del modello A2, ignorando lo slim del preset.
    // Sconsigliata su Pi Zero 2W e 3B: il full costa diverse volte il lite.
    bool nam_full = false;
    double amp_trim_db = 0.0;    // livello di uscita dell'amp (nome storico)
    double amp_input_db = 0.0;   // gain in ingresso al modello (spinge il gain)

    bool ir_on = false;
    std::string ir_file;
    unsigned ir_taps = 2048;
    double ir_output_db = 0.0;   // volume di uscita della IR

    bool delay_on = false;
    // Un set per modo: tempo, retroazione, mix e tono non sono gli stessi per
    // stereo e ping-pong. Vedi control/delay_modes.h per i default.
    std::array<namzero::DelayParams, namzero::kDelayModeCount> delay_params =
        namzero::kDelayParamsDefaults;
    std::string delay_mode = "stereo";  // stereo | ping_pong | ping_pong_stereo

    std::size_t delay_cur_index() const {
        const int i = namzero::delay_mode_index(delay_mode);
        return static_cast<std::size_t>(i < 0 ? 0 : i);
    }
    namzero::DelayParams& delay_cur() { return delay_params[delay_cur_index()]; }
    const namzero::DelayParams& delay_cur() const {
        return delay_params[delay_cur_index()];
    }

    bool reverb_on = false;
    double reverb_mix = 0.25;
    double reverb_size = 0.55;
    double reverb_damp = 0.45;

    // EQ grafico globale a 5 bande: vive in presets.json (come gate, boost e
    // auto-engage), non nel preset del singolo slot. Sempre in catena.
    bool eq_on = true;
    std::array<double, 5> eq_gains{0.0, 0.0, 0.0, 0.0, 0.0};
    // Volume globale di fine catena, in dB: vive in presets.json accanto all'EQ
    // ma si applica SEMPRE, anche a EQ spento. Default +6 dB.
    double eq_volume_db = 6.0;
    // Input trim globale, in dB: guadagna il segnale PRIMA della catena (e
    // quindi anche il gain staging di gate/comp/drive/amp). Vive in
    // presets.json (eq.input_db) e si applica sempre. Default 0 dB.
    double eq_input_db = 0.0;

    // Looper: opzione globale in presets.json (blocco "looper"). Con autostart
    // acceso il toggle da fermo mette in attesa e registra alla prima nota.
    bool looper_autostart = false;
    double looper_autostart_threshold_db =
        namzero::LooperSlot::kDefaultAutostartThresholdDb;
    double looper_max_seconds = namzero::LooperSlot::kDefaultMaxSeconds;

    // comportamento
    // La mappa MIDI non sta qui ne' nei preset: vive in midi.json (vedi
    // MidiConfig), cosi' si cambia senza ricompilare e vale per tutti i preset.
    bool print_config = false;  // stampa i valori effettivi letti dagli slot ed esce

    bool stats = false;
    bool help = false;
};

// Blocco "audio" di config/presets.json: la UI lo legge e lo scrive; il
// motore lo usa come fonte di verita' all'avvio (i flag CLI vincono).
inline nlohmann::json audio_json(const Config& c) {
    nlohmann::json a;
    a["device"] = c.device;
    a["buffer"] = c.period;
    a["periods"] = c.periods;
    a["input"] = c.input_channel;
    a["output"] = c.output_channel;
    return a;
}

// Limiti del volume globale (presets.json -> eq.volume_db), in dB.
constexpr double kVolumeMinDb = -24.0;
constexpr double kVolumeMaxDb = 24.0;

// Limiti dell'input trim globale (presets.json -> eq.input_db), in dB.
constexpr double kInputTrimMinDb = -24.0;
constexpr double kInputTrimMaxDb = 24.0;

// Tipi di mod e drive in ordine di ciclo: la stessa tabella serve a validare
// il preset, al tasto che li scorre e al ripristino dello stato del mod.

inline namzero::ModSlot::Type mod_type_enum(int idx) {
    switch (idx) {
        case 1: return namzero::ModSlot::Type::kUnivibe;
        case 2: return namzero::ModSlot::Type::kFlanger;
        case 3: return namzero::ModSlot::Type::kPhaser;
        case 4: return namzero::ModSlot::Type::kChorus;
        default: return namzero::ModSlot::Type::kTremolo;
    }
}

// Nome di ogni tipo dell'enum, indicizzato dal valore dell'enum. Serve alle
// stampe (--print-config, log): una catena di case dimenticata faceva
// stampare "tremolo" per un tipo nuovo. La tabella ha un elemento in piu' di
// kModTypeNames perche' contiene anche il wah, che non e' selezionabile.
constexpr const char* kModEnumNames[] = {"tremolo", "wah",  "univibe",
                                        "flanger",  "phaser", "chorus"};
static_assert(sizeof(kModEnumNames) / sizeof(kModEnumNames[0]) ==
                  namzero::kModTypeCount + 1,
              "kModEnumNames e kModTypeNames devono coprire gli stessi tipi: "
              "aggiungendo un tipo, aggiorna entrambe le tabelle");

inline const char* mod_enum_name(namzero::ModSlot::Type t) {
    const auto i = static_cast<std::size_t>(t);
    return i < sizeof(kModEnumNames) / sizeof(kModEnumNames[0]) ? kModEnumNames[i]
                                                                : "tremolo";
}

inline namzero::DelaySlot::Mode delay_mode_enum(int idx) {
    switch (idx) {
        case 1: return namzero::DelaySlot::Mode::kPingPong;
        case 2: return namzero::DelaySlot::Mode::kPingPongStereo;
        default: return namzero::DelaySlot::Mode::kStereo;
    }
}

inline namzero::DriveSlot::Type drive_type_enum(int idx) {
    switch (idx) {
        case 1: return namzero::DriveSlot::Type::kKlon;
        case 2: return namzero::DriveSlot::Type::kTubescreamer;
        default: return namzero::DriveSlot::Type::kFuzz;
    }
}

}  // namespace namzero
