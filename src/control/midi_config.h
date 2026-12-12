#pragma once

#include <array>
#include <vector>
#include <cstddef>
#include <string>

#include "json.hpp"

#include "control/delay_modes.h"
#include "control/drive_types.h"
#include "control/mod_types.h"

namespace namzero {

// Azioni comandabili da un CC. L'ordine e' quello degli slot nella catena:
// serve a indicizzare gli array di stato e i flag di bypass.
enum class MidiAction {
    kGate = 0,
    kComp,
    kFilter,
    kDrive,
    kMod,
    kAmp,
    kIr,
    kDelay,
    kReverb,
    kCount,
};

constexpr std::size_t kMidiActionCount = static_cast<std::size_t>(MidiAction::kCount);

inline const char* midi_action_name(MidiAction a) {
    switch (a) {
        case MidiAction::kGate: return "gate";
        case MidiAction::kComp: return "comp";
        case MidiAction::kFilter: return "filter";
        case MidiAction::kDrive: return "drive";
        case MidiAction::kMod: return "mod";
        case MidiAction::kAmp: return "amp";
        case MidiAction::kIr: return "ir";
        case MidiAction::kDelay: return "delay";
        case MidiAction::kReverb: return "reverb";
        default: return "?";
    }
}

// Un'azione comandata da un CC *oppure* da un Program Change (blocco
// "triggers" di midi.json). Quando c'e', la sua regola prevale sul campo "cc"
// della stessa azione, che resta per i file vecchi. channel 1-16 limita
// l'evento a quel canale MIDI; 0 = qualunque canale (e' il default per i CC dei
// file esistenti, che finora ignoravano il canale).
struct MidiTrigger {
    bool set = false;
    bool is_pc = false;
    int num = -1;
    int channel = 0;
    // Nota del LED della G-Board da accendere con questo comando (0..7).
    // -2 = non specificato, -1 = nessun LED. Non si deriva dal numero: il
    // Program Change di un tasto e la nota del suo LED coincidono solo per gli
    // 8 tasti della pedaliera, gia' coperti da gboard.mod_led/drive_led/
    // boost_led. Per gli altri (es. il delay su PC 11) va scelta a mano.
    int led = -2;
};

// Trigger degli effetti singoli: le selezioni di tipo (mod, drive, delay) e il
// boost. Secondo insieme rispetto alle azioni-slot perche' non accendono uno
// slot ma scelgono *quale* variante usare. Anche loro possono essere comandati
// da un CC o da un PC su un canale preciso: la pedaliera manda PC.
//   indici 0..kModTypeCount-1   -> mod.* (nell'ordine di kModTypeNames)
//   poi kDriveTypeCount         -> drive.fuzz, .klon, .tubescreamer
//   poi kDelayModeCount         -> delay.stereo, .ping_pong, ...
//   ultimo                      -> boost
constexpr std::size_t kSelectTriggerCount =
    kModTypeCount + kDriveTypeCount + kDelayModeCount + 1;

// Array di interi tutti a -1 ("nessun binding"), di qualunque lunghezza.
// Serve perche' `= {-1, -1, -1}` con una size maggiore lascia a ZERO gli
// elementi mancanti: un tipo aggiunto in fondo si troverebbe mappato al CC 0.
template <std::size_t N>
constexpr std::array<int, N> none_bound() {
    std::array<int, N> a{};
    for (std::size_t i = 0; i < N; ++i) a[i] = -1;
    return a;
}

// Tutta la configurazione MIDI, uguale per ogni preset: sta in un file a parte
// (midi.json) proprio perche' cambiarla non deve richiedere ne' un preset nuovo
// ne' una ricompilazione.
struct MidiConfig {
    bool enabled = true;
    std::string device = "hw:XTONE";
    // Ingressi da aprire: se vuoto si usa `device`. Con piu' pedali USB si
    // elencano tutti qui.
    std::vector<std::string> devices;
    // L'XTONE manda l'espressione su CC diversi a seconda del gruppo (7 verde,
    // 4 blu, 1 rosso): si ascoltano tutti.
    std::vector<int> expression_ccs = {7};
    // I footswitch dell'XTONE sono "a stato" (un messaggio per pressione, valore
    // che alterna 127/0). "edge" serve ai controller momentanei.
    std::string switches = "any";

    int expression_cc = 7;
    int expression_min_raw = 0;
    int expression_max_raw = 127;
    bool expression_invert = false;

    double wah_threshold = 0.10;
    double wah_release_threshold = 0.05;
    int wah_engage_ms = 100;
    int wah_release_ms = 500;
    // true = la punta e' la zona spenta (wah acceso verso il tacco).
    bool wah_invert = false;

    // Un CC per azione; -1 = nessun binding. Di default restano legati solo i
    // tre storici, cosi' senza file il comportamento non cambia. Il filter
    // (wah) e' mappabile come gli altri slot: senza CC resta comandato dal
    // solo auto-engage dell'espressione, che e' il comportamento storico.
    std::array<int, kMidiActionCount> slot_cc = {-1, -1, -1, 20, 10, -1, -1, 11, -1};

    // Trigger espliciti (blocco "triggers"): stessa azione, ma con tipo di
    // messaggio e canale scelti. set=false = si usa solo slot_cc.
    std::array<MidiTrigger, kMidiActionCount> triggers{};
    // Trigger delle selezioni di tipo e del boost, indicizzati come
    // kSelectTriggerCount: stessa semantica di `triggers`.
    std::array<MidiTrigger, kSelectTriggerCount> select_triggers{};

    // CC che SELEZIONANO un tipo di modulazione (un tasto per effetto), indicizzati
    // come kModTypeNames. Il wah non c'e' piu' fra i tipi di mod: vive nel
    // blocco filter e si accende solo dal pedale.
    // Riempito tutto a -1 tramite none_bound(): con un inizializzatore
    // esplicito piu' corto della size il resto andrebbe a ZERO, e un tipo
    // aggiunto dopo si troverebbe legato al CC 0 senza che nessuno l'abbia
    // mappato.
    std::array<int, kModTypeCount> mod_select_cc = none_bound<kModTypeCount>();

    // Stessa cosa per il drive: un tasto per modello.
    std::array<int, kDriveTypeCount> drive_select_cc = {-1, -1, -1};

    // Stessa cosa per il delay: un tasto per modo.
    std::array<int, kDelayModeCount> delay_select_cc = {-1, -1, -1};

    // Boost di volume a fine catena, comandato da un CC: valore ASSOLUTO in dB
    // sul gain master (default +6 dB). cc < 0 = disattivato.
    int boost_cc = -1;
    double boost_db = 6.0;

    // G-Board. I pulsanti possono mandare CC (effetti) oppure Program Change
    // (preset): sono due "modi" separati del pedale.
    std::string gboard_device;              // vuoto = nessun LED
    // Ingressi CC: un tasto per tipo, nell'ordine degli array. -1 = disattivato.
    std::array<int, 4> gboard_mod_cc = {-1, -1, -1, -1};    // tremolo/univibe/flanger/phaser
    std::array<int, 3> gboard_drive_cc = {-1, -1, -1};      // fuzz/klon/tubescreamer
    int gboard_boost_cc = -1;               // CC del tasto boost (on/off)
    // NOTE dei LED, indipendenti dai numeri dei CC/PC: la G-Board accende la
    // nota che riceve. La mappa e' 0-based: nota = indice del pulsante fisico
    // (pulsante 1 = nota 0, pulsante 8 = nota 7). -1 = LED non pilotato.
    std::array<int, 4> gboard_mod_led = {0, 1, 2, 3};
    std::array<int, 3> gboard_drive_led = {4, 5, 6};
    int gboard_boost_led = 7;
    // Program Change 0-7 -> slot 0-7, con lo stesso percorso della tastiera
    // (switch_slot/current_slot, .last_slot, flash LED, re-exec). E' il nuovo
    // uso della G-Board in Program mode. Default: spento (canale 1 libero).
    bool gboard_preset_pc = true;
    // I PC-effetto restano disponibili solo con questo flag, per compatibilita'.
    // Default: spento. Canale dedicato (default 9) per non occupare il canale 1.
    bool gboard_pc_effects = false;
    // Canali MIDI (1-16) dei PC: effetti e preset separati, cosi' una pedaliera
    // puo' mandare gli effetti sul canale 9 e i preset sul canale 1.
    int gboard_pc_effects_channel = 9;
    int gboard_pc_preset_channel = 1;
    // Ingressi Program Change storici (deprecati come effetti). Se il campo LED
    // corrispondente non e' nel file, si usano questi valori anche come note
    // LED, come faceva la configurazione precedente. -1 = disattivato.
    // Default: PC 0-3 = mod (tremolo/univibe/flanger/phaser), 4-6 = drive
    // (fuzz/klon/tubescreamer), 7 = boost: stesso ordine fisico dei pulsanti.
    std::array<int, 4> gboard_mod_pc = {0, 1, 2, 3};
    std::array<int, 3> gboard_drive_pc = {4, 5, 6};
    int gboard_boost_pc = 7;
    // Un CC del G-Board che coincide con un altro binding e' un errore: due
    // azioni scattano insieme. Chi lo vuole davvero mette questo a true.
    bool gboard_allow_cc_conflicts = false;
    // Deprecato: era il ritardo del flash LED al cambio preset, ora non
    // c'e' piu' nessun flash (accendeva la nota uguale all'indice dello
    // slot, non uno dei LED degli effetti). Si continua a leggere perche'
    // i midi.json esistenti lo contengono.
    int gboard_flash_ms = 150;

    // Looper: CC del gruppo rosso dell'XTONE (30 toggle, 43 stop, 42 clear).
    int looper_toggle_cc = -1;
    int looper_stop_cc = -1;
    int looper_clear_cc = -1;

    // Percorso della socket del bridge BLE; vuoto = nessun bridge.
    std::string ble_socket;
};

// Percorso di un Program Change della G-Board. Regola unica e testabile:
// 1. preset_pc=true e PC 0-7 -> cambio preset (l'indice e' lo slot);
// 2. altrimenti, se pc_effects=true, i vecchi PC-effetto (*_pc);
// 3. altrimenti il PC viene ignorato.
enum class GboardPcAction {
    kNone = 0,
    kPreset,
    kMod,
    kDrive,
    kBoost,
};

struct GboardPcRoute {
    GboardPcAction action = GboardPcAction::kNone;
    int index = -1;  // slot per kPreset, indice nell'array per kMod/kDrive
};

GboardPcRoute route_gboard_pc(const MidiConfig& cfg, int pc);

// CC che comanda davvero l'azione, oppure -1 se nessuno. Un trigger esplicito
// vince su slot_cc; se il trigger e' un Program Change, l'azione non ha alcun
// CC (la stessa azione non deve avere due comandi insieme).
int effective_action_cc(const MidiConfig& cfg, MidiAction action);

// Indice (0..kMidiActionCount-1) dell'azione comandata dal messaggio, o -1 se
// nessun trigger corrisponde. is_pc distingue Program Change e CC; channel e'
// il canale MIDI 1-16 dell'evento.
int match_trigger(const MidiConfig& cfg, bool is_pc, int num, int channel);

// Come match_trigger, ma per le selezioni di tipo e il boost: ritorna l'indice
// in select_triggers (vedi kSelectTriggerCount) oppure -1.
int match_select_trigger(const MidiConfig& cfg, bool is_pc, int num, int channel);

// Il numero (CC o PC) che comanda un'azione-slot. Serve ai LED della G-Board:
// li' la nota del LED e' il numero del tasto, quindi derivarla dalla mappatura
// evita di doverla configurare a parte (e di tenerla allineata a mano).
int effective_trigger_num(const MidiConfig& cfg, MidiAction action);

// La G-Board ha 8 tasti e 8 LED: le note valide sono 0..7 (pulsante 1 =
// nota 0, pulsante 8 = nota 7). Una nota fuori da questo intervallo non
// accende niente.
constexpr int kGboardLedMax = 7;

// Nota del LED della G-Board per un'azione-slot: quella scritta a mano se
// c'e', altrimenti -1 (nessun LED).
int led_note_for(const MidiConfig& cfg, MidiAction action);

// Nota del LED per una selezione di tipo (indice di select_triggers: mod.*,
// drive.*, delay.*, boost). Accende un LED **solo** la riga che ha un `led`:
// un tipo non mappato non ne prende uno in prestito (con 8 LED e piu'
// funzioni, prendere il primo libero vuol dire accenderne uno sbagliato).
//
// Eccezione: un file che per quel gruppo di tasti (mod, drive, boost) non ha
// NESSUN trigger usa la tabella storica gboard.mod_led / drive_led / boost_led,
// che era l'unico modo di avere i LED prima di "triggers". Appena una riga del
// gruppo viene mappata, il gruppo passa al modo esplicito.
//
// Perche' serve: il LED dei quattro mod era legato all'indice del tipo
// (tremolo=0, univibe=1, flanger=2, phaser=3) e ignorava la mappatura. Chi
// sposta il phaser su un altro LED non poteva: si accendeva sempre il quarto.
int select_led_note(const MidiConfig& cfg, std::size_t select_index);

// Solo la parte effetti legacy (mod_pc/drive_pc/boost_pc), ignorando i preset.
// Si usa per il canale dedicato agli effetti, cosi' i due canali sono separati.
GboardPcRoute route_gboard_pc_effects(const MidiConfig& cfg, int pc);

// false = il file esiste ma non e' valido; err dice cosa. Un file assente non
// e' un errore: si chiama il loader solo se il file c'e'.
bool parse_midi_config(const nlohmann::json& j, MidiConfig& cfg, std::string& err);
bool load_midi_config(const std::string& path, MidiConfig& cfg, std::string& err);

}  // namespace namzero
