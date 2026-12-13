#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <array>
#include <vector>

#if defined(_WIN32)
// Shim POSIX minimo (WIN_PLAN.md F4): il motore e' scritto per POSIX e su
// Windows cambia solo il modo di prendere il lock, aprire il socket di
// controllo, ri-eseguirsi e leggere la console. Catena DSP, preset e web UI
// sono identici.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <conio.h>
#include <io.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/file.h>
#include <termios.h>
#include <unistd.h>
#endif

// Il motore parla con una sola interfaccia audio: cambia il backend sotto,
// non il codice che lo usa.
#if defined(__APPLE__)
#include <mach-o/dyld.h>

#include "audio/coreaudio_io.h"
#elif defined(_WIN32)
#include "audio/wasapi_io.h"
#else
#include <alsa/asoundlib.h>

#include "audio/alsa_io.h"
#endif
#include "audio/rt.h"
#include "dsp/chain.h"
#include "dsp/comp_slot.h"
#include "dsp/drive_slot.h"
#include "dsp/gain_slot.h"
#include "dsp/gate_slot.h"
#include "dsp/ir_slot.h"
#include "dsp/nam_slot.h"
#include "dsp/delay_slot.h"
#include "dsp/eq_slot.h"
#include "dsp/looper_slot.h"
#include "dsp/meter.h"
#include "dsp/reverb_slot.h"
#include "dsp/tuner.h"
// MIDI: rawmidi su Linux, CoreMIDI su macOS, WinMM su Windows. Le classi
// hanno lo stesso nome e la stessa interfaccia, quindi chi le usa non cambia.
#if defined(__APPLE__)
#include "control/coremidi.h"
#elif defined(_WIN32)
#include "control/winmm_midi.h"
#else
#include "control/midi.h"
#endif
#include "control/midi_config.h"
#include "control/delay_modes.h"
#include "control/drive_types.h"
#include "control/mod_types.h"
#include "control/presets_config.h"
#include "control/slot_params.h"
#include "control/control_socket.h"
#if !defined(__APPLE__) && !defined(_WIN32)
#include "control/midi_output.h"
#endif
#include "control/midi_socket.h"
#include "control/switch_debounce.h"
#include "control/wah_autoengage.h"
#include "dsp/mod_slot.h"
#include "json.hpp"

namespace {

std::atomic<bool> g_running{true};

// Indice che significa "slot assente": 0 non va bene, perche' il gate e' l'indice 0.
constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

void on_signal(int /*sig*/) { g_running.store(false); }

#if defined(_WIN32)
// Su Windows SIGINT arriva solo se un processo la manda (GenerateConsoleCtrlEvent);
// Ctrl+C su una console e' un evento della console, non un segnale. Il gestore
// gira su un thread di sistema e deve solo abbassare il flag, come on_signal.
// CTRL_CLOSE/LOGOFF/SHUTDOWN: dopo aver fermato il motore si restituisce FALSE
// perche' Windows chiuda comunque la console (TRUE la bloccherebbe).
BOOL WINAPI on_console_ctrl(DWORD type) {
    switch (type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
            g_running.store(false);
            return TRUE;
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_running.store(false);
            return FALSE;
        default:
            return FALSE;
    }
}

// Cartella temporanea dell'utente (%TEMP%, poi %TMP%): e' il posto dove su
// Windows stanno lock e socket, che su POSIX stanno in /tmp.
std::string win_temp_dir() {
    wchar_t buf[32768] = {0};
    for (const wchar_t* name : {L"TEMP", L"TMP"}) {
        const DWORD n = GetEnvironmentVariableW(name, buf, sizeof(buf) / sizeof(buf[0]));
        if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
            const int need = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
            if (need > 1) {
                std::string out(static_cast<std::size_t>(need - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, buf, -1, &out[0], need, nullptr, nullptr);
                if (!out.empty()) return out;
            }
        }
    }
    return ".";
}

std::wstring win_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return std::wstring();
    std::wstring out(static_cast<std::size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], n);
    return out;
}

// Lock di istanza singola su Windows: CreateFileW + LockFileEx sullo stesso
// file che su POSIX prende flock. Il contenuto (il PID) si legge con ReadFile
// perche' pread non esiste.
//
// Nota che vale per il re-exec: su POSIX execv tiene il processo e il lock
// CLOEXEC si chiude dentro l'exec; su Windows il padre deve rilasciare il lock
// PRIMA di CreateProcessW, perche' il PID cambia e il figlio deve poterlo
// riprendere. Il figlio ritenta per ~2 s se NAMZERO_REEXEC=1 (lo mette il
// padre): senza, vincerebbe la corsa contro l'uscita del padre e morirebbe con
// "un'altra istanza e' gia' in esecuzione".
class EngineLock {
public:
    ~EngineLock() { release(); }

    // true se il lock e' nostro (o se il lock non e' proprio apribile, come su
    // POSIX quando open() fallisce: il motore parte lo stesso). false con
    // owner pieno = un'altra istanza lo tiene; err pieno = errore di sistema.
    bool acquire(const std::string& path, std::string& owner, std::string& err) {
        const std::wstring wpath = win_wide(path);
        const int attempts = reexec_child() ? 30 : 1;
        for (int i = 0; i < attempts; ++i) {
            HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err = "lock " + path + ": impossibile aprire il file (codice " +
                      std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
                return true;   // come POSIX: senza file si prosegue senza lock
            }
            OVERLAPPED ov{};
            if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                           &ov)) {
                handle_ = h;
                write_pid(path);
                return true;
            }
            const DWORD e = GetLastError();
            owner = read_pid(path);
            CloseHandle(h);
            if (e != ERROR_LOCK_VIOLATION && e != ERROR_IO_PENDING) {
                err = "lock " + path + ": LockFileEx fallita (codice " +
                      std::to_string(static_cast<unsigned long>(e)) + ")";
                return true;
            }
            if (i + 1 < attempts) Sleep(100);
        }
        return false;
    }

    void release() {
        if (handle_ == nullptr) return;
        HANDLE h = static_cast<HANDLE>(handle_);
        OVERLAPPED ov{};
        UnlockFileEx(h, 0, 1, 0, &ov);
        CloseHandle(h);
        handle_ = nullptr;
    }

private:
    static bool reexec_child() {
        const char* env = std::getenv("NAMZERO_REEXEC");
        return env != nullptr && env[0] != '\0';
    }

    static std::string read_pid(const std::string& path) {
        HANDLE h = CreateFileW(win_wide(path).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return "";
        char buf[32] = {0};
        DWORD got = 0;
        ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
        CloseHandle(h);
        std::string out(buf, got);
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return out;
    }

    void write_pid(const std::string&) {
        if (handle_ == nullptr) return;
        HANDLE h = static_cast<HANDLE>(handle_);
        const std::string pid = std::to_string(GetCurrentProcessId());
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
        DWORD written = 0;
        WriteFile(h, pid.data(), static_cast<DWORD>(pid.size()), &written, nullptr);
    }

    void* handle_ = nullptr;   // HANDLE
};

#else  // POSIX

// Stesso contratto della versione Windows, con flock. E' il codice che c'era
// prima, spostato in una classe per avere un solo punto di chiamata.
class EngineLock {
public:
    ~EngineLock() { release(); }

    bool acquire(const std::string& path, std::string& owner, std::string& err) {
        (void)err;
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
        if (fd_ < 0) return true;   // come prima: senza file si prosegue
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            char buf[32] = {0};
            const ssize_t got = ::pread(fd_, buf, sizeof(buf) - 1, 0);
            if (got > 0) owner = buf;
            return false;
        }
        const std::string pid = std::to_string(::getpid());
        ::ftruncate(fd_, 0);
        ::pwrite(fd_, pid.c_str(), pid.size(), 0);
        return true;
    }

    void release() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

#endif  // _WIN32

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
nlohmann::json audio_json(const Config& c) {
    nlohmann::json a;
    a["device"] = c.device;
    a["buffer"] = c.period;
    a["periods"] = c.periods;
    a["input"] = c.input_channel;
    a["output"] = c.output_channel;
    return a;
}

// Blocco audio di config/presets.json. Si legge a parte (come eq/tuner/boost)
// perche' e' un'opzione globale, non un parametro del singolo preset. Un
// valore scritto male non deve impedire l'avvio: si avvisa e si usa il default.
struct AudioFileConfig {
    namzero::AudioSettings settings;
    bool present = false;
};

AudioFileConfig load_audio_block(const std::string& path) {
    AudioFileConfig out;
    std::ifstream in(path);
    if (!in) return out;
    nlohmann::json j;
    try {
        in >> j;
    } catch (...) {
        return out;  // il JSON rotto e' gia' segnalato da load_presets_config
    }
    if (!j.is_object() || !j.contains("audio")) return out;
    const auto& a = j["audio"];
    if (!a.is_object()) {
        std::fprintf(stderr, "presets.json: \"audio\" deve essere un oggetto, uso i default\n");
        return out;
    }
    out.present = true;
    if (a.contains("device")) {
        if (!a["device"].is_string()) {
            std::fprintf(stderr, "presets.json: audio.device deve essere una stringa\n");
        } else {
            std::string dev = a["device"].get<std::string>();
            const auto b = dev.find_first_not_of(" \t\r\n");
            const auto e = dev.find_last_not_of(" \t\r\n");
            dev = (b == std::string::npos) ? std::string{} : dev.substr(b, e - b + 1);
            if (dev.empty()) {
                std::fprintf(stderr,
                             "presets.json: audio.device vuoto, uso hw:XTONE\n");
            } else if (dev.size() > 128) {
                std::fprintf(stderr,
                             "presets.json: audio.device troppo lungo, uso hw:XTONE\n");
            } else {
                out.settings.device = dev;
            }
        }
    }
    const auto get_uint = [&](const char* key, unsigned lo, unsigned hi,
                              unsigned& dst) {
        if (!a.contains(key)) return;
        if (!a[key].is_number_integer()) {
            std::fprintf(stderr,
                         "presets.json: audio.%s deve essere un intero, uso %u\n",
                         key, dst);
            return;
        }
        const long long raw = a[key].get<long long>();
        long long v = raw;
        if (v < static_cast<long long>(lo) || v > static_cast<long long>(hi)) {
            v = std::clamp(v, static_cast<long long>(lo),
                           static_cast<long long>(hi));
            std::fprintf(stderr,
                         "presets.json: audio.%s=%lld fuori da %u..%u, uso %lld\n",
                         key, raw, lo, hi, v);
        }
        dst = static_cast<unsigned>(v);
    };
    get_uint("buffer", namzero::kAudioBufferMin, namzero::kAudioBufferMax,
             out.settings.buffer);
    get_uint("periods", namzero::kAudioPeriodsMin, namzero::kAudioPeriodsMax,
             out.settings.periods);
    get_uint("input", namzero::kAudioInputMin, namzero::kAudioInputMax,
             out.settings.input);
    get_uint("output", namzero::kAudioOutputMin, namzero::kAudioOutputMax,
             out.settings.output);
    return out;
}

// Limiti del volume globale (presets.json -> eq.volume_db), in dB.
constexpr double kVolumeMinDb = -24.0;
constexpr double kVolumeMaxDb = 24.0;

// Tipi di mod e drive in ordine di ciclo: la stessa tabella serve a validare
// il preset, al tasto che li scorre e al ripristino dello stato del mod.




namzero::ModSlot::Type mod_type_enum(int idx) {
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

const char* mod_enum_name(namzero::ModSlot::Type t) {
    const auto i = static_cast<std::size_t>(t);
    return i < sizeof(kModEnumNames) / sizeof(kModEnumNames[0]) ? kModEnumNames[i]
                                                                : "tremolo";
}


namzero::DelaySlot::Mode delay_mode_enum(int idx) {
    switch (idx) {
        case 1: return namzero::DelaySlot::Mode::kPingPong;
        case 2: return namzero::DelaySlot::Mode::kPingPongStereo;
        default: return namzero::DelaySlot::Mode::kStereo;
    }
}

namzero::DriveSlot::Type drive_type_enum(int idx) {
    switch (idx) {
        case 1: return namzero::DriveSlot::Type::kKlon;
        case 2: return namzero::DriveSlot::Type::kTubescreamer;
        default: return namzero::DriveSlot::Type::kFuzz;
    }
}

struct Stats {
    std::atomic<uint64_t> blocks{0};
    std::atomic<uint64_t> xruns{0};      // errori di read/write recuperati (ALSA)
    std::atomic<uint64_t> max_us{0};     // peggiore elaborazione dell'intervallo
    // Byte persi/riempiti di silenzio dentro gli anelli dei backend che non
    // possono segnalare l'errore al chiamante (CoreAudio). Sono i click veri:
    // un blocco perso in cattura o un buco in uscita e' una discontinuita'.
    std::atomic<uint64_t> ring_over{0};
    std::atomic<uint64_t> ring_under{0};
    std::atomic<uint64_t> worst_us{0};   // peggiore dall'avvio (per lo stato)
};

void usage() {
    std::puts(
        "namzero-lite - motore audio realtime per chitarra\n"
        "\n"
        "Uso: namzero-lite [--preset file.json] | [opzioni]\n"
        "\n"
        "  -p, --preset <file>  carica un preset JSON (alternativo agli altri flag)\n"
        "  --list-midi-devices  elenca le porte MIDI viste dal sistema (JSON)\n"
        "  --device <nome>      device audio (default da config/presets.json;\n"
        "                       su Linux un PCM ALSA tipo hw:XTONE, su macOS il\n"
        "                       nome del device o \"default\")\n"
        "  --rate <hz>          legacy: il motore usa sempre 48000 Hz\n"
        "  --buffer <frame>     frame per periodo (default 64)\n"
        "  --periods <n>        periodi nel buffer (default 3)\n"
        "  --input <0|1>        canale di ingresso dalla capture (default 0)\n"
        "  --output <0|1|2>     uscita: 0 stereo L/R, 1 mono su L, 2 mono su R (default 0)\n"
        "  --gain <db>          gain master (default 0)\n"
        "  --nam <file.nam>     modello NAM nello slot amp\n"
        "  --nam-slim <0..1>    sottomodello (default 0.49 = lite)\n"
        "  --amp-gain <db>      trim sullo slot amp (default 0)\n"
        "  --ir <file.wav>      cabinet IR\n"
        "  --taps <n>           limite di tap della IR (default 2048)\n"
        "  --gate               noise gate\n"
        "  --gate-threshold <db> soglia (default -55)\n"
        "  --gate-attack <ms>   attacco (default 2)\n"
        "  --gate-release <ms>  rilascio: lungo = tiene le code (default 120)\n"
        "  --comp               compressore\n"
        "  --drive              boost/overdrive\n"
        "  --drive-type <t>     fuzz (default) | klon | tubescreamer\n"
        "  --drive-amount <0..1> quantita' di drive (default 0.15)\n"
        "  --drive-tone <0..1>  tono del drive (default 0.5)\n"
        "  --drive-blend <0..1> solo klon: quota di segnale saturato (default 0.40)\n"
        "  --drive-mid <db>     solo klon: gobba sulle medie (default +4)\n"
        "  --drive-low <db>     solo fuzz: peso delle basse (default +5)\n"
        "  --tremolo            tremolo nello slot mod\n"
        "  --mod-position <p>   pre_amp (default) | post_ir: dove sta il mod\n"
        "  --wah-position <0..1> posizione del filter (default 0.5)\n"
        "  --wah-q <0.5..12>    risonanza del filter (default 3)\n"
        "  --wah-mix <0..1>     quantita' di filter (default 1)\n"
        "  --tremolo-rate <hz>  frequenza (default 4.5)\n"
        "  --tremolo-depth <0..1> profondita' (default 0.6)\n"
        "  --delay              delay\n"
        "  --delay-time <ms>    tempo (default 350)\n"
        "  --delay-feedback <0..0.95> retroazione (default 0.35)\n"
        "  --delay-mix <0..1>   quantita' (default 0.25)\n"
        "  --delay-ping-pong        eco alternato (ingresso mono)\n"
        "  --delay-ping-pong-stereo eco alternato, ingresso stereo preservato\n"
        "  --reverb             riverbero\n"
        "  --reverb-mix <0..1>  quantita' (default 0.25)\n"
        "  --reverb-size <0..1> stanza (default 0.55)\n"
        "  --midi-config <f>    file della mappa MIDI (default config/midi.json)\n"
        "  --midi-device <dev>  rawmidi (default hw:XTONE)\n"
        "  --no-midi            non aprire l'ingresso MIDI\n"
        "  --expr-invert        pedale di espressione con corsa invertita\n"
        "  --wah-invert         wah acceso verso il tacco: spento con la punta a fondo\n"
        "  --print-config       stampa i valori effettivi letti dagli slot ed esce\n"
        "  --stats              statistiche ogni 5 s (default: solo problemi)\n"
        "  -h, --help           questo messaggio\n"
        "\n"
        "Tasti durante l'esecuzione:\n"
        "  g gate | c comp | o overdrive | k modello drive | p modo delay\n"
        "  + - volume ampli\n"
        "  m mod | w tipo mod | , . filter\n"
        "  d delay | t tap tempo | i ir | r reverb\n"
        "  s salva lo stato nel preset | q o Ctrl+C esce\n");
}

bool parse_uint(const char* s, unsigned& out) {
    errno = 0;
    char* end = nullptr;
    unsigned long v = std::strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    out = static_cast<unsigned>(v);
    return true;
}

bool parse_float(const char* s, double& out) {
    errno = 0;
    char* end = nullptr;
    double v = std::strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0') return false;
    out = v;
    return true;
}

// --- preset ---------------------------------------------------------------

double get_num(const nlohmann::json& j, const char* key, double fallback) {
    return (j.contains(key) && j[key].is_number()) ? j[key].get<double>() : fallback;
}

bool get_str(const nlohmann::json& j, const char* key, std::string& out) {
    if (!j.contains(key) || !j[key].is_string()) return false;
    out = j[key].get<std::string>();
    return true;
}

bool get_bool(const nlohmann::json& j, const char* key, bool fallback) {
    return (j.contains(key) && j[key].is_boolean()) ? j[key].get<bool>() : fallback;
}

nlohmann::json slot_or_empty(const nlohmann::json& root, const char* name) {
    if (root.contains("slots") && root["slots"].is_object() &&
        root["slots"].contains(name) && root["slots"][name].is_object()) {
        return root["slots"][name];
    }
    return nlohmann::json::object();
}

bool load_preset(const std::string& path, Config& cfg, std::string& err) {
    nlohmann::json j;
    try {
        std::ifstream in(path);
        if (!in) {
            err = "impossibile aprire " + path;
            return false;
        }
        in >> j;
    } catch (const std::exception& e) {
        err = std::string("JSON non valido: ") + e.what();
        return false;
    }
    if (!j.is_object()) {
        err = "il preset deve essere un oggetto JSON";
        return false;
    }

    if (j.contains("audio") && j["audio"].is_object()) {
        const auto& a = j["audio"];
        get_str(a, "device", cfg.device);
        if (a.contains("rate") && a["rate"].is_number_integer()) {
            cfg.rate = a["rate"].get<unsigned>();
        }
        if (a.contains("period_frames") && a["period_frames"].is_number_integer()) {
            cfg.period = a["period_frames"].get<unsigned>();
        }
        if (a.contains("periods") && a["periods"].is_number_integer()) {
            cfg.periods = a["periods"].get<unsigned>();
        }
        cfg.gain_db = get_num(a, "gain_db", cfg.gain_db);
    }

    auto g = slot_or_empty(j, "gate");
    if (!g.empty()) {
        cfg.gate_on = get_bool(g, "on", cfg.gate_on);
        cfg.gate_threshold_db = get_num(g, "threshold_db", cfg.gate_threshold_db);
        cfg.gate_attack_ms = get_num(g, "attack_ms", cfg.gate_attack_ms);
        cfg.gate_release_ms = get_num(g, "release_ms", cfg.gate_release_ms);
    }

    auto c = slot_or_empty(j, "comp");
    if (!c.empty()) {
        cfg.comp_on = get_bool(c, "on", cfg.comp_on);
        cfg.comp_threshold_db = get_num(c, "threshold_db", cfg.comp_threshold_db);
        cfg.comp_ratio = get_num(c, "ratio", cfg.comp_ratio);
        cfg.comp_attack_ms = get_num(c, "attack_ms", cfg.comp_attack_ms);
        cfg.comp_release_ms = get_num(c, "release_ms", cfg.comp_release_ms);
        cfg.comp_makeup_db = get_num(c, "makeup_db", cfg.comp_makeup_db);
    }

    auto d = slot_or_empty(j, "drive");
    if (!d.empty()) {
        cfg.drive_on = get_bool(d, "on", cfg.drive_on);
        get_str(d, "type", cfg.drive_type);
        // Un set per tipo. I campi al primo livello (formato storico) valgono
        // per il tipo attivo; "params" contiene i set di tutti i tipi e vince.
        namzero::load_drive_params(
            d,
            namzero::drive_type_index(cfg.drive_type) >= 0 ? cfg.drive_type : "fuzz",
            cfg.drive_params);
        // Campi rimossi insieme all'ottava del fuzz: un preset vecchio non deve
        // rompersi, ma lo diciamo invece di ignorarlo in silenzio.
        for (const char* removed : {"octave", "octave_on"}) {
            if (d.contains(removed)) {
                std::fprintf(stderr,
                             "preset: drive.%s rimosso (ottava del fuzz non piu' "
                             "supportata), ignorato\n",
                             removed);
            }
        }
    }

    auto md = slot_or_empty(j, "mod");
    if (!md.empty()) {
        cfg.mod_on = get_bool(md, "on", cfg.mod_on);
        if (md.contains("type") && md["type"].is_string()) {
            cfg.mod_type = md["type"].get<std::string>();
            // Compatibilita': il wah non e' piu' un tipo di mod. Un preset
            // vecchio con "wah" diventa tremolo spento, senza fallire; i
            // parametri del wah si leggono dal blocco "filter".
            if (cfg.mod_type == "wah") {
                std::fprintf(stderr,
                             "preset: mod.type \"wah\" non piu' supportato, "
                             "uso tremolo spento (il wah sta nel blocco filter)\n");
                cfg.mod_type = "tremolo";
                cfg.mod_on = false;
            }
        }
        namzero::load_mod_params(
            md,
            namzero::mod_type_index(cfg.mod_type) >= 0 ? cfg.mod_type : "tremolo",
            cfg.mod_params);
        // mod.position e' la posizione nella catena. I preset vecchi avevano
        // qui un numero (la posizione del pedale wah): si ignora.
        if (md.contains("position") && md["position"].is_string()) {
            cfg.mod_position = md["position"].get<std::string>();
        }
    }

    // FILTER (wah) fisso prima del drive. Il flag on del file viene ignorato:
    // si accende solo l'auto-engage dell'espressione.
    auto fl = slot_or_empty(j, "filter");
    if (!fl.empty()) {
        // Il whammy e il suo range sono stati rimossi: il filter resta wah.
        // Un preset vecchio con questi campi non deve fallire, ma va avvisato.
        if (fl.contains("type")) {
            if (!fl["type"].is_string() || fl["type"].get<std::string>() != "wah") {
                std::fprintf(stderr,
                             "preset: filter.type non piu' supportato (solo wah), "
                             "uso wah\n");
            }
        }
        if (fl.contains("range")) {
            std::fprintf(stderr,
                         "preset: filter.range rimosso (era del whammy), ignorato\n");
        }
        cfg.filter_rate_hz = get_num(fl, "rate_hz", get_num(fl, "rate", cfg.filter_rate_hz));
        cfg.filter_depth = get_num(fl, "depth", cfg.filter_depth);
        cfg.filter_q = get_num(fl, "q", cfg.filter_q);
        cfg.filter_mix = get_num(fl, "mix", cfg.filter_mix);
        cfg.filter_low_hz = get_num(fl, "low_hz", cfg.filter_low_hz);
        cfg.filter_high_hz = get_num(fl, "high_hz", cfg.filter_high_hz);
        cfg.filter_position = get_num(fl, "position", cfg.filter_position);
    }
    cfg.filter_on = false;

    auto amp = slot_or_empty(j, "amp");
    if (!amp.empty()) {
        cfg.amp_on = get_bool(amp, "on", cfg.amp_on);
        if (get_str(amp, "file", cfg.amp_file)) cfg.amp_on = true;
        cfg.amp_slim = get_num(amp, "slim", cfg.amp_slim);
        cfg.amp_trim_db = get_num(amp, "trim_db", cfg.amp_trim_db);
        cfg.amp_input_db = get_num(amp, "input_db", cfg.amp_input_db);
    }

    auto ir = slot_or_empty(j, "ir");
    if (!ir.empty()) {
        cfg.ir_on = get_bool(ir, "on", cfg.ir_on);
        // Il file da solo accendeva l'IR: serviva ai preset vecchi, che non
        // avevano "on". Ma cosi' un "on": false esplicito veniva ignorato, e
        // l'IR tornava accesa a ogni ricaricamento del preset. Ora il campo
        // "on", se c'e', vince; il file accende solo in sua assenza.
        const bool ir_has_on = ir.contains("on") && ir["on"].is_boolean();
        if (get_str(ir, "file", cfg.ir_file) && !ir_has_on) cfg.ir_on = true;
        if (ir.contains("taps") && ir["taps"].is_number_integer()) {
            cfg.ir_taps = ir["taps"].get<unsigned>();
        }
        cfg.ir_output_db = get_num(ir, "output_db", cfg.ir_output_db);
    }

    auto dl = slot_or_empty(j, "delay");
    if (!dl.empty()) {
        cfg.delay_on = get_bool(dl, "on", cfg.delay_on);
        if (dl.contains("mode") && dl["mode"].is_string()) {
            cfg.delay_mode = dl["mode"].get<std::string>();
        } else if (get_bool(dl, "ping_pong", false)) {
            cfg.delay_mode = "ping_pong";  // compatibilita' con la prima versione
        }
        namzero::load_delay_params(
            dl,
            namzero::delay_mode_index(cfg.delay_mode) >= 0 ? cfg.delay_mode
                                                           : "stereo",
            cfg.delay_params);
    }

    auto rv = slot_or_empty(j, "reverb");
    if (!rv.empty()) {
        cfg.reverb_on = get_bool(rv, "on", cfg.reverb_on);
        cfg.reverb_mix = get_num(rv, "mix", cfg.reverb_mix);
        cfg.reverb_size = get_num(rv, "size", cfg.reverb_size);
        cfg.reverb_damp = get_num(rv, "damp", cfg.reverb_damp);
    }

    // La mappa MIDI non si legge dai preset: vive in midi.json. Se un preset
    // vecchio la contiene lo diciamo, invece di ignorarla in silenzio.
    if (j.contains("midi")) {
        std::fprintf(stderr,
                     "preset: blocco \"midi\" ignorato (la mappa sta in config/midi.json)\n");
    }

    if (j.contains("stats") && j["stats"].is_boolean()) {
        cfg.stats = j["stats"].get<bool>();
    }
    return true;
}

// Riscrive il preset aggiornando gli stati on/off e il volume dell'ampli (trim),
// preservando nome e campi che non conosciamo: un salvataggio non deve
// distruggere il file.
// gear_type: se non nullo, viene scritto nel blocco amp (viene dal modello
// caricato). Parametro e non stato globale perche' save_preset e' una funzione
// libera, chiamata anche dove lo slot ampli non esiste.
bool save_preset(const std::string& path, const Config& cfg, std::string& err,
                 const std::string* gear_type = nullptr) {
    nlohmann::json j = nlohmann::json::object();
    {
        std::ifstream in(path);
        if (in) {
            try {
                in >> j;
            } catch (...) {
                j = nlohmann::json::object();
            }
        }
    }
    if (!j.is_object()) j = nlohmann::json::object();
    j["version"] = 1;
    if (!j.contains("slots") || !j["slots"].is_object()) j["slots"] = nlohmann::json::object();

    // Salvataggio completo: tutto lo stato live, non solo gli on/off. La UI
    // modifica i parametri dal vivo (socket di controllo) e poi salva qui.
    auto& slots = j["slots"];
    slots["gate"]["on"] = cfg.gate_on;
    slots["comp"]["on"] = cfg.comp_on;
    slots["comp"]["threshold_db"] = cfg.comp_threshold_db;
    slots["comp"]["ratio"] = cfg.comp_ratio;
    slots["comp"]["attack_ms"] = cfg.comp_attack_ms;
    slots["comp"]["release_ms"] = cfg.comp_release_ms;
    slots["comp"]["makeup_db"] = cfg.comp_makeup_db;
    slots["drive"]["on"] = cfg.drive_on;
    slots["drive"]["type"] = cfg.drive_type;
    // Tutti i set, uno per tipo: e' quello che lo switch dal vivo applica e che
    // deve sopravvivere al riavvio. I campi storici al primo livello spariscono,
    // altrimenti sarebbero una seconda copia che puo' divergere da "params".
    for (const char* legacy : {"amount", "tone", "level_db", "blend", "mid_db",
                               "low_db"}) {
        slots["drive"].erase(legacy);
    }
    slots["drive"]["params"] = namzero::save_drive_params(cfg.drive_params);
    // Un salvataggio pulisce anche i campi delle feature rimosse, cosi' i
    // preset vecchi non se li trascinano per sempre.
    slots["drive"].erase("octave");
    slots["drive"].erase("octave_on");
    slots["mod"]["on"] = cfg.mod_on;
    slots["mod"]["type"] = cfg.mod_type;
    slots["mod"]["position"] = cfg.mod_position;
    for (const char* legacy : {"rate_hz", "depth", "fx_mix", "feedback",
                               "level_db"}) {
        slots["mod"].erase(legacy);
    }
    slots["mod"]["params"] = namzero::save_mod_params(cfg.mod_params);
    // Il filter si salva sempre spento: si accende solo col pedale.
    slots["filter"]["on"] = false;
    slots["filter"].erase("type");
    slots["filter"].erase("range");
    slots["filter"]["rate_hz"] = cfg.filter_rate_hz;
    slots["filter"]["depth"] = cfg.filter_depth;
    slots["filter"]["q"] = cfg.filter_q;
    slots["filter"]["mix"] = cfg.filter_mix;
    slots["filter"]["low_hz"] = cfg.filter_low_hz;
    slots["filter"]["high_hz"] = cfg.filter_high_hz;
    slots["filter"]["position"] = cfg.filter_position;
    slots["amp"]["on"] = cfg.amp_on;
    slots["amp"]["file"] = cfg.amp_file;
    if (gear_type != nullptr && !gear_type->empty()) {
        // Conservato nel preset: cosi' la UI sa se la cassa e' inclusa anche
        // senza ricaricare il modello, e il dato sopravvive al salvataggio.
        slots["amp"]["gear_type"] = *gear_type;
    } else {
        slots["amp"].erase("gear_type");
    }
    slots["amp"]["slim"] = cfg.amp_slim;
    slots["amp"]["trim_db"] = cfg.amp_trim_db;
    slots["amp"]["input_db"] = cfg.amp_input_db;
    slots["ir"]["on"] = cfg.ir_on;
    slots["ir"]["file"] = cfg.ir_file;
    slots["ir"]["output_db"] = cfg.ir_output_db;
    // I tap vanno salvati: senza, un cambio dalla manopola si applicava al
    // processo in memoria ma il file restava al valore vecchio, e la modifica
    // spariva al riavvio successivo.
    slots["ir"]["taps"] = cfg.ir_taps;
    slots["delay"]["on"] = cfg.delay_on;
    slots["delay"]["mode"] = cfg.delay_mode;
    for (const char* legacy : {"time_ms", "feedback", "mix", "tone"}) {
        slots["delay"].erase(legacy);
    }
    slots["delay"]["params"] = namzero::save_delay_params(cfg.delay_params);
    slots["reverb"]["on"] = cfg.reverb_on;
    slots["reverb"]["mix"] = cfg.reverb_mix;
    slots["reverb"]["size"] = cfg.reverb_size;
    slots["reverb"]["damp"] = cfg.reverb_damp;

    std::ofstream out(path);
    if (!out) {
        err = "impossibile scrivere " + path;
        return false;
    }
    out << j.dump(2) << "\n";
    return true;
}

// --- riga di comando ------------------------------------------------------

// Override MIDI da riga di comando. Stanno a parte perche' midi.json si carica
// dopo il parsing e i flag, se presenti, devono vincere sul file.
struct MidiCli {
    bool device_set = false;
    std::string device;
    bool no_midi = false;
    bool expr_invert = false;
    bool wah_invert = false;
    bool config_set = false;
    std::string config_path;
};

bool parse_args(int argc, char** argv, Config& cfg, MidiCli& mcli, std::string& preset_path,
                bool& saw_flag, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];

        auto next = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                err = std::string("manca il valore per ") + name;
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "-h" || a == "--help") {
            cfg.help = true;
            continue;
        }
        if (a == "-p" || a == "--preset") {
            const char* v = next("--preset");
            if (v == nullptr) return false;
            preset_path = v;
            continue;
        }
        if (a == "--stats") {
            cfg.stats = true;
            continue;
        }
        // Diagnostica: non e' una configurazione, quindi convive con -p.
        if (a == "--print-config") {
            cfg.print_config = true;
            continue;
        }
        // La mappa MIDI vive in midi.json, non nei preset: questi flag non
        // rendono ambiguo un -p, quindi possono convivere.
        if (a == "--no-midi") {
            mcli.no_midi = true;
            continue;
        }
        if (a == "--expr-invert") {
            mcli.expr_invert = true;
            continue;
        }
        if (a == "--wah-invert") {
            mcli.wah_invert = true;
            continue;
        }
        if (a == "--midi-device") {
            const char* v = next("--midi-device");
            if (v == nullptr) return false;
            mcli.device = v;
            mcli.device_set = true;
            continue;
        }
        if (a == "--midi-config") {
            const char* v = next("--midi-config");
            if (v == nullptr) return false;
            mcli.config_path = v;
            mcli.config_set = true;
            continue;
        }

        saw_flag = true;

        if (a == "--device") {
            const char* v = next("--device");
            if (v == nullptr) return false;
            cfg.device = v;
            cfg.cli_device_set = true;
        } else if (a == "--rate") {
            const char* v = next("--rate");
            if (v == nullptr || !parse_uint(v, cfg.rate)) {
                err = "valore non valido per --rate";
                return false;
            }
        } else if (a == "--buffer") {
            const char* v = next("--buffer");
            if (v == nullptr || !parse_uint(v, cfg.period)) {
                err = "valore non valido per --buffer";
                return false;
            }
            cfg.cli_buffer_set = true;
        } else if (a == "--periods") {
            const char* v = next("--periods");
            if (v == nullptr || !parse_uint(v, cfg.periods)) {
                err = "valore non valido per --periods";
                return false;
            }
            cfg.cli_periods_set = true;
        } else if (a == "--input") {
            const char* v = next("--input");
            if (v == nullptr || !parse_uint(v, cfg.input_channel)) {
                err = "valore non valido per --input (0 o 1)";
                return false;
            }
            cfg.cli_input_set = true;
        } else if (a == "--output") {
            const char* v = next("--output");
            if (v == nullptr || !parse_uint(v, cfg.output_channel)) {
                err = "valore non valido per --output (0, 1 o 2)";
                return false;
            }
            cfg.cli_output_set = true;
        } else if (a == "--gain") {
            const char* v = next("--gain");
            if (v == nullptr || !parse_float(v, cfg.gain_db)) {
                err = "valore non valido per --gain";
                return false;
            }
        } else if (a == "--nam") {
            const char* v = next("--nam");
            if (v == nullptr) return false;
            cfg.amp_file = v;
            cfg.amp_on = true;
        } else if (a == "--nam-slim") {
            const char* v = next("--nam-slim");
            if (v == nullptr || !parse_float(v, cfg.amp_slim)) {
                err = "valore non valido per --nam-slim";
                return false;
            }
        } else if (a == "--amp-gain") {
            const char* v = next("--amp-gain");
            if (v == nullptr || !parse_float(v, cfg.amp_trim_db)) {
                err = "valore non valido per --amp-gain";
                return false;
            }
        } else if (a == "--ir") {
            const char* v = next("--ir");
            if (v == nullptr) return false;
            cfg.ir_file = v;
            cfg.ir_on = true;
        } else if (a == "--taps") {
            const char* v = next("--taps");
            if (v == nullptr || !parse_uint(v, cfg.ir_taps)) {
                err = "valore non valido per --taps";
                return false;
            }
        } else if (a == "--tremolo") {
            cfg.mod_on = true;
            cfg.mod_type = "tremolo";
        } else if (a == "--mod-position") {
            const char* v = next("--mod-position");
            if (v == nullptr) return false;
            cfg.mod_position = v;
        } else if (a == "--wah-position") {
            const char* v = next("--wah-position");
            if (v == nullptr || !parse_float(v, cfg.filter_position)) {
                err = "valore non valido per --wah-position";
                return false;
            }
        } else if (a == "--wah-q") {
            const char* v = next("--wah-q");
            if (v == nullptr || !parse_float(v, cfg.filter_q)) {
                err = "valore non valido per --wah-q";
                return false;
            }
        } else if (a == "--wah-mix") {
            const char* v = next("--wah-mix");
            if (v == nullptr || !parse_float(v, cfg.filter_mix)) {
                err = "valore non valido per --wah-mix";
                return false;
            }
        } else if (a == "--tremolo-rate") {
            const char* v = next("--tremolo-rate");
            if (v == nullptr || !parse_float(v, cfg.mod_cur().rate_hz)) {
                err = "valore non valido per --tremolo-rate";
                return false;
            }
        } else if (a == "--tremolo-depth") {
            const char* v = next("--tremolo-depth");
            if (v == nullptr || !parse_float(v, cfg.mod_cur().depth)) {
                err = "valore non valido per --tremolo-depth";
                return false;
            }
        } else if (a == "--gate") {
            cfg.gate_on = true;
        } else if (a == "--gate-threshold") {
            const char* v = next("--gate-threshold");
            if (v == nullptr || !parse_float(v, cfg.gate_threshold_db)) {
                err = "valore non valido per --gate-threshold";
                return false;
            }
        } else if (a == "--gate-attack") {
            const char* v = next("--gate-attack");
            if (v == nullptr || !parse_float(v, cfg.gate_attack_ms)) {
                err = "valore non valido per --gate-attack";
                return false;
            }
        } else if (a == "--gate-release") {
            const char* v = next("--gate-release");
            if (v == nullptr || !parse_float(v, cfg.gate_release_ms)) {
                err = "valore non valido per --gate-release";
                return false;
            }
        } else if (a == "--comp") {
            cfg.comp_on = true;
        } else if (a == "--drive") {
            cfg.drive_on = true;
        } else if (a == "--drive-type") {
            const char* v = next("--drive-type");
            if (v == nullptr) return false;
            cfg.drive_type = v;
        } else if (a == "--drive-mid") {
            const char* v = next("--drive-mid");
            if (v == nullptr || !parse_float(v, cfg.drive_cur().mid_db)) {
                err = "valore non valido per --drive-mid";
                return false;
            }
        } else if (a == "--drive-low") {
            const char* v = next("--drive-low");
            if (v == nullptr || !parse_float(v, cfg.drive_cur().low_db)) {
                err = "valore non valido per --drive-low";
                return false;
            }
        } else if (a == "--drive-blend") {
            const char* v = next("--drive-blend");
            if (v == nullptr || !parse_float(v, cfg.drive_cur().blend)) {
                err = "valore non valido per --drive-blend";
                return false;
            }
        } else if (a == "--drive-amount") {
            const char* v = next("--drive-amount");
            if (v == nullptr || !parse_float(v, cfg.drive_cur().amount)) {
                err = "valore non valido per --drive-amount";
                return false;
            }
        } else if (a == "--drive-tone") {
            const char* v = next("--drive-tone");
            if (v == nullptr || !parse_float(v, cfg.drive_cur().tone)) {
                err = "valore non valido per --drive-tone";
                return false;
            }
        } else if (a == "--delay") {
            cfg.delay_on = true;
        } else if (a == "--delay-time") {
            const char* v = next("--delay-time");
            if (v == nullptr || !parse_float(v, cfg.delay_cur().time_ms)) {
                err = "valore non valido per --delay-time";
                return false;
            }
        } else if (a == "--delay-feedback") {
            const char* v = next("--delay-feedback");
            if (v == nullptr || !parse_float(v, cfg.delay_cur().feedback)) {
                err = "valore non valido per --delay-feedback";
                return false;
            }
        } else if (a == "--delay-mix") {
            const char* v = next("--delay-mix");
            if (v == nullptr || !parse_float(v, cfg.delay_cur().mix)) {
                err = "valore non valido per --delay-mix";
                return false;
            }
        } else if (a == "--delay-ping-pong") {
            cfg.delay_mode = "ping_pong";
        } else if (a == "--delay-ping-pong-stereo") {
            cfg.delay_mode = "ping_pong_stereo";
        } else if (a == "--reverb") {
            cfg.reverb_on = true;
        } else if (a == "--reverb-mix") {
            const char* v = next("--reverb-mix");
            if (v == nullptr || !parse_float(v, cfg.reverb_mix)) {
                err = "valore non valido per --reverb-mix";
                return false;
            }
        } else if (a == "--reverb-size") {
            const char* v = next("--reverb-size");
            if (v == nullptr || !parse_float(v, cfg.reverb_size)) {
                err = "valore non valido per --reverb-size";
                return false;
            }
        } else {
            err = "opzione sconosciuta: " + a;
            return false;
        }
    }
    return true;
}

inline float to_float(int32_t x) {
    return static_cast<float>(x) * (1.0f / 2147483648.0f);
}

inline int32_t to_i32(float x) {
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    return static_cast<int32_t>(x * 2147483520.0f);
}

inline float soft_clip(float x) {
    constexpr float t = 0.8f;
    if (x > t) return t + (1.0f - t) * std::tanh((x - t) / (1.0f - t));
    if (x < -t) return -t - (1.0f - t) * std::tanh((-x - t) / (1.0f - t));
    return x;
}

// Tempo monotono del blocco audio: std::chrono invece di clock_gettime, che
// su Windows non esiste (steady_clock e' QueryPerformanceCounter). Su POSIX il
// valore e' lo stesso di prima, a meno del giro in chrono.
using MonoTime = std::chrono::steady_clock::time_point;

inline MonoTime mono_now() { return std::chrono::steady_clock::now(); }

uint64_t elapsed_us(const MonoTime& a, const MonoTime& b) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(b - a).count());
}

void store_max(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t prev = target.load(std::memory_order_relaxed);
    while (value > prev &&
           !target.compare_exchange_weak(prev, value, std::memory_order_relaxed)) {
    }
}

}  // namespace

// Puntatore globale alla config MIDI: serve a lambda con capture list esplicita
// (es. save) per le opzioni globali (auto-engage).
static namzero::MidiConfig* g_midi = nullptr;
static bool g_boost_on = false;

// Ultimo evento MIDI ricevuto, per il "MIDI learn" della web UI: l'utente
// preme Learn, muove un pedale o preme un tasto, e la UI legge da qui tipo,
// numero e canale. Serve un contatore monotono (seq) perche' due pressioni
// dello stesso CC/PC devono essere distinguibili: senza, la UI non saprebbe
// che e' arrivato un evento nuovo.
static std::atomic<uint64_t> g_midi_seq{0};
// 0 = CC, 1 = Program Change.
static std::atomic<int> g_midi_kind{0};
// Il numero dell'evento (CC o PC), comune a entrambi i tipi.
static std::atomic<int> g_midi_num{-1};
static std::atomic<int> g_midi_value{0};
static std::atomic<int> g_midi_channel{0};

// Diagnostica: quanti eventi sono arrivati e l'ultimo che non ha comandato
// niente. Serve a distinguere "la pedaliera non manda nulla" da "manda un
// numero che non corrisponde", che dal di fuori sembrano identici: in entrambi
// i casi non succede niente e prima non restava traccia. Il caso reale: un
// tasto che manda PC 11 mentre la mappa dice PC 3.
static std::atomic<uint64_t> g_midi_events{0};
static std::atomic<uint64_t> g_midi_unmatched{0};
static std::atomic<int> g_midi_unmatched_num{-1};
static std::atomic<int> g_midi_unmatched_channel{0};
static std::atomic<int> g_midi_unmatched_kind{0};   // 0 = CC, 1 = PC

// Registra un evento arrivato che non ha comandato niente. Non logga (lo fa il
// chiamante dove ha senso): serve alla diagnostica in /api/state.
static void midi_note_unmatched(int num, int channel, bool is_pc) {
    g_midi_unmatched.fetch_add(1, std::memory_order_relaxed);
    g_midi_unmatched_num.store(num, std::memory_order_relaxed);
    g_midi_unmatched_channel.store(channel, std::memory_order_relaxed);
    g_midi_unmatched_kind.store(is_pc ? 1 : 0, std::memory_order_relaxed);
}

namespace {

#if defined(__APPLE__)

// Backend audio della piattaforma. Su macOS e Windows il device chiama il
// motore, su Linux e' il motore a chiamare il device: la differenza resta
// dentro la classe, il loop qui sotto non la vede.
using AudioEngine = namzero::CoreAudioDuplex;

// Gli errori dei backend sono errno negativi, come snd_pcm_*: stessa
// convenzione, testo diverso.
const char* audio_error_text(int n) { return std::strerror(n < 0 ? -n : n); }

#elif defined(_WIN32)

// WASAPI shared: due IAudioClient sullo stesso device fisico, due FrameRing e
// un thread event-driven. Come macOS, il contratto e' "il device chiama".
using AudioEngine = namzero::WasapiDuplex;

const char* audio_error_text(int n) { return std::strerror(n < 0 ? -n : n); }

#else

using AudioEngine = namzero::AlsaDuplex;

const char* audio_error_text(int n) { return snd_strerror(n); }

// Silenzia gli errori ALSA (es. card MIDI assente a ogni retry): non devono
// riempire il journal/SD quando un device e' scollegato.
void quiet_alsa(const char*, int, const char*, int, const char*, ...) {}

#endif

}  // namespace

int main(int argc, char** argv) {
    // Riga per riga anche quando stdout e' un file o un journal: senza questo
    // l'output resta nel buffer da 4 KB e il log sembra vuoto o in ritardo
    // proprio nel caso in cui serve (avvio che non arriva all'audio).
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // Elenco dei device MIDI per la web UI. Vale su entrambe le piattaforme:
    // i nomi cambiano da ALSA ("hw:XTONE") a CoreMIDI ("iCON G_Boar V1.03"),
    // e sono l'unica cosa che l'utente deve saper scrivere in midi.json.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list-midi-devices") == 0) {
            std::printf("%s\n", namzero::list_midi_devices_json().c_str());
            return 0;
        }
    }

#if defined(__APPLE__) || defined(_WIN32)
    // Elenco dei device per la web UI. Su Linux la UI interroga `aplay -l`;
    // su macOS quel comando non esiste e su Windows non esiste affatto, e
    // comunque nessuno dei due direbbe quali device possono fare duplex, che e'
    // l'unica cosa che conta qui.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list-audio-devices") == 0) {
            std::printf("%s\n", namzero::list_devices_json().c_str());
            return 0;
        }
    }
#endif
    // Il motore non funziona da root, e non e' una limitazione da aggirare:
    // da root la HOME e' /root, quindi la config letta non e' quella
    // dell'utente (l'engine apre "config/presets.json" relativo alla cwd), i
    // file scritti restano di proprieta' di root e il bus audio di sessione
    // (PulseAudio/PipeWire) non e' raggiungibile: si finisce in modalita'
    // offline, muti, senza capire perche'.
    //
    // Non serve: il servizio systemd gira gia' con User=namzero e le
    // capability realtime le applica il pacchetto al binario (setcap), non
    // l'utente che lo lancia.
    //
    // Il controllo e' prima di tutto il resto, ma dopo --help: chiedere
    // l'uso non deve richiedere di togliere sudo. Su Windows non esiste un
    // equivalente di geteuid() e la questione non si pone: si compila fuori.
#if !defined(_WIN32)
    if (::geteuid() == 0) {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "-h" || a == "--help") {
                usage();
                return 0;
            }
        }
        std::fprintf(stderr,
                     "errore: namzero-lite non va eseguito come root.\n"
                     "       Da root la configurazione e l'audio della sessione "
                     "non sono quelli\n"
                     "       dell'utente e il motore resterebbe muto. Togli il "
                     "sudo:\n"
                     "         namzero-lite\n"
                     "       Per farlo partire senza login usa il servizio "
                     "systemd (utente namzero).\n");
        return 1;
    }
#endif  // !_WIN32

#if !defined(__APPLE__) && !defined(_WIN32)
    snd_lib_error_set_handler(quiet_alsa);
#endif
    Config cfg;
    MidiCli midi_cli;
    std::string preset_path;
    std::string err;
    bool saw_flag = false;
    bool from_slot = false;
    // Slot in uso: serve alla navigazione (prec/succ) e viene tramandato al
    // processo ri-eseguito con NAMZERO_SLOT.
    std::atomic<int> current_slot{0};
    std::atomic<int> ae_rev{0};  // cambia quando la UI tocca l'auto-engage
    // Identifica questa esecuzione attraverso il re-exec: la web UI aspetta un
    // boot_id diverso prima di dire "audio applicato".
    //
    // Su POSIX il re-exec e' execv e il PID resta lo stesso, quindi il boot_id
    // e' l'unico modo per distinguere "stesso motore" da "motore ripartito".
    // Su Windows il re-exec e' CreateProcessW e cambia ANCHE il PID: il
    // boot_id resta comunque unico, ma la UI non puo' piu' contare sul PID per
    // riconoscere il processo (vedi WIN_PLAN.md F4).
    const auto audio_boot_id =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();

    if (!parse_args(argc, argv, cfg, midi_cli, preset_path, saw_flag, err)) {
        std::fprintf(stderr, "errore: %s\n\n", err.c_str());
        usage();
        return 2;
    }
    if (cfg.help) {
        usage();
        return 0;
    }

    // --- presets.json: gate globale e slot 0-9 -----------------------------
    namzero::PresetsConfig presets_cfg;
    bool have_presets = false;
    {
        std::ifstream in("config/presets.json");
        if (in) {
            if (!namzero::load_presets_config("config/presets.json", presets_cfg, err)) {
                std::fprintf(stderr, "errore: %s\n", err.c_str());
                return 2;
            }
            have_presets = true;
        }
    }
    // Il numero di slot e' quello del file: nessun limite fisso. Un indice
    // fuori range e' semplicemente uno slot che non esiste.
    auto slot_count = [&]() -> int {
        return have_presets ? static_cast<int>(presets_cfg.slots.size()) : 0;
    };
    auto slot_file = [&](int slot) -> std::string {
        if (!have_presets || slot < 0 || slot >= slot_count()) return {};
        const std::string& f = presets_cfg.slots[static_cast<std::size_t>(slot)];
        if (f.empty()) return {};
        return f[0] == '/' ? f : "config/" + f;
    };
    auto read_last_slot = [&]() -> int {
        std::ifstream in("config/.last_slot");
        int slot = 0;
        if (in) in >> slot;
        if (!have_presets || slot < 0 || slot >= slot_count()) return 0;
        return slot;
    };
    auto write_last_slot = [](int slot) {
        std::ofstream out("config/.last_slot");
        if (out) out << slot << "\n";
    };


    {
        const char* env_slot = std::getenv("NAMZERO_SLOT");
        if (env_slot != nullptr) current_slot.store(std::atoi(env_slot));
    }
    if (preset_path.empty() && have_presets) {
        const int slot = presets_cfg.start_slot >= 0 ? presets_cfg.start_slot : read_last_slot();
        const std::string file = slot_file(slot);
        if (!file.empty()) {
            preset_path = file;
            current_slot.store(slot);
            from_slot = true;
        }
    }

    if (!preset_path.empty()) {
        // Preset e flag sono alternativi: mescolarli renderebbe ambiguo chi
        // vince, e i due percorsi divergerebbero in silenzio.
        if (saw_flag) {
            std::fprintf(stderr, "errore: --preset non si combina con gli altri flag\n");
            return 2;
        }
        Config from_file;
        if (!load_preset(preset_path, from_file, err)) {
            // Un preset mancante o rotto non deve uccidere il motore: stesso
            // criterio dei modelli e delle IR. Il caso concreto: si cancella
            // dalla UI lo slot attivo e il processo ri-eseguito non trova piu'
            // il file. Uscire lasciava la UI senza socket e sembrava un guasto.
            // Si parte dai default, lo si dice, e la UI puo' correggere.
            std::fprintf(stderr,
                         "preset: %s\n"
                         "     avvio con i valori di default; scegli un altro "
                         "preset dalla UI.\n", err.c_str());
        } else {
            from_file.stats = cfg.stats;
            from_file.print_config = cfg.print_config;
            cfg = from_file;
        }
        if (have_presets) {
            cfg.gate_threshold_db = presets_cfg.gate.threshold_db;
            cfg.gate_attack_ms = presets_cfg.gate.attack_ms;
            cfg.gate_release_ms = presets_cfg.gate.release_ms;
        }
        // Banner del preset: numero (se da slot), file e modello NAM.
        std::string base = preset_path;
        const std::size_t slash = base.find_last_of('/');
        if (slash != std::string::npos) base = base.substr(slash + 1);
        std::string amp_name = cfg.amp_file;
        const std::size_t aslash = amp_name.find_last_of('/');
        if (aslash != std::string::npos) amp_name = amp_name.substr(aslash + 1);
        if (amp_name.empty()) amp_name = "nessun NAM";
        if (from_slot) {
            std::printf("\n[%d] - %s (%s)\n\n", current_slot.load(), base.c_str(),
                        amp_name.c_str());
        } else {
            std::printf("\n[-] - %s (%s)\n\n", base.c_str(), amp_name.c_str());
        }
    }

    // --- interfaccia audio: presets.json e' la fonte di verita' -------------
    // Precedenza: default compilati < audio nel preset < blocco audio di
    // config/presets.json < flag CLI. Il rate resta 48 kHz: NAM, IR, delay e
    // accordatore assumono quel valore; per device solo-44.1k si usa plughw.
    const AudioFileConfig audio_file = load_audio_block("config/presets.json");
    if (audio_file.present) {
        if (!cfg.cli_device_set) cfg.device = audio_file.settings.device;
        if (!cfg.cli_buffer_set) cfg.period = audio_file.settings.buffer;
        if (!cfg.cli_periods_set) cfg.periods = audio_file.settings.periods;
        if (!cfg.cli_input_set) cfg.input_channel = audio_file.settings.input;
        if (!cfg.cli_output_set) cfg.output_channel = audio_file.settings.output;
    }
    {
        const auto trim = [](std::string s) {
            const auto b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return std::string{};
            const auto e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        };
        cfg.device = trim(cfg.device);
        if (cfg.device.empty()) {
            std::fprintf(stderr,
                         "audio: device vuoto, uso hw:XTONE "
                         "(correggilo da Impostazioni > Interfaccia audio)\n");
            cfg.device = "hw:XTONE";
        }
        if (cfg.device.size() > 128) {
            std::fprintf(stderr, "audio: device troppo lungo, uso hw:XTONE\n");
            cfg.device = "hw:XTONE";
        }
        const unsigned old_buffer = cfg.period;
        const unsigned old_periods = cfg.periods;
        const unsigned old_input = cfg.input_channel;
        const unsigned old_output = cfg.output_channel;
        cfg.period = namzero::clamp_audio_buffer(cfg.period);
        cfg.periods = namzero::clamp_audio_periods(cfg.periods);
        cfg.input_channel = namzero::clamp_audio_input(cfg.input_channel);
        cfg.output_channel = namzero::clamp_audio_output(cfg.output_channel);
        if (old_buffer != cfg.period) {
            std::fprintf(stderr, "audio: buffer %u fuori da %u..%u, uso %u\n",
                         old_buffer, namzero::kAudioBufferMin,
                         namzero::kAudioBufferMax, cfg.period);
        }
        if (old_periods != cfg.periods) {
            std::fprintf(stderr, "audio: periods %u fuori da %u..%u, uso %u\n",
                         old_periods, namzero::kAudioPeriodsMin,
                         namzero::kAudioPeriodsMax, cfg.periods);
        }
        if (old_input != cfg.input_channel) {
            std::fprintf(stderr, "audio: input %u fuori da %u..%u, uso %u\n",
                         old_input, namzero::kAudioInputMin,
                         namzero::kAudioInputMax, cfg.input_channel);
        }
        if (old_output != cfg.output_channel) {
            std::fprintf(stderr, "audio: output %u fuori da %u..%u, uso %u\n",
                         old_output, namzero::kAudioOutputMin,
                         namzero::kAudioOutputMax, cfg.output_channel);
        }
        if (cfg.rate != namzero::kAudioRate) {
            std::fprintf(stderr,
                         "audio: rate %u non supportato: il motore resta a %u Hz. "
                         "Per un device solo-44.1k usa plughw:CARD,DEV\n",
                         cfg.rate, namzero::kAudioRate);
            cfg.rate = namzero::kAudioRate;
        }
        std::printf("audio: config device=%s buffer=%u periods=%u input=%u output=%u\n",
                    cfg.device.c_str(), cfg.period, cfg.periods, cfg.input_channel,
                    cfg.output_channel);
    }

    // Un tipo scritto male non deve diventare un modello a caso: si torna al
    // default e lo si dice, invece di far suonare qualcosa di inatteso.
    if (namzero::drive_type_index(cfg.drive_type) < 0) {
        std::fprintf(stderr, "drive: tipo \"%s\" sconosciuto, uso fuzz\n",
                     cfg.drive_type.c_str());
        cfg.drive_type = "fuzz";
    }
    if (namzero::delay_mode_index(cfg.delay_mode) < 0) {
        std::fprintf(stderr, "delay: modo \"%s\" sconosciuto, uso stereo\n",
                     cfg.delay_mode.c_str());
        cfg.delay_mode = "stereo";
    }
    if (namzero::mod_type_index(cfg.mod_type) < 0) {
        std::fprintf(stderr, "mod: tipo \"%s\" sconosciuto, uso tremolo\n",
                     cfg.mod_type.c_str());
        cfg.mod_type = "tremolo";
    }
    if (cfg.mod_position != "pre_amp" && cfg.mod_position != "post_ir") {
        std::fprintf(stderr, "mod: posizione \"%s\" sconosciuta, uso pre_amp\n",
                     cfg.mod_position.c_str());
        cfg.mod_position = "pre_amp";
    }

    // --- mappa MIDI: file globale, non preset ------------------------------
    // Precedenza: default compilati < midi.json < flag da riga di comando.
    namzero::MidiConfig midi_cfg;
    g_midi = &midi_cfg;
    {
        std::string midi_path;
        if (midi_cli.config_set) {
            midi_path = midi_cli.config_path;
        } else {
            // Si prova prima la posizione naturale dalla radice del progetto,
            // poi quella accanto all'eseguibile: nessuna magia oltre a questa.
            std::ifstream a("config/midi.json");
            std::ifstream b("midi.json");
            if (a) midi_path = "config/midi.json";
            else if (b) midi_path = "midi.json";
        }

        if (!midi_path.empty()) {
            std::ifstream exists(midi_path);
            if (exists) {
                // Un midi.json sbagliato NON deve impedire l'avvio: l'audio e
                // la chitarra non dipendono da quella mappa, e senza motore la
                // web UI non parte nemmeno per correggerla. Si carica in una
                // copia e, se il file e' invalido, si resta sui default con un
                // avviso esplicito (la UI mostra il motivo nel tab MIDI).
                namzero::MidiConfig caricata = midi_cfg;
                std::string midi_err;
                if (namzero::load_midi_config(midi_path, caricata, midi_err)) {
                    midi_cfg = caricata;
                    std::printf("midi: config %s\n", midi_path.c_str());
                } else {
                    std::fprintf(stderr,
                                 "attenzione: %s\n"
                                 "           mappa MIDI ignorata, uso i default; "
                                 "correggila da Impostazioni > MIDI\n",
                                 midi_err.c_str());
                }
            } else if (midi_cli.config_set) {
                std::fprintf(stderr, "errore: midi.json non leggibile: %s\n", midi_path.c_str());
                return 2;
            }
        }
    }
    // Opzioni globali salvate dalla web UI: l'auto-engage vive in presets.json
    // (che i deploy escludono), cosi' non viene sovrascritto.
    if (have_presets) {
        std::ifstream ain("config/presets.json");
        nlohmann::json aj;
        if (ain && (ain >> aj) && aj.contains("autoengage")) {
            const auto& a = aj["autoengage"];
            if (a.contains("threshold")) midi_cfg.wah_threshold = a["threshold"].get<double>();
            if (a.contains("release_threshold")) midi_cfg.wah_release_threshold = a["release_threshold"].get<double>();
            if (a.contains("engage_ms")) midi_cfg.wah_engage_ms = a["engage_ms"].get<int>();
            if (a.contains("release_ms")) midi_cfg.wah_release_ms = a["release_ms"].get<int>();
            if (a.contains("invert")) midi_cfg.wah_invert = a["invert"].get<bool>();
            std::printf("autoengage: soglia %.2f / release %.2f, %d ms / %d ms\n",
                        midi_cfg.wah_threshold, midi_cfg.wah_release_threshold,
                        midi_cfg.wah_engage_ms, midi_cfg.wah_release_ms);
        }
        // Opzione globale del motore: "Run A2 Full". Sta nello stesso file
        // perche' e' un'opzione generale, non un parametro del preset; il
        // valore del preset (amp.slim) resta com'e' e viene ignorato solo
        // quando questo flag e' acceso.
        if (aj.contains("nam") && aj["nam"].is_object()) {
            const auto& n = aj["nam"];
            if (n.contains("full")) {
                if (n["full"].is_boolean()) {
                    cfg.nam_full = n["full"].get<bool>();
                } else {
                    std::fprintf(stderr,
                                 "presets.json: nam.full deve essere true/false, "
                                 "uso false\n");
                }
            }
            if (cfg.nam_full) {
                std::printf("nam: Run A2 Full ON (slim 1.00 al posto di %.2f)\n",
                            cfg.amp_slim);
            }
        }
    }
    if (midi_cli.device_set) {
        midi_cfg.device = midi_cli.device;
        midi_cfg.devices = {midi_cli.device};
    }
    if (midi_cli.no_midi) midi_cfg.enabled = false;
    if (midi_cli.expr_invert) midi_cfg.expression_invert = true;
    if (midi_cli.wah_invert) midi_cfg.wah_invert = true;
    if (midi_cfg.gboard_preset_pc && midi_cfg.gboard_pc_effects) {
        std::fprintf(stderr,
                     "avviso: gboard.preset_pc e gboard.pc_effects sono entrambi true: "
                     "i PC cambiano preset (priorita' preset, fino a 127); le azioni "
                     "effetti legacy restano solo sui PC che non corrispondono a uno "
                     "slot esistente\n");
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#if defined(_WIN32)
    // Ctrl+C su una console Windows e' un evento della console, non un
    // segnale: senza questo il motore non si fermerebbe con Ctrl+C, che e' il
    // modo normale di chiuderlo. SIGPIPE non esiste (nessun send() lo genera).
    SetConsoleCtrlHandler(on_console_ctrl, TRUE);
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif

    // Boost e volume globale di fine catena: il gain master vive in un atomico
    // perche' il thread MIDI lo cambia e il thread audio lo legge a ogni blocco.
    const float base_master = static_cast<float>(std::pow(10.0, cfg.gain_db / 20.0));
    std::atomic<float> master_gain{base_master};
    // Volume globale (eq.volume_db): vive in presets.json accanto all'EQ ma si
    // somma SEMPRE al gain master, anche a EQ spento.
    std::atomic<float> volume_db{static_cast<float>(cfg.eq_volume_db)};
    // Il boost e' un'opzione generale: si ripristina da presets.json.
    {
        std::ifstream bst("config/presets.json");
        nlohmann::json bj;
        if (bst && (bst >> bj) && bj.contains("boost")) {
            g_boost_on = bj["boost"].value("on", false);
            midi_cfg.boost_db = bj["boost"].value("db", midi_cfg.boost_db);
        }
    }
    // EQ globale: come boost e auto-engage vive in presets.json, cosi' il
    // deploy non lo sovrascrive e vale per tutti i preset. Assente = default
    // (acceso, piatto, volume +6 dB).
    {
        std::ifstream ein("config/presets.json");
        nlohmann::json ej;
        if (ein && (ein >> ej) && ej.contains("eq") && ej["eq"].is_object()) {
            const auto& e = ej["eq"];
            cfg.eq_on = e.value("on", cfg.eq_on);
            cfg.eq_volume_db = std::clamp(e.value("volume_db", cfg.eq_volume_db),
                                          kVolumeMinDb, kVolumeMaxDb);
            if (e.contains("gains") && e["gains"].is_array()) {
                for (std::size_t i = 0; i < cfg.eq_gains.size() && i < e["gains"].size(); ++i) {
                    if (e["gains"][i].is_number()) {
                        cfg.eq_gains[i] =
                            std::clamp(e["gains"][i].get<double>(),
                                       static_cast<double>(namzero::EqSlot::kMinDb),
                                       static_cast<double>(namzero::EqSlot::kMaxDb));
                    }
                }
            }
        }
    }
    volume_db.store(static_cast<float>(cfg.eq_volume_db), std::memory_order_relaxed);

    // Accordatore: riferimento e transpose vivono in presets.json (blocco
    // "tuner") e non nel preset del singolo slot, come le altre opzioni
    // generali. on/mute NON si persistono: dopo un riavvio il motore riparte
    // spento e non muto (evita di restare in silenzio senza capire perche').
    double tuner_ref = namzero::kTunerRefDefault;
    int tuner_tr = 0;
    {
        std::ifstream tin("config/presets.json");
        nlohmann::json tj;
        if (tin && (tin >> tj) && tj.contains("tuner") && tj["tuner"].is_object()) {
            const auto& t = tj["tuner"];
            if (t.contains("reference_hz") && t["reference_hz"].is_number()) {
                tuner_ref = std::clamp(t["reference_hz"].get<double>(),
                                       namzero::kTunerRefMin, namzero::kTunerRefMax);
            }
            if (t.contains("transpose") && t["transpose"].is_number()) {
                tuner_tr = std::clamp(
                    static_cast<int>(std::lround(t["transpose"].get<double>())),
                    namzero::kTunerTransposeMin, namzero::kTunerTransposeMax);
            }
        }
    }
    std::atomic<double> tuner_reference_hz{tuner_ref};
    std::atomic<int> tuner_transpose{tuner_tr};
    std::atomic<bool> tuner_on{false};
    std::atomic<bool> tuner_muted{false};
    // Ultima lettura grezza del rilevatore: il thread di analisi la scrive, il
    // thread ctl la legge per costruire lo snapshot (nota e cent si calcolano
    // li' con il riferimento corrente, cosi' cambiarli ha effetto immediato).
    std::mutex tuner_mtx;
    namzero::TunerPitch tuner_reading;
    std::printf("tuner: riferimento %.1f Hz, transpose %+d\n", tuner_ref, tuner_tr);

    // Looper: il blocco "looper" di presets.json e' un'opzione generale, come
    // eq/tuner/boost. Se manca valgono i default (autostart spento, soglia
    // -42 dBFS, 60 s): la config viva esistente continua a funzionare.
    {
        std::ifstream lin("config/presets.json");
        nlohmann::json lj;
        if (lin && (lin >> lj) && lj.contains("looper") && lj["looper"].is_object()) {
            const auto& l = lj["looper"];
            if (l.contains("autostart")) {
                if (l["autostart"].is_boolean()) {
                    cfg.looper_autostart = l["autostart"].get<bool>();
                } else {
                    std::fprintf(stderr,
                                 "presets.json: looper.autostart deve essere true/false, uso %s\n",
                                 cfg.looper_autostart ? "true" : "false");
                }
            }
            if (l.contains("autostart_threshold_db")) {
                if (!l["autostart_threshold_db"].is_number()) {
                    std::fprintf(stderr,
                                 "presets.json: looper.autostart_threshold_db deve essere un numero, uso %.1f\n",
                                 cfg.looper_autostart_threshold_db);
                } else {
                    const double raw = l["autostart_threshold_db"].get<double>();
                    if (!std::isfinite(raw)) {
                        std::fprintf(stderr,
                                     "presets.json: looper.autostart_threshold_db non valido, uso %.1f\n",
                                     cfg.looper_autostart_threshold_db);
                    } else {
                        cfg.looper_autostart_threshold_db = std::clamp(
                            raw, namzero::LooperSlot::kAutostartThresholdMinDb,
                            namzero::LooperSlot::kAutostartThresholdMaxDb);
                        if (cfg.looper_autostart_threshold_db != raw) {
                            std::fprintf(stderr,
                                         "presets.json: looper.autostart_threshold_db=%.1f fuori da %.0f..%.0f, uso %.1f\n",
                                         raw, namzero::LooperSlot::kAutostartThresholdMinDb,
                                         namzero::LooperSlot::kAutostartThresholdMaxDb,
                                         cfg.looper_autostart_threshold_db);
                        }
                    }
                }
            }
            if (l.contains("max_seconds")) {
                if (!l["max_seconds"].is_number()) {
                    std::fprintf(stderr,
                                 "presets.json: looper.max_seconds deve essere un numero, uso %.0f\n",
                                 cfg.looper_max_seconds);
                } else {
                    const double raw = l["max_seconds"].get<double>();
                    if (!std::isfinite(raw)) {
                        std::fprintf(stderr,
                                     "presets.json: looper.max_seconds non valido, uso %.0f\n",
                                     cfg.looper_max_seconds);
                    } else {
                        cfg.looper_max_seconds = std::clamp(
                            raw, namzero::LooperSlot::kMaxSecondsMin,
                            namzero::LooperSlot::kMaxSecondsMax);
                        if (cfg.looper_max_seconds != raw) {
                            std::fprintf(stderr,
                                         "presets.json: looper.max_seconds=%.0f fuori da %.0f..%.0f, uso %.0f\n",
                                         raw, namzero::LooperSlot::kMaxSecondsMin,
                                         namzero::LooperSlot::kMaxSecondsMax,
                                         cfg.looper_max_seconds);
                        }
                    }
                }
            }
        }
    }
    std::printf("looper: autostart %s | soglia %.1f dBFS | %.0f s\n",
                cfg.looper_autostart ? "on" : "off", cfg.looper_autostart_threshold_db,
                cfg.looper_max_seconds);

    // Unico punto che scrive master_gain: base (gain_db del preset) * volume
    // globale * boost. Va usato da startup, comandi boost/volume e MIDI, cosi'
    // i due guadagni non si perdono a vicenda.
    const auto update_master = [&]() {
        const float vol = static_cast<float>(
            std::pow(10.0, static_cast<double>(volume_db.load(std::memory_order_relaxed)) / 20.0));
        const float boost = g_boost_on
                                ? static_cast<float>(std::pow(10.0, midi_cfg.boost_db / 20.0))
                                : 1.0f;
        master_gain.store(base_master * vol * boost, std::memory_order_relaxed);
    };
    update_master();
    // Slot richiesto da tasto o Program Change: il loop audio esce e main
    // ri-esegue il processo con il nuovo preset (buco ~300 ms).
    std::atomic<int> switch_slot{-1};
    // Chiede, fuori dal lock di controllo, di salvare il preset e ricaricarlo.
    // Serve ai parametri che richiedono di ricostruire uno slot (i tap della
    // IR): il lavoro va fatto quando ctrl_mtx e' gia' rilasciato.
    std::atomic<bool> pending_reload_after_save{false};

    // Ordine della catena: gate -> comp -> drive -> amp -> ir -> reverb.
    // Gli indici si memorizzano man mano: gli slot opzionali sposterebbero gli altri.
    namzero::Chain chain;

    // I parametri vanno applicati allo slot: senza queste chiamate il gate (e
    // il comp) restavano sui default compilati, qualunque cosa dicesse il preset.
    const std::size_t i_gate = chain.size();
    namzero::GateSlot* gate_ptr = nullptr;
    {
        auto gt = std::make_unique<namzero::GateSlot>();
        gate_ptr = gt.get();
        gt->set_threshold_db(static_cast<float>(cfg.gate_threshold_db));
        gt->set_attack_ms(static_cast<float>(cfg.gate_attack_ms));
        gt->set_release_ms(static_cast<float>(cfg.gate_release_ms));
        chain.add(std::move(gt));
    }
    const std::size_t i_comp = chain.size();
    namzero::CompSlot* comp_ptr = nullptr;
    {
        auto cp = std::make_unique<namzero::CompSlot>();
        comp_ptr = cp.get();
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
    const std::size_t i_filter = chain.size();
    namzero::ModSlot* filter_ptr = nullptr;
    {
        auto fl = std::make_unique<namzero::ModSlot>();
        filter_ptr = fl.get();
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

    const std::size_t i_drive = chain.size();
    namzero::DriveSlot* drive_ptr = nullptr;
    {
        auto dr = std::make_unique<namzero::DriveSlot>();
        drive_ptr = dr.get();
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
    std::size_t i_mod = kNoSlot;
    namzero::ModSlot* mod_ptr = nullptr;
    auto add_mod = [&]() {
        i_mod = chain.size();
        auto mod = std::make_unique<namzero::ModSlot>();
        mod_ptr = mod.get();
        mod->set_type(mod_type_enum(namzero::mod_type_index(cfg.mod_type)));
        mod->set_rate_hz(static_cast<float>(cfg.mod_cur().rate_hz));
        mod->set_depth(static_cast<float>(cfg.mod_cur().depth));
        mod->set_fx_mix(static_cast<float>(cfg.mod_cur().fx_mix));
        mod->set_feedback(static_cast<float>(cfg.mod_cur().feedback));
        mod->set_level_db(static_cast<float>(cfg.mod_cur().level_db));
        chain.add(std::move(mod));
    };
    if (mod_pre_amp) add_mod();

    const std::size_t i_amp = chain.size();
    namzero::NamSlot* amp_ptr = nullptr;
    // gear_type del modello caricato: serve allo stato live e al salvataggio
    // del preset. Puntatore e non copia, cosi' e' nullptr quando l'amp non e'
    // caricato (modello assente -> slot in bypass).
    const std::string* amp_gear = nullptr;
    const bool has_amp = cfg.amp_on && !cfg.amp_file.empty();
    // slim effettivo: con "Run A2 Full" si chiede sempre la taglia massima,
    // qualunque valore abbia il preset. 1.0 e' il massimo per contratto di
    // SlimmableModel, quindi vale per ogni A2 slimmable.
    const double amp_slim_eff = cfg.nam_full ? 1.0 : cfg.amp_slim;
    if (has_amp) {
        auto amp = std::make_unique<namzero::NamSlot>();
        if (!amp->load(cfg.amp_file, amp_slim_eff, err)) {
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
            amp_ptr = amp.get();
            amp_gear = &amp->gear_type();
            amp->set_output_db(cfg.amp_trim_db);
            amp->set_input_db(cfg.amp_input_db);
            if (!amp->gear_type().empty()) {
                std::printf("amp: gear_type=%s\n", amp->gear_type().c_str());
            }
            std::printf("amp: %s | slim %.2f%s%s | gain modello %.2f | trim %+.1f dB\n",
                        cfg.amp_file.c_str(), amp_slim_eff,
                        cfg.nam_full ? " (A2 Full)" : "",
                        amp->slimmable() ? "" : " (non slimmable)", amp->model_gain(),
                        cfg.amp_trim_db);
            chain.add(std::move(amp));
        }
    } else {
        chain.add(std::make_unique<namzero::GainSlot>(0.0f));
    }

    std::size_t i_ir = kNoSlot;
    namzero::IrSlot* ir_ptr = nullptr;
    const bool has_ir = cfg.ir_on && !cfg.ir_file.empty();
    if (has_ir) {
        i_ir = chain.size();
        auto ir = std::make_unique<namzero::IrSlot>();
        ir_ptr = ir.get();
        if (!ir->load(cfg.ir_file, cfg.ir_taps, err)) {
            // Stesso criterio del modello ampli: si avvisa e si va avanti senza
            // IR, invece di far morire il motore per un file mancante.
            std::fprintf(stderr,
                         "IR: %s\n"
                         "     lo slot IR e' disattivato per questo preset.\n",
                         err.c_str());
            i_ir = kNoSlot;
        } else {
            ir->set_output_db(cfg.ir_output_db);
            std::printf("IR: %s | %zu tap (%.1f ms @ 48 kHz) | out %+.1f dB\n",
                        cfg.ir_file.c_str(), ir->taps(),
                        static_cast<double>(ir->taps()) * 1000.0 / 48000.0,
                        cfg.ir_output_db);
            chain.add(std::move(ir));
        }
    }

    if (!mod_pre_amp) add_mod();

    // Delay e riverbero esistono sempre, anche se spenti: cosi' il tasto di
    // bypass funziona con qualunque preset, invece di non fare nulla in silenzio.
    const std::size_t i_delay = chain.size();
    namzero::DelaySlot* delay_slot = nullptr;
    {
        auto dl = std::make_unique<namzero::DelaySlot>();
        delay_slot = dl.get();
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

    const std::size_t i_reverb = chain.size();
    namzero::ReverbSlot* reverb_ptr = nullptr;
    {
        auto rv = std::make_unique<namzero::ReverbSlot>();
        reverb_ptr = rv.get();
        rv->set_wet(static_cast<float>(cfg.reverb_mix));
        rv->set_room_size(static_cast<float>(cfg.reverb_size));
        rv->set_damp(static_cast<float>(cfg.reverb_damp));
        chain.add(std::move(rv));
    }

    // Looper a fine catena: buffer preallocato all'avvio (default 60 s stereo,
    // configurabile con looper.max_seconds). Autostart e soglia sono opzioni
    // globali lette da presets.json e modificabili dal vivo.
    namzero::LooperSlot* looper_ptr = nullptr;
    {
        auto lp = std::make_unique<namzero::LooperSlot>(cfg.looper_max_seconds);
        looper_ptr = lp.get();
        looper_ptr->set_autostart(cfg.looper_autostart);
        looper_ptr->set_autostart_threshold_db(cfg.looper_autostart_threshold_db);
        chain.add(std::move(lp));
    }

    // EQ globale a 5 bande: sempre presente, ultimo stadio della catena (dopo
    // riverbero e looper), prima del gain master/boost. L'on/off passa da
    // chain.set_enabled come gli altri slot.
    const std::size_t i_eq = chain.size();
    namzero::EqSlot* eq_ptr = nullptr;
    {
        auto eq = std::make_unique<namzero::EqSlot>();
        eq_ptr = eq.get();
        for (std::size_t i = 0; i < cfg.eq_gains.size(); ++i) {
            eq->set_gain(static_cast<int>(i), static_cast<float>(cfg.eq_gains[i]));
        }
        chain.add(std::move(eq));
    }


    // --print-config: valori letti DAGLI SLOT, non dal Config. E' la verifica
    // che il preset sia arrivato fino in fondo (lettura + applicazione); il
    // confronto con i JSON lo fa scripts/verify_presets.py.
    if (cfg.print_config) {
        const auto mod_name = [](namzero::ModSlot::Type t) { return mod_enum_name(t); };
        auto drive_name = [](namzero::DriveSlot::Type t) {
            switch (t) {
                case namzero::DriveSlot::Type::kKlon: return "klon";
                case namzero::DriveSlot::Type::kTubescreamer: return "tubescreamer";
                default: return "fuzz";
            }
        };
        auto delay_mode_name = [](namzero::DelaySlot::Mode m) {
            switch (m) {
                case namzero::DelaySlot::Mode::kPingPong: return "ping_pong";
                case namzero::DelaySlot::Mode::kPingPongStereo: return "ping_pong_stereo";
                default: return "stereo";
            }
        };

        std::printf("cfg.gate.threshold_db=%.4f\n", gate_ptr->threshold_db());
        std::printf("cfg.gate.attack_ms=%.4f\n", gate_ptr->attack_ms());
        std::printf("cfg.gate.release_ms=%.4f\n", gate_ptr->release_ms());

        std::printf("cfg.comp.threshold_db=%.4f\n", comp_ptr->threshold_db());
        std::printf("cfg.comp.ratio=%.4f\n", comp_ptr->ratio());
        std::printf("cfg.comp.attack_ms=%.4f\n", comp_ptr->attack_ms());
        std::printf("cfg.comp.release_ms=%.4f\n", comp_ptr->release_ms());
        std::printf("cfg.comp.makeup_db=%.4f\n", comp_ptr->makeup_db());

        std::printf("cfg.drive.type=%s\n", drive_name(drive_ptr->type()));
        std::printf("cfg.drive.amount=%.4f\n", drive_ptr->drive());
        std::printf("cfg.drive.tone=%.4f\n", drive_ptr->tone());
        std::printf("cfg.drive.level_db=%.4f\n", drive_ptr->level_db());
        std::printf("cfg.drive.blend=%.4f\n", drive_ptr->blend());
        std::printf("cfg.drive.mid_db=%.4f\n", drive_ptr->mid_db());
        std::printf("cfg.drive.low_db=%.4f\n", drive_ptr->low_db());

        std::printf("cfg.mod.type=%s\n", mod_name(mod_ptr->type()));
        std::printf("cfg.mod.rate_hz=%.4f\n", mod_ptr->rate_hz());
        std::printf("cfg.mod.depth=%.4f\n", mod_ptr->depth());
        std::printf("cfg.mod.fx_mix=%.4f\n", mod_ptr->fx_mix());
        std::printf("cfg.mod.feedback=%.4f\n", mod_ptr->feedback());
        std::printf("cfg.mod.level_db=%.4f\n", mod_ptr->level_db());
        std::printf("cfg.mod.position=%s\n", cfg.mod_position.c_str());

        std::printf("cfg.filter.on=%d\n", 0);
        std::printf("cfg.filter.rate_hz=%.4f\n", filter_ptr->rate_hz());
        std::printf("cfg.filter.depth=%.4f\n", filter_ptr->depth());
        std::printf("cfg.filter.q=%.4f\n", filter_ptr->wah_q());
        std::printf("cfg.filter.mix=%.4f\n", filter_ptr->wah_mix());
        std::printf("cfg.filter.low_hz=%.4f\n", filter_ptr->wah_low_hz());
        std::printf("cfg.filter.high_hz=%.4f\n", filter_ptr->wah_high_hz());
        std::printf("cfg.filter.position=%.4f\n", filter_ptr->position());

        std::printf("cfg.amp.file=%s\n", cfg.amp_file.c_str());
        std::printf("cfg.amp.slim=%.4f\n", cfg.amp_slim);
        std::printf("cfg.nam.full=%d\n", cfg.nam_full ? 1 : 0);
        std::printf("cfg.amp.trim_db=%.4f\n", cfg.amp_trim_db);
        std::printf("cfg.amp.input_db=%.4f\n", cfg.amp_input_db);
        std::printf("cfg.ir.output_db=%.4f\n", cfg.ir_output_db);

        std::printf("cfg.ir.file=%s\n", cfg.ir_file.c_str());
        std::printf("cfg.ir.taps=%zu\n", ir_ptr != nullptr ? ir_ptr->taps() : 0u);

        std::printf("cfg.delay.time_ms=%.4f\n", delay_slot->time_ms());
        std::printf("cfg.delay.feedback=%.4f\n", delay_slot->feedback());
        std::printf("cfg.delay.mix=%.4f\n", delay_slot->mix());
        std::printf("cfg.delay.tone=%.4f\n", delay_slot->tone());
        std::printf("cfg.delay.mode=%s\n", delay_mode_name(delay_slot->mode()));

        std::printf("cfg.reverb.mix=%.4f\n", reverb_ptr->wet());
        std::printf("cfg.reverb.size=%.4f\n", reverb_ptr->room_size());
        std::printf("cfg.reverb.damp=%.4f\n", reverb_ptr->damp());

        std::printf("cfg.eq.on=%d\n", cfg.eq_on ? 1 : 0);
        std::printf("cfg.eq.volume_db=%.4f\n", cfg.eq_volume_db);
        for (std::size_t i = 0; i < cfg.eq_gains.size(); ++i) {
            std::printf("cfg.eq.gain%zu=%.4f\n", i, eq_ptr->gain_db(static_cast<int>(i)));
        }

        // Mappa MIDI effettiva, blocco "triggers" compreso: --print-config e'
        // la verifica che midi.json sia arrivato al motore senza errori e che
        // ogni azione abbia il comando che ci si aspetta (CC o PC + canale).
        for (std::size_t i = 0; i < namzero::kMidiActionCount; ++i) {
            const char* name = namzero::midi_action_name(
                static_cast<namzero::MidiAction>(i));
            const namzero::MidiTrigger& t = midi_cfg.triggers[i];
            if (t.set) {
                std::printf("cfg.midi.trigger.%s=%s:%d@%s\n", name,
                            t.is_pc ? "pc" : "cc", t.num,
                            t.channel > 0 ? std::to_string(t.channel).c_str() : "any");
                continue;
            }
            const int cc = midi_cfg.slot_cc[i];
            if (cc >= 0) std::printf("cfg.midi.cc.%s=%d\n", name, cc);
        }
        return 0;
    }


    // Istanza singola: il device audio e' esclusivo, e un residuo in background
    // fa fallire l'avvio con un "device busy" che sembra un problema di config.
    // NAMZERO_LOCK permette di avviare una seconda istanza su un lock diverso:
    // serve alle misure (xrun, jitter) mentre l'app normale sta suonando, che
    // altrimenti sarebbero impossibili senza chiuderla.
    // Su Windows /tmp non esiste: il file sta in %TEMP%, lo stesso posto del
    // socket di controllo (vedi EngineLock).
#if defined(_WIN32)
    std::string lock_path = win_temp_dir() + "\\namzero-lite.lock";
#else
    std::string lock_path = "/tmp/namzero-lite.lock";
#endif
    if (const char* env = std::getenv("NAMZERO_LOCK"); env != nullptr && env[0] != '\0') {
        lock_path = env;
    }
    EngineLock instance_lock;
    {
        std::string owner;
        std::string lock_err;
        if (!instance_lock.acquire(lock_path, owner, lock_err)) {
            // Il PID nel file dice chi tiene il device: senza, l'unica via e' pkill.
            if (!owner.empty()) {
                std::fprintf(stderr,
                             "errore: gia' in esecuzione il processo %s "
                             "(fermalo con: kill %s)\n",
                             owner.c_str(), owner.c_str());
            } else {
                std::fprintf(stderr, "errore: un'altra istanza e' gia' in esecuzione\n");
            }
            return 1;
        }
        // Non fatale, come su POSIX quando il file non si apre: si dice e si
        // prosegue (il device audio fara' da arbitro).
        if (!lock_err.empty()) std::fprintf(stderr, "%s\n", lock_err.c_str());
    }

    namzero::AudioConfig acfg;
    acfg.device = cfg.device;
    acfg.rate = cfg.rate;
    acfg.period_frames = cfg.period;
    acfg.periods = cfg.periods;
    acfg.input = cfg.input_channel;
    acfg.output = cfg.output_channel;

    AudioEngine io;
    // Fallback: device configurato -> "default" -> "hw:XTONE". Un device
    // sbagliato non deve zittire la chitarra: si prova il successivo, con log
    // esplicito. Se NESSUNO si apre il motore resta vivo in modalita' offline
    // (niente audio) per far correggere la config dalla web UI: senza questo
    // systemd lo riavvierebbe in loop e la UI non potrebbe rimandare il reload.
    bool audio_online = false;
    std::string audio_used;
    std::string audio_error;
    for (const auto& candidate : namzero::audio_device_candidates(cfg.device)) {
        namzero::AudioConfig try_cfg = acfg;
        try_cfg.device = candidate;
        std::string open_err;
        if (io.open(try_cfg, open_err)) {
            audio_online = true;
            audio_used = candidate;
            if (candidate != cfg.device) {
                std::fprintf(stderr,
                             "audio: il device configurato \"%s\" non si apre "
                             "(ultimo errore: %s); fallback su \"%s\"\n",
                             cfg.device.c_str(), audio_error.c_str(), candidate.c_str());
            }
            break;
        }
        if (!audio_error.empty()) audio_error += " | ";
        audio_error += candidate + ": " + open_err;
        std::fprintf(stderr, "audio: apertura \"%s\" fallita: %s\n",
                     candidate.c_str(), open_err.c_str());
    }
    if (!audio_online) {
        io.configure_offline(cfg.rate, cfg.period, cfg.periods, cfg.input_channel,
                             cfg.output_channel);
        std::fprintf(stderr,
                     "audio: nessun device apribile (%s).\n"
                     "       il motore resta attivo SENZA audio per permettere la "
                     "correzione da Impostazioni > Interfaccia audio;\n"
                     "       scegli il device giusto (o plughw:CARD,DEV) e premi Applica.\n",
                     audio_error.c_str());
    } else {
        if (audio_used != cfg.device) {
            std::fprintf(stderr,
                         "audio: in uso \"%s\" (fallback; il configurato resta \"%s\")\n",
                         audio_used.c_str(), cfg.device.c_str());
        }
        std::printf("audio: %s | %u Hz | periodo %u frame | buffer %u frame | %u periodi | input %u | output %u\n",
                    io.device().c_str(), io.rate(), io.period_frames(),
                    io.buffer_frames(), io.periods(), io.input_channel(),
                    io.output_channel());
    }
    chain.prepare(io.rate(), io.period_frames());

    // MIDI: si apre prima di costruire la catena, perche' se il pedale c'e'
    // l'auto-engage prende il comando dello slot mod fin dall'avvio.
    std::vector<std::string> midi_dev_names;
    std::vector<std::string> midi_open_names;
    std::vector<std::unique_ptr<namzero::MidiInput>> midis;
    if (midi_cfg.enabled) {
        std::vector<std::string> devs = midi_cfg.devices;
        if (devs.empty()) devs.push_back(midi_cfg.device);
        midi_dev_names = devs;
        for (const auto& dev : devs) {
            auto in = std::make_unique<namzero::MidiInput>();
            std::string merr;
            if (in->open(dev, merr)) {
                std::printf("midi: %s\n", dev.c_str());
                midis.push_back(std::move(in));
                midi_open_names.push_back(dev);
            } else {
                std::fprintf(stderr, "midi: %s: %s (salto)\n", dev.c_str(), merr.c_str());
            }
        }
        if (!midis.empty()) {
            std::printf("midi: espressione CC (multipli) | switch %s\n",
                        midi_cfg.switches.c_str());
            for (std::size_t i = 0; i < namzero::kMidiActionCount; ++i) {
                const char* name = namzero::midi_action_name(
                    static_cast<namzero::MidiAction>(i));
                const namzero::MidiTrigger& t = midi_cfg.triggers[i];
                if (t.set) {
                    // Un trigger esplicito prevale sul CC di "cc".
                    if (t.is_pc) {
                        if (t.channel > 0) {
                            std::printf("  %-6s PC%d ch%d\n", name, t.num, t.channel);
                        } else {
                            std::printf("  %-6s PC%d (qualsiasi canale)\n", name, t.num);
                        }
                    } else if (t.channel > 0) {
                        std::printf("  %-6s CC%d ch%d\n", name, t.num, t.channel);
                    } else {
                        std::printf("  %-6s CC%d (qualsiasi canale)\n", name, t.num);
                    }
                    continue;
                }
                const int cc = namzero::effective_action_cc(
                    midi_cfg, static_cast<namzero::MidiAction>(i));
                if (cc >= 0) {
                    std::printf("  %-6s CC%d\n", name, cc);
                }
            }
            auto print_select = [](const char* label, const int* ccs, std::size_t count) {
                bool any = false;
                std::string line;
                for (std::size_t i = 0; i < count; ++i) {
                    if (ccs[i] < 0) continue;
                    if (any) line += "/";
                    line += std::to_string(ccs[i]);
                    any = true;
                }
                if (any) std::printf("  %-6s CC%s\n", label, line.c_str());
            };
            print_select("mod", midi_cfg.mod_select_cc.data(), namzero::kModTypeCount);
            print_select("drive", midi_cfg.drive_select_cc.data(), namzero::kDriveTypeCount);
            print_select("delay", midi_cfg.delay_select_cc.data(), namzero::kDelayModeCount);
            if (midi_cfg.boost_cc >= 0) {
                std::printf("  %-6s CC%d (+%.1f dB)\n", "boost", midi_cfg.boost_cc,
                            midi_cfg.boost_db);
            }
        }
    }
    // LED del G-Board: Note On ch1, una nota per LED (1-based: nota N = LED N),
    // 127 acceso. Si manda solo al cambio di stato (vedi apply_leds).
    namzero::MidiOutput led_out;
    {
        // Il device della G-Board non e' un dato da configurare: si usa il nome
        // scritto in midi.json se c'e', altrimenti si cerca. Sono i nomi con cui
        // le tre piattaforme la espongono (ALSA "hw:V106", CoreMIDI
        // "iCON G_Boar V1.03"). La corrispondenza e' per sottostringa, quindi
        // "G_Boar" basta e non serve la versione del firmware.
        std::vector<std::string> candidati;
        if (!midi_cfg.gboard_device.empty()) candidati.push_back(midi_cfg.gboard_device);
        for (const char* c : {"G_Boar", "gboard", "iCON", "V106"}) candidati.emplace_back(c);
        std::string lerr;
        for (const auto& cand : candidati) {
            if (led_out.open(cand, lerr)) {
                std::printf("led: %s (un LED per slot, nota = numero del tasto)\n",
                            cand.c_str());
                break;
            }
        }
        if (!led_out.is_open()) {
            // Non e' un errore: senza pedaliera collegata il motore suona lo
            // stesso. Il messaggio resta perche' aiuta a capire "perche' i LED
            // non si accendono".
            std::fprintf(stderr, "led: nessuna G-Board fra le uscite MIDI (%s)\n",
                         lerr.c_str());
        }
    }

    // Bridge BLE: il motore fa da server, il bridge si connette e scrive byte
    // MIDI. Se la socket non si apre si prosegue: il pedale USB funziona lo stesso.
    namzero::MidiSocket ble;
    if (!midi_cfg.ble_socket.empty()) {
        std::string berr;
        if (ble.listen(midi_cfg.ble_socket, berr)) {
            std::printf("midi: bridge BLE in ascolto su %s\n", midi_cfg.ble_socket.c_str());
        } else {
            std::fprintf(stderr, "midi: bridge BLE: %s (si prosegue senza)\n", berr.c_str());
        }
    }

    namzero::ControlSocket ctl;
    {
        // Path per-utente. Il nome fisso in /tmp non e' sicuro: /tmp ha lo
        // sticky bit, quindi un residuo di un'altra esecuzione appartenente a
        // un ALTRO utente (tipico: la GUI lanciata una volta con sudo) non e'
        // cancellabile dal processo corrente. Il bind falliva con EADDRINUSE e
        // il motore proseguiva senza socket: la web UI non poteva piu' leggere
        // lo stato ne' cambiare preset, mentre audio e MIDI funzionavano. Il
        // sintomo era "la GUI non si collega", che non faceva pensare a /tmp.
        //
        // Con l'uid nel nome ogni utente ha la sua socket e i residui altrui
        // non bloccano nulla. La web UI calcola lo stesso nome (server.py).
        // NAMZERO_CTL_SOCKET permette di fissarlo (serve ai test): su Windows
        // il nome indica il file-porta invece della socket Unix.
        std::string ctl_path;
        if (const char* env = std::getenv("NAMZERO_CTL_SOCKET");
            env != nullptr && env[0] != '\0') {
            ctl_path = env;
        } else {
#if defined(_WIN32)
            // Su Windows il canale e' TCP su 127.0.0.1, non AF_UNIX: il Python
            // che serve la web UI non espone socket.AF_UNIX (CPython compila
            // _socket con _WIN32_WINNT=Win8, mentre i winsock dichiarano
            // AF_UNIX solo da Windows 10 RS3), quindi la UI non poteva parlare
            // col motore pur essendo il sistema capace. Il motore scrive la
            // porta effimera in %TEMP% e la UI la legge da li': i due file
            // devono avere lo stesso nome carattere per carattere.
            std::string user = "utente";
            if (const char* u = std::getenv("USERNAME"); u != nullptr && u[0] != '\0') {
                user = u;
            }
            for (char& c : user) {
                if (c == '\\' || c == '/' || c == ':' || c == ' ') c = '_';
            }
            ctl_path = win_temp_dir() + "\\namzero-lite-ctl-" + user + ".port";
#else
            ctl_path = "/tmp/namzero-lite-ctl." + std::to_string(::getuid()) + ".sock";
#endif
        }
        std::string cerr_;
#if defined(_WIN32)
        std::string endpoint;
        const bool ctl_ok = ctl.listen_loopback(ctl_path, cerr_, endpoint);
#else
        const bool ctl_ok = ctl.listen(ctl_path, cerr_);
        const std::string& endpoint = ctl_path;
#endif
        if (ctl_ok) {
            std::printf("ctl: %s (JSON per la UI)\n", endpoint.c_str());
        } else {
            // Non e' un errore da poco: senza questo canale la web UI mostra i
            // controlli ma non possono funzionare. Va detto, non nascosto.
#if defined(_WIN32)
            std::fprintf(stderr,
                         "ctl: %s\n"
                         "     la web UI NON potra' leggere lo stato ne' cambiare "
                         "preset.\n"
                         "     controlla di potersi connettere a 127.0.0.1 e che "
                         "%%TEMP%% sia scrivibile: %s\n",
                         cerr_.c_str(), ctl_path.c_str());
#else
            std::fprintf(stderr,
                         "ctl: %s\n"
                         "     la web UI NON potra' leggere lo stato ne' cambiare "
                         "preset.\n"
                         "     se il file esiste ed e' di un altro utente: "
                         "rm -f %s\n",
                         cerr_.c_str(), ctl_path.c_str());
#endif
        }
    }

    // Regola: il filter non parte mai acceso. In esecuzione lo accende
    // l'auto-engage dell'espressione oppure un trigger MIDI assegnato
    // (azione "filter" in midi.json), che e' spento di default: senza
    // mappatura il filter resta comandato dal solo pedale.
    cfg.filter_on = false;
    if (cfg.mod_type == "wah") cfg.mod_type = "tremolo";  // non deve succedere, ma...

    chain.set_enabled(i_gate, cfg.gate_on);
    chain.set_enabled(i_comp, cfg.comp_on);
    chain.set_enabled(i_filter, false);
    chain.set_enabled(i_drive, cfg.drive_on);
    chain.set_enabled(i_mod, cfg.mod_on);
    chain.set_enabled(i_amp, has_amp);
    if (i_ir != kNoSlot) chain.set_enabled(i_ir, true);
    chain.set_enabled(i_delay, cfg.delay_on);
    chain.set_enabled(i_reverb, cfg.reverb_on);
    chain.set_enabled(i_eq, cfg.eq_on);
    chain.reset();

    std::printf("gate: soglia %.1f dB | attack %.1f ms | release %.0f ms\n",
                cfg.gate_threshold_db, cfg.gate_attack_ms, cfg.gate_release_ms);
    std::printf("comp: soglia %.1f dB | ratio %.1f | attack %.1f ms | release %.0f ms | makeup %.1f dB\n",
                cfg.comp_threshold_db, cfg.comp_ratio, cfg.comp_attack_ms, cfg.comp_release_ms,
                cfg.comp_makeup_db);
    std::printf("filter: wah spento (auto-engage) | q %.1f | mix %.2f | %.0f..%.0f Hz | pos %.2f\n",
                cfg.filter_q, cfg.filter_mix, cfg.filter_low_hz, cfg.filter_high_hz,
                cfg.filter_position);
    std::printf("slot: gate %s | comp %s | filter %s | drive %s (%s) | mod %s (%s, %s) | amp %s | ir %s | delay %s | reverb %s | eq %s\n",
                cfg.gate_on ? "on" : "off", cfg.comp_on ? "on" : "off",
                cfg.filter_on ? "on" : "off",
                cfg.drive_on ? "on" : "off", cfg.drive_type.c_str(),
                cfg.mod_on ? "on" : "off", cfg.mod_type.c_str(), cfg.mod_position.c_str(),
                has_amp ? "on" : "off", has_ir ? "on" : "off",
                cfg.delay_on ? "on" : "off", cfg.reverb_on ? "on" : "off",
                cfg.eq_on ? "on" : "off");
    std::printf("eq: %s | 80 %+.1f | 250 %+.1f | 800 %+.1f | 2.5k %+.1f | 8k %+.1f dB | volume %+.1f dB\n",
                cfg.eq_on ? "on" : "off", cfg.eq_gains[0], cfg.eq_gains[1],
                cfg.eq_gains[2], cfg.eq_gains[3], cfg.eq_gains[4], cfg.eq_volume_db);
    std::string chain_desc = "gate -> comp -> filter(wah) -> drive -> ";
    if (mod_pre_amp) chain_desc += "mod -> ";
    chain_desc += "amp";
    if (has_ir) chain_desc += " -> ir";
    if (!mod_pre_amp) chain_desc += " -> mod";
    chain_desc += " -> delay -> reverb -> looper -> eq";
    std::printf("catena: %s\n", chain_desc.c_str());
    // "Latenza catena" = solo il ritardo introdotto dall'elaborazione (0 con
    // il convolutore overlap-save). Il ritardo che l'utente percepisce e'
    // un'altra cosa: e' il buffer ALSA, che dipende da quanti frame si
    // accumulano prima di poter suonare. Stamparli insieme evita che uno "0"
    // venga letto come "nessun ritardo".
    // Il rate non e' sempre 48000: su Windows il device puo' negoziare 44100
    // (misurato sul campo: periodo 970 frame a 44,1 kHz). Dividere per 48000
    // sottostimava la latenza del 9% proprio quando il numero conta.
    const double rate_hz = io.rate() > 0 ? static_cast<double>(io.rate()) : 48000.0;
    // Quanto silenzio si mette davanti al primo blocco. Si calcola qui perche'
    // la latenza stampata deve contarlo, e si usa piu' sotto.
    //
    // Regola: un periodo, e mai piu' di 10 ms - la regola e' spiegata dove si
    // applica (prime_playback piu' avanti).
    const std::size_t priming_frames = std::max<std::size_t>(
        io.period_frames(),
        std::min<std::size_t>(2 * io.period_frames(),
                              static_cast<std::size_t>(io.rate() / 100)));
    const std::size_t latency = chain.latency_frames();
    const double latency_ms = static_cast<double>(latency) * 1000.0 / rate_hz;
    // Il termine che conta NON e' la capacita' dell'anello (periodi x periodo):
    // in regime l'anello tiene un periodo, non tutti. Stampare la capacita'
    // diceva 66 ms dove se ne sentono 45, e leggeva come "troppa latenza"
    // qualcosa che e' margine di sicurezza. Si stampa il periodo (il ritardo
    // che l'audio subisce davvero passando per la quantizzazione) e la
    // capacita' a parte, chiamandola margine.
    const double buf_ms = static_cast<double>(io.period_frames()) * 1000.0 / rate_hz;
    const double cap_ms = static_cast<double>(io.buffer_frames()) * 1000.0 / rate_hz;
    // Il silenzio del priming sta davanti all'audio e in CoreAudio/WASAPI resta
    // nell'anello: e' latenza anche lui. Non lo si dichiarava, e su Windows con
    // periodo 1056 erano 22 ms non contati.
    const double prime_ms = static_cast<double>(priming_frames) * 1000.0 / rate_hz;
    std::printf("latenza elaborazione: %zu campioni (%.2f ms) — nessun ritardo "
                "aggiunto dalla catena\n", latency, latency_ms);
    if (io.online()) {
        std::printf("latenza totale: %.2f ms (periodo %u frame, %.2f ms, + %.2f ms di "
                    "priming, + %.2f ms di catena; margine anello %.2f ms)\n",
                    buf_ms + prime_ms + latency_ms, io.period_frames(), buf_ms,
                    prime_ms, latency_ms, cap_ms);
        std::printf("  il periodo lo decide il driver: se e' grande, la latenza non "
                    "scende con piu' CPU. Con WASAPI condiviso non lo si impone.\n");
    }
    std::printf("tasti: g gate | c comp | o overdrive | k modello drive | p modo delay | + - volume amp\n"
                "        m mod | w tipo mod | , . filter\n"
                "        d delay | t tap tempo | i ir | r reverb | s salva | q o Ctrl+C esci\n");
    std::fflush(stdout);

    // CC -> azione, costruita una volta sola: il thread MIDI non deve fare una
    // catena di confronti. midi.json ha gia' rifiutato i doppioni.
    // Le azioni con un trigger esplicito NON entrano qui: le risolve
    // match_trigger, che conosce tipo di messaggio e canale. Se ci finissero,
    // un trigger CC legato al canale 5 scatterebbe anche sul canale 1 (questa
    // tabella non ha canali: era il comportamento storico di "cc").
    std::array<int8_t, 128> cc_action{};
    cc_action.fill(-1);
    for (std::size_t i = 0; i < namzero::kMidiActionCount; ++i) {
        if (midi_cfg.triggers[i].set) continue;
        const int cc = midi_cfg.slot_cc[i];
        if (cc >= 0) cc_action[static_cast<std::size_t>(cc)] = static_cast<int8_t>(i);
    }
    std::array<int8_t, 128> cc_drive_select{};
    cc_drive_select.fill(-1);
    for (std::size_t i = 0; i < namzero::kDriveTypeCount; ++i) {
        const int cc = midi_cfg.drive_select_cc[i];
        if (cc >= 0) cc_drive_select[static_cast<std::size_t>(cc)] = static_cast<int8_t>(i);
    }

    std::array<int8_t, 128> cc_delay_select{};
    cc_delay_select.fill(-1);
    for (std::size_t i = 0; i < namzero::kDelayModeCount; ++i) {
        const int cc = midi_cfg.delay_select_cc[i];
        if (cc >= 0) cc_delay_select[static_cast<std::size_t>(cc)] = static_cast<int8_t>(i);
    }

    std::array<int8_t, 128> cc_mod_select{};
    cc_mod_select.fill(-1);
    for (std::size_t i = 0; i < namzero::kModTypeCount; ++i) {
        const int cc = midi_cfg.mod_select_cc[i];
        if (cc >= 0) cc_mod_select[static_cast<std::size_t>(cc)] = static_cast<int8_t>(i);
    }


    // Tabella azione -> slot. Una lista sola con il nome accanto, invece di
    // due array paralleli: se un'azione nuova viene messa nella riga sbagliata
    // il controllo qui sotto lo dice all'avvio, invece di far comandare al
    // pedale il blocco accanto (un errore che non si nota finche' non si preme).
    struct ActionSlot {
        namzero::MidiAction action;
        std::size_t index;
        bool* flag;
    };
    const std::array<ActionSlot, namzero::kMidiActionCount> action_slots = {{
        {namzero::MidiAction::kGate,   i_gate,   &cfg.gate_on},
        {namzero::MidiAction::kComp,   i_comp,   &cfg.comp_on},
        {namzero::MidiAction::kFilter, i_filter, &cfg.filter_on},
        {namzero::MidiAction::kDrive,  i_drive,  &cfg.drive_on},
        {namzero::MidiAction::kMod,    i_mod,    &cfg.mod_on},
        {namzero::MidiAction::kAmp,    i_amp,    &cfg.amp_on},
        {namzero::MidiAction::kIr,     i_ir,     &cfg.ir_on},
        {namzero::MidiAction::kDelay,  i_delay,  &cfg.delay_on},
        {namzero::MidiAction::kReverb, i_reverb, &cfg.reverb_on},
    }};

    std::array<std::size_t, namzero::kMidiActionCount> slot_index{};
    std::array<bool*, namzero::kMidiActionCount> slot_flag{};
    for (std::size_t i = 0; i < namzero::kMidiActionCount; ++i) {
        slot_index[i] = action_slots[i].index;
        slot_flag[i] = action_slots[i].flag;
        // Le azioni sono indicizzate per valore di MidiAction (CC, trigger,
        // LED, --print-config): una riga fuori posto sposterebbe tutti i
        // comandi successivi. Meglio fermarsi che suonare il blocco sbagliato.
        if (action_slots[i].action != static_cast<namzero::MidiAction>(i)) {
            std::fprintf(stderr,
                         "errore interno: tabella azioni MIDI fuori ordine alla riga "
                         "%zu (%s invece di %s)\n",
                         i, namzero::midi_action_name(action_slots[i].action),
                         namzero::midi_action_name(
                             static_cast<namzero::MidiAction>(i)));
            return 1;
        }
    }

    const std::size_t frames = io.period_frames();
    const std::size_t samples = frames * 2;

    std::vector<int32_t> in_i32(samples, 0);
    std::vector<int32_t> out_i32(samples, 0);
    std::vector<float> buf(samples, 0.0f);

    // Accordatore: il thread audio copia qui il segnale DRY (input PRIMA della
    // catena). Il ring e' lock-free e non alloca: il thread di analisi legge
    // gli ultimi 4096 campioni ~15 volte al secondo.
    namzero::TunerTap tuner_tap;

    // Priming del playback: si riempie l'anello di uscita di silenzio, cosi'
    // il device non trova il vuoto alla prima callback. Quel silenzio pero'
    // sta DAVANTI all'audio e resta li' in regime: e' latenza aggiunta, non un
    // cuscino temporaneo.
    //
    // Regola: un periodo, e mai piu' di 10 ms.
    //   - ALSA/macOS, periodo 64: 2 periodi = 128 frame = 2,7 ms. Si teneva
    //     cosi' (un periodo solo sarebbe 1,3 ms, margine inutile).
    //   - WASAPI, dove "periodo" e' il buffer dell'engine (480 frame = 10 ms):
    //     2 periodi erano 960 frame = 20 ms di ritardo puro. Con la macchina
    //     dell'utente che suona "lag altissimo" era meta' del problema.
    //   - periodi grandi (2048 su ALSA): si prime comunque un periodo intero,
    //     altrimenti la prima callback trova l'anello mezzo vuoto.
    // Il minimo di 10 ms evita di scendere sotto un periodo quando il periodo
    // e' grande; il massimo evita di aggiungere ritardo quando e' gia' grande.
    const std::size_t prime = priming_frames;
    if (audio_online && !io.prime_playback(prime)) {
        std::fprintf(stderr,
                     "attenzione: priming del playback fallito, "
                     "possibile underrun iniziale\n");
    }

    if (!namzero::rt::install(err, io.period_frames(), io.rate())) {
        // Non e' un errore fatale: senza priorita' FIFO si suona lo stesso, ma
        // con buffer piccoli gli xrun diventano probabili. Il rimedio va detto,
        // altrimenti sembra che il programma sia rotto.
#if defined(_WIN32)
        std::fprintf(stderr,
                     "nota: priorita' realtime non disponibile (%s)\n"
                     "      si prosegue a priorita' normale: possibili xrun con buffer piccoli.\n",
                     err.c_str());
#else
        std::fprintf(stderr,
                     "nota: priorita' realtime non disponibile (%s)\n"
                     "      si prosegue a priorita' normale: possibili xrun con buffer piccoli.\n"
                     "      per abilitarla, dopo ogni build: scripts/build.sh\n"
                     "      (oppure: sudo setcap cap_sys_nice,cap_ipc_lock+ep ./build/namzero-lite)\n",
                     err.c_str());
#endif
    }

    Stats stats;
    std::atomic<bool> stats_stop{false};

    // Misuratore di uscita: tiene livello RMS e picco con decadimento.
    // Scritto dal thread audio, letto da build_state (thread di controllo).
    // Sono due atomi lock-free e non un mutex di proposito: il thread audio
    // non deve mai aspettare un lock. Con il mutex, se il thread di controllo
    // veniva sospeso mentre lo teneva, il thread audio restava fermo e il
    // buffer si svuotava: un click ogni tanto, difficilissimo da attribuire.
    namzero::Meter meter;
    std::atomic<float> meter_level_db{namzero::Meter::kFloor};
    std::atomic<float> meter_peak_db{namzero::Meter::kFloor};

    // In modalita' normale il thread tace: parla solo se qualcosa non va.
    const double period_us =
        static_cast<double>(io.period_frames()) * 1e6 / static_cast<double>(io.rate());
    const uint64_t warn_us = static_cast<uint64_t>(period_us * 0.85);
    const bool verbose = cfg.stats;

    std::thread stats_thread([&stats, &io, &stats_stop, verbose, period_us, warn_us]() {
        uint64_t prev_blocks = 0;
        uint64_t prev_xruns = 0;
        uint64_t prev_over = 0;
        uint64_t prev_under = 0;
        bool first = true;

        while (g_running.load() && !stats_stop.load()) {
            for (int i = 0; i < 50 && g_running.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            const uint64_t blocks = stats.blocks.load();
            const uint64_t xruns = stats.xruns.load();
            const uint64_t max_us = stats.max_us.exchange(0);
            const uint64_t new_xruns = xruns - prev_xruns;
            // Contatori del backend (oggi solo CoreAudio li tiene): sono i
            // glitch che non tornano come errore al chiamante, quindi l'unico
            // modo per sapere se il "click ogni tanto" e' un anello perso.
            const uint64_t over = io.overruns();
            const uint64_t under = io.underruns();
            const uint64_t d_over = over - prev_over;
            const uint64_t d_under = under - prev_under;
            if (d_over) stats.ring_over.fetch_add(d_over, std::memory_order_relaxed);
            if (d_under) stats.ring_under.fetch_add(d_under, std::memory_order_relaxed);
            store_max(stats.worst_us, max_us);

            if (verbose) {
                std::printf("blocchi %" PRIu64 " (+%" PRIu64 ") | xrun %" PRIu64
                            " (+%" PRIu64 ") | drop %" PRIu64 " | %" PRIu64
                            " buchi | max blocco %.2f ms\n",
                            blocks, blocks - prev_blocks, xruns, new_xruns,
                            d_over, d_under,
                            static_cast<double>(max_us) / 1000.0);
                std::fflush(stdout);
            } else {
                // Il primo intervallo contiene gli xrun e i buchi di priming:
                // non sono un problema e non meritano un avviso.
                const bool real_xruns = new_xruns > 0 && !first;
                const bool drops = d_over > 0 && !first;
                const bool gaps = d_under > 0 && !first;
                const bool tight = max_us > warn_us;
                if (real_xruns || drops || gaps || tight) {
                    std::fprintf(stderr,
                                 "attenzione: +%" PRIu64 " xrun | +%" PRIu64
                                 " drop cattura | +%" PRIu64 " buchi uscita"
                                 " | max blocco %.2f ms (%.0f%% del periodo)\n",
                                 new_xruns, d_over, d_under,
                                 static_cast<double>(max_us) / 1000.0,
                                 100.0 * static_cast<double>(max_us) / period_us);
                    std::fflush(stderr);
                }
            }
            first = false;
            prev_blocks = blocks;
            prev_xruns = xruns;
            prev_over = over;
            prev_under = under;
        }
    });

    // Tastiera: toggle degli slot mentre suona, senza toccare i file.
    // stdin e' in modalita' raw, quindi i tasti arrivano senza Invio.
    // Il mutex serializza tastiera e MIDI: scrivono entrambi lo stesso stato.
    std::mutex ctrl_mtx;
    // Stato dei LED: 4 mod (note 4,5,6,7), 3 drive (0,1,2), 1 boost (3).
    // Le note vengono da midi.json e sono INDIPENDENTI dai CC/PC in ingresso.
    // Si tiene l'ultimo valore mandato anche quando il G-Board non c'e', cosi'
    // /api/state lo mostra e i test runtime possono verificarlo.
    struct GboardLed {
        int note = -1;
        bool on = false;
    };
    std::array<GboardLed, 8> gboard_led_state{};
    // LED degli altri slot, uno per azione. Stanno in un array separato per due
    // motivi: gli 8 tasti fisici sono indicizzati per pulsante (0-7) e
    // condividerli con gli indici delle azioni faceva accendere la nota
    // sbagliata; e con piu' di 8 azioni l'indice dell'azione (fino a
    // kMidiActionCount-1) uscirebbe da un array di 8. Questo array non finisce
    // in /api/state: la UI mostra i LED della pedaliera, che restano 8.
    std::array<GboardLed, namzero::kMidiActionCount> extra_led_state{};
    // Ultimo stato MANDATO per nota 0..7 (il tasto fisico). E' separato dai due
    // array sopra, che dicono cosa vorrebbe ciascuna sorgente.
    std::array<GboardLed, 8> gboard_note_state{};
    std::mutex led_mtx;  // serializza apply_leds (chiamato da piu' thread)
    // Il cambio preset ri-esegue il processo (switch_slot -> execv): la nuova
    // immagine parte con gboard_led_state tutto a "spento", quindi la
    // deduplica qui sotto non manderebbe MAI il note-off ai LED rimasti accesi
    // dal preset precedente. Risultato: si accendevano i LED del nuovo preset
    // e restavano accesi quelli del vecchio.
    // Al primo giro si forza quindi lo scarico completo: note-off su tutte le
    // note possibili (0-7, i tasti della G-Board), poi lo stato reale.
    bool led_primed = false;
    auto apply_leds = [&]() {
        std::lock_guard<std::mutex> lk(led_mtx);
        // La G-Board ha 8 tasti e 8 LED (note 0..7, 0-based): il LED di un
        // tasto e' quello del *tipo* attivo, non dello slot intero. Con 4 tasti
        // mod si accende quello del tremolo o dell'univibe o..., e cosi' per i
        // 3 drive; il boost ha il suo. E' il comportamento descritto in
        // docs/g-board.md e quello che la pedaliera si aspetta.
        //
        // In piu': un'azione comandata da un trigger con una nota LED (o da un
        // PC dentro 0..7) puo' accendere il LED del suo tasto. Serve per slot
        // che la pedaliera non prevede, come il delay sul PC 11: li' la nota va
        // scritta a mano, perche' 11 non e' un LED.
        //
        // Le note fuori da 0..7 non si mandano: la pedaliera non ha quel LED e
        // il messaggio non accende niente (era il difetto: si spediva 20, 10,
        // 23 e restava tutto buio).
        // Lo stato "ultimo mandato" si tiene PER NOTA (tasto fisico), non per
        // posto nella tabella: due sorgenti possono puntare la stessa nota
        // (un tipo di mod mappato su una nota gia' usata da uno slot, oppure una
        // nota non mappata che ricade sul default). Con lo stato per posto,
        // l'ultima scritta poteva spegnere un LED che un'altra stava
        // accendendo; lo stato voluto e' l'OR di tutte le sorgenti.
        auto note_on = [&](std::size_t idx, int note, bool on) {
            if (idx >= gboard_led_state.size()) return;
            GboardLed& st = gboard_led_state[idx];
            st.note = note;
            // Le note fuori da 0..7 restano registrate (la UI le mostra) ma non
            // accendono niente: la pedaliera non ha quel LED.
            st.on = on && note >= 0 && note <= namzero::kGboardLedMax;
        };
        auto extra_on = [&](std::size_t idx, int note, bool on) {
            if (idx >= extra_led_state.size()) return;
            GboardLed& st = extra_led_state[idx];
            st.note = note;
            st.on = on && note >= 0 && note <= namzero::kGboardLedMax;
        };

        static const int mod_led_type[4] = {0, 1, 2, 3};  // tremolo/univibe/flanger/phaser
        const int mt = namzero::mod_type_index(cfg.mod_type);
        // La nota viene dalla mappatura (triggers.mod.*.led) e solo in
        // mancanza di quella da gboard.mod_led: prima era sempre l'indice del
        // tipo, quindi il phaser accendeva il quarto LED anche se mappato
        // altrove.
        for (int i = 0; i < 4; ++i) {
            note_on(static_cast<std::size_t>(i),
                    namzero::select_led_note(midi_cfg, static_cast<std::size_t>(i)),
                    cfg.mod_on && mt == mod_led_type[i]);
        }
        const int dt = namzero::drive_type_index(cfg.drive_type);
        for (int i = 0; i < 3; ++i) {
            note_on(static_cast<std::size_t>(4 + i),
                    namzero::select_led_note(
                        midi_cfg, namzero::kModTypeCount + static_cast<std::size_t>(i)),
                    cfg.drive_on && dt == i);
        }
        note_on(7,
                namzero::select_led_note(midi_cfg, namzero::kSelectTriggerCount - 1),
                g_boost_on);

        // LED extra: uno per le azioni che ne hanno uno assegnato e che non
        // sono gia' coperte dai tasti mod/drive/boost qui sopra. Lo stato e'
        // indicizzato per azione in un array suo (vedi extra_led_state).
        for (std::size_t i = 0; i < namzero::kMidiActionCount; ++i) {
            const auto act = static_cast<namzero::MidiAction>(i);
            if (act == namzero::MidiAction::kMod || act == namzero::MidiAction::kDrive) continue;
            const int note = namzero::led_note_for(midi_cfg, act);
            if (note < 0) continue;
            extra_on(i, note, *slot_flag[i]);
        }

        // Stato voluto per nota: OR di tutte le sorgenti. Si manda solo quello
        // che e' cambiato rispetto all'ultimo invio (al primo giro si manda
        // tutto, acceso e spento, per spegnere quello che un processo
        // precedente aveva lasciato acceso).
        std::array<bool, 8> voluto{};
        auto raccogli = [&](const GboardLed& st) {
            if (st.on && st.note >= 0 && st.note <= namzero::kGboardLedMax) {
                voluto[static_cast<std::size_t>(st.note)] = true;
            }
        };
        for (const auto& st : gboard_led_state) raccogli(st);
        for (const auto& st : extra_led_state) raccogli(st);

        std::vector<std::pair<uint8_t, uint8_t>> pending;  // note, velocity
        for (std::size_t n = 0; n < gboard_note_state.size(); ++n) {
            const bool on = voluto[n];
            if (!led_primed || on != gboard_note_state[n].on) {
                pending.emplace_back(static_cast<uint8_t>(n), on ? 127 : 0);
            }
            gboard_note_state[n].note = static_cast<int>(n);
            gboard_note_state[n].on = on;
        }

        led_primed = true;
        if (led_out.is_open()) {
            for (const auto& p : pending) {
                std::printf("  led: nota %u %s\n", static_cast<unsigned>(p.first),
                            p.second ? "on" : "off");
                std::fflush(stdout);
                led_out.send_note(0, p.first, p.second);
                // Piccolo spazio tra un messaggio e l'altro: mai raffiche.
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    };
    apply_leds();

    // Le selezioni di tipo e il boost si comandano da un CC (mappa storica) o
    // da un trigger esplicito, che puo' essere anche un Program Change. Sono
    // azioni diverse dagli slot: scelgono *quale* variante usare, e ripremere
    // lo stesso tasto la spegne. Il codice sta qui in un posto solo perche' le
    // due strade (CC e trigger) facciano esattamente la stessa cosa.
    // Applica al DSP il set del tipo attivo. Un solo posto per lo switch di
    // tipo, il tasto "defaults" e la UI: cosi' le tre strade non possono
    // divergere. Il tipo va impostato prima, perche' e' lui a scegliere il set.
    auto push_mod_params = [&]() {
        if (mod_ptr == nullptr) return;
        const namzero::ModParams& p = cfg.mod_cur();
        mod_ptr->set_rate_hz(static_cast<float>(p.rate_hz));
        mod_ptr->set_depth(static_cast<float>(p.depth));
        mod_ptr->set_fx_mix(static_cast<float>(p.fx_mix));
        mod_ptr->set_feedback(static_cast<float>(p.feedback));
        mod_ptr->set_level_db(static_cast<float>(p.level_db));
    };
    auto push_drive_params = [&]() {
        if (drive_ptr == nullptr) return;
        const namzero::DriveParams& p = cfg.drive_cur();
        drive_ptr->set_drive(static_cast<float>(p.amount));
        drive_ptr->set_tone(static_cast<float>(p.tone));
        drive_ptr->set_level_db(static_cast<float>(p.level_db));
        drive_ptr->set_blend(static_cast<float>(p.blend));
        drive_ptr->set_mid_db(static_cast<float>(p.mid_db));
        drive_ptr->set_low_db(static_cast<float>(p.low_db));
    };
    auto push_delay_params = [&]() {
        if (delay_slot == nullptr) return;
        const namzero::DelayParams& p = cfg.delay_cur();
        delay_slot->set_time_ms(static_cast<float>(p.time_ms));
        delay_slot->set_feedback(static_cast<float>(p.feedback));
        delay_slot->set_mix(static_cast<float>(p.mix));
        delay_slot->set_tone(static_cast<float>(p.tone));
    };

    auto do_mod_select = [&](int idx, const std::string& src) {
        std::lock_guard<std::mutex> lk(ctrl_mtx);
        const bool same = (cfg.mod_type == namzero::kModTypeNames[idx] && cfg.mod_on);
        cfg.mod_type = namzero::kModTypeNames[idx];
        mod_ptr->set_type(mod_type_enum(idx));
        // Il tipo nuovo porta i suoi parametri: quelli del precedente restano
        // nel loro set e tornano quando ci si torna sopra.
        push_mod_params();
        cfg.mod_on = !same;
        if (i_mod != kNoSlot) chain.set_enabled(i_mod, cfg.mod_on);
        apply_leds();
        std::printf("  mod: %s %s (%s)\n", cfg.mod_type.c_str(),
                    cfg.mod_on ? "on" : "off", src.c_str());
        std::fflush(stdout);
    };
    auto do_drive_select = [&](int idx, const std::string& src) {
        std::lock_guard<std::mutex> lk(ctrl_mtx);
        const bool same = (cfg.drive_type == namzero::kDriveTypeNames[idx] && cfg.drive_on);
        cfg.drive_type = namzero::kDriveTypeNames[idx];
        drive_ptr->set_type(drive_type_enum(idx));
        push_drive_params();
        cfg.drive_on = !same;
        if (i_drive != kNoSlot) chain.set_enabled(i_drive, cfg.drive_on);
        apply_leds();
        std::printf("  drive: %s %s (%s)\n", cfg.drive_type.c_str(),
                    cfg.drive_on ? "on" : "off", src.c_str());
        std::fflush(stdout);
    };
    auto do_delay_select = [&](int idx, const std::string& src) {
        std::lock_guard<std::mutex> lk(ctrl_mtx);
        const char* mode = namzero::kDelayModeNames[idx];
        const bool same = (cfg.delay_mode == mode && cfg.delay_on);
        cfg.delay_mode = mode;
        if (delay_slot != nullptr) delay_slot->set_mode(delay_mode_enum(idx));
        push_delay_params();
        cfg.delay_on = !same;
        if (i_delay != kNoSlot) chain.set_enabled(i_delay, cfg.delay_on);
        // Anche qui: il LED segue lo slot, e prima questa strada non lo toccava.
        apply_leds();
        std::printf("  delay: %s %s (%s)\n", mode,
                    cfg.delay_on ? "on" : "off", src.c_str());
        std::fflush(stdout);
    };
    auto do_boost = [&](const std::string& src) {
        std::lock_guard<std::mutex> lk(ctrl_mtx);
        g_boost_on = !g_boost_on;
        update_master();
        apply_leds();
        std::printf("  boost: %s (%s)\n", g_boost_on ? "on" : "off", src.c_str());
        std::fflush(stdout);
    };
    // Un solo ingresso per "un messaggio ha scelto questa variante", usato sia
    // dal percorso CC sia dai trigger.
    auto do_select = [&](int ssel, const std::string& src) {
        if (ssel < 0) return false;
        if (static_cast<std::size_t>(ssel) < namzero::kModTypeCount) {
            do_mod_select(ssel, src);
        } else if (static_cast<std::size_t>(ssel) <
                   namzero::kModTypeCount + namzero::kDriveTypeCount) {
            do_drive_select(ssel - static_cast<int>(namzero::kModTypeCount), src);
        } else if (static_cast<std::size_t>(ssel) <
                   namzero::kModTypeCount + namzero::kDriveTypeCount +
                       namzero::kDelayModeCount) {
            do_delay_select(ssel - static_cast<int>(namzero::kModTypeCount +
                                                    namzero::kDriveTypeCount), src);
        } else {
            do_boost(src);
        }
        return true;
    };

    // Snapshot dello stato live per la UI: si manda intero a ogni cambiamento.
    auto build_state = [&]() {
        nlohmann::json s;
        s["slot"] = current_slot.load();
        s["preset"] = preset_path;
        s["boost"] = g_boost_on;
        s["boost_db"] = midi_cfg.boost_db;
        // G-Board vista dalla UI/test: ingressi configurati e note dei LED.
        // "leds" e' l'ultimo stato mandato (note reali, non numeri di CC).
        {
            nlohmann::json& gb = s["gboard"];
            gb["mod_cc"] = midi_cfg.gboard_mod_cc;
            gb["drive_cc"] = midi_cfg.gboard_drive_cc;
            gb["boost_cc"] = midi_cfg.gboard_boost_cc;
            gb["preset_pc"] = midi_cfg.gboard_preset_pc;
            gb["pc_effects"] = midi_cfg.gboard_pc_effects;
            gb["pc_effects_channel"] = midi_cfg.gboard_pc_effects_channel;
            gb["pc_preset_channel"] = midi_cfg.gboard_pc_preset_channel;
            gb["mod_led"] = midi_cfg.gboard_mod_led;
            gb["drive_led"] = midi_cfg.gboard_drive_led;
            gb["boost_led"] = midi_cfg.gboard_boost_led;
            gb["leds"] = nlohmann::json::array();
            for (const auto& l : gboard_led_state) {
                gb["leds"].push_back({{"note", l.note}, {"on", l.on}});
            }
        }
        s["autoengage"] = {{"threshold", midi_cfg.wah_threshold},
                           {"release_threshold", midi_cfg.wah_release_threshold},
                           {"engage_ms", midi_cfg.wah_engage_ms},
                           {"release_ms", midi_cfg.wah_release_ms}};
        // Opzione globale del motore: la UI la mostra come interruttore.
        // "slim" e' quello effettivo, cosi' si vede cosa sta girando davvero.
        s["nam"] = {{"full", cfg.nam_full},
                    {"slim", cfg.nam_full ? 1.0 : cfg.amp_slim}};
        s["eq"]["on"] = cfg.eq_on;
        s["eq"]["gains"] = cfg.eq_gains;
        // volume = gain globale in dB (volume_db), master_gain = lineare
        // risultante (base * volume * boost): serve ai test e alla diagnostica.
        s["eq"]["volume"] = volume_db.load(std::memory_order_relaxed);
        s["master_gain"] = master_gain.load(std::memory_order_relaxed);
        // Misuratore di uscita, in dBFS. "level" e' l'RMS dell'ultimo blocco,
        // "peak" il massimo recente con decadimento lento: uniformare i preset
        // significa guardare il peak a parita' di pennata.
        {
            s["meter"] = {
                {"level_db", meter_level_db.load(std::memory_order_relaxed)},
                {"peak_db", meter_peak_db.load(std::memory_order_relaxed)},
            };
        }
        // Interfaccia audio: configurata vs realmente aperta. "fallback" e'
        // vero quando il device configurato non si e' aperto e si sta usando
        // "default"/"hw:XTONE"; "open" falso = motore in modalita' offline.
        s["audio"] = {
            {"config_device", cfg.device},
            {"device", audio_online ? io.device() : std::string{}},
            {"open", audio_online},
            {"fallback", audio_online && io.device() != cfg.device},
            {"rate", io.rate()},
            {"buffer", io.period_frames()},
            {"periods", io.periods()},
            {"input", cfg.input_channel},
            {"output", cfg.output_channel},
            {"outputs", nlohmann::json::array({
                {{"index", 0}, {"label", "Stereo L/R"}},
                {{"index", 1}, {"label", "Canale 1"}},
                {{"index", 2}, {"label", "Canale 2"}},
            })},
            {"error", audio_online ? std::string{} : audio_error},
            {"boot_id", audio_boot_id},
            // Glitch veri, letti dai contatori del backend. "overruns" =
            // blocchi di cattura persi perche' l'anello era pieno (il motore
            // era in ritardo), "underruns" = blocchi in cui l'uscita e' stata
            // riempita di silenzio perche' l'anello era vuoto. Su ALSA
            // restano zero: li' lo stesso evento arriva come -EPIPE e finisce
            // in "xruns", che e' il vecchio contatore di Stats.
            {"overruns", audio_online ? io.overruns() : 0ul},
            {"underruns", audio_online ? io.underruns() : 0ul},
            {"xruns", stats.xruns.load(std::memory_order_relaxed)},
            {"worst_block_ms",
             static_cast<double>(stats.worst_us.load(std::memory_order_relaxed)) / 1000.0},
        };
        if (looper_ptr != nullptr) {
            s["looper"]["state"] = namzero::LooperSlot::state_name(looper_ptr->state());
            s["looper"]["pos"] = looper_ptr->position_seconds();
            s["looper"]["len"] = looper_ptr->length_seconds();
            s["looper"]["max"] = looper_ptr->max_seconds();
            s["looper"]["armed"] = looper_ptr->armed();
            s["looper"]["autostart"] = looper_ptr->autostart();
            // threshold_db e' il nome usato da comando/UI; nel blocco
            // presets.json la chiave e' looper.autostart_threshold_db.
            s["looper"]["threshold_db"] = looper_ptr->autostart_threshold_db();
            s["looper"]["autostart_threshold_db"] =
                looper_ptr->autostart_threshold_db();
        }
        auto& sl = s["slots"];
        sl["gate"]["on"] = cfg.gate_on;
        sl["gate"]["threshold"] = cfg.gate_threshold_db;
        sl["gate"]["attack"] = cfg.gate_attack_ms;
        sl["gate"]["release"] = cfg.gate_release_ms;
        sl["comp"]["on"] = cfg.comp_on;
        sl["comp"]["threshold"] = cfg.comp_threshold_db;
        sl["comp"]["ratio"] = cfg.comp_ratio;
        sl["comp"]["makeup"] = cfg.comp_makeup_db;
        sl["comp"]["attack"] = cfg.comp_attack_ms;
        sl["comp"]["release"] = cfg.comp_release_ms;
        sl["drive"]["on"] = cfg.drive_on;
        sl["drive"]["type"] = cfg.drive_type;
        sl["drive"]["amount"] = cfg.drive_cur().amount;
        sl["drive"]["tone"] = cfg.drive_cur().tone;
        sl["drive"]["blend"] = cfg.drive_cur().blend;
        sl["drive"]["level"] = cfg.drive_cur().level_db;
        sl["drive"]["mid"] = cfg.drive_cur().mid_db;
        sl["drive"]["low"] = cfg.drive_cur().low_db;
        sl["mod"]["on"] = cfg.mod_on;
        sl["mod"]["type"] = cfg.mod_type;
        sl["mod"]["rate"] = cfg.mod_cur().rate_hz;
        sl["mod"]["depth"] = cfg.mod_cur().depth;
        sl["mod"]["feedback"] = cfg.mod_cur().feedback;
        sl["mod"]["fx_mix"] = cfg.mod_cur().fx_mix;
        sl["mod"]["level"] = cfg.mod_cur().level_db;
        sl["mod"]["position"] = cfg.mod_position;
        sl["filter"]["on"] = cfg.filter_on;
        sl["filter"]["rate"] = cfg.filter_rate_hz;
        sl["filter"]["depth"] = cfg.filter_depth;
        sl["filter"]["q"] = cfg.filter_q;
        sl["filter"]["mix"] = cfg.filter_mix;
        sl["filter"]["low_hz"] = cfg.filter_low_hz;
        sl["filter"]["high_hz"] = cfg.filter_high_hz;
        sl["filter"]["position"] = cfg.filter_position;
        sl["amp"]["on"] = cfg.amp_on;
        sl["amp"]["file"] = cfg.amp_file;
        sl["amp"]["trim"] = cfg.amp_trim_db;
        sl["amp"]["input_db"] = cfg.amp_input_db;
        // Informazione dal file .nam, non dedotta dal nome: con un "amp_cab"
        // la cassa e' gia' nel modello, quindi accendere anche un'IR la
        // applicherebbe due volte. La UI lo mostra e puo' avvisare.
        if (amp_ptr != nullptr) {
            sl["amp"]["gear_type"] = amp_ptr->gear_type();
            const std::string& gt = amp_ptr->gear_type();
            sl["amp"]["has_cab"] = (gt == "amp_cab" || gt == "amp-cab" ||
                                    gt == "full-rig" || gt == "full_rig" ||
                                    gt == "cab");
        }
        sl["ir"]["on"] = cfg.ir_on;
        sl["ir"]["file"] = cfg.ir_file;
        sl["ir"]["output_db"] = cfg.ir_output_db;
        // I tap effettivi (dopo il troncamento al file), non quelli richiesti:
        // una IR piu' corta di 8192 tap non ne ha cosi' tanti, e la manopola
        // deve mostrare quello che il motore sta usando davvero.
        sl["ir"]["taps"] = ir_ptr != nullptr ? ir_ptr->taps() : cfg.ir_taps;
        sl["delay"]["on"] = cfg.delay_on;
        sl["delay"]["mode"] = cfg.delay_mode;
        sl["delay"]["time"] = cfg.delay_cur().time_ms;
        sl["delay"]["feedback"] = cfg.delay_cur().feedback;
        sl["delay"]["mix"] = cfg.delay_cur().mix;
        sl["delay"]["tone"] = cfg.delay_cur().tone;
        sl["reverb"]["on"] = cfg.reverb_on;
        sl["reverb"]["mix"] = cfg.reverb_mix;
        sl["reverb"]["size"] = cfg.reverb_size;
        sl["reverb"]["damp"] = cfg.reverb_damp;
        // Accordatore: lo snapshot contiene il riferimento impostato e quello
        // effettivo (base * 2^(transpose/12)). Se e' spento o non c'e' una nota
        // stabile, note/freq/cents restano neutri: la UI mostra "—".
        {
            const bool on = tuner_on.load(std::memory_order_relaxed);
            const bool muted = tuner_muted.load(std::memory_order_relaxed);
            const double ref = tuner_reference_hz.load(std::memory_order_relaxed);
            const int tr = tuner_transpose.load(std::memory_order_relaxed);
            nlohmann::json& t = s["tuner"];
            t["on"] = on;
            t["muted"] = muted;
            t["reference_hz"] = ref;
            t["transpose"] = tr;
            t["effective_reference_hz"] = namzero::tuner_effective_reference(ref, tr);
            namzero::TunerPitch p;
            {
                std::lock_guard<std::mutex> lk(tuner_mtx);
                p = tuner_reading;
            }
            const auto note = namzero::tuner_note_from_freq(p.freq, ref, tr);
            if (on && p.voiced && note.valid) {
                t["note"] = note.name + std::to_string(note.octave);
                // 0.1 Hz / 0.1 cent: abbastanza fine per l'ago, abbastanza
                // grossolano da non far ballare lo snapshot a ogni campione.
                t["cents"] = std::round(note.cents * 10.0) / 10.0;
                t["freq"] = std::round(p.freq * 10.0) / 10.0;
                t["confidence"] = std::round(p.confidence * 100.0) / 100.0;
            } else {
                t["note"] = "";
                t["cents"] = 0.0;
                t["freq"] = 0.0;
                t["confidence"] = 0.0;
            }
        }
        // Ultimo evento MIDI ricevuto (CC o Program Change): la UI lo usa per
        // il MIDI learn. Il campo e' assente finche' non arriva nulla, cosi'
        // "nessun evento" si distingue da "evento con numero 0". kind dice che
        // tipo di messaggio e' arrivato, num e' il suo numero; il campo
        // storico cc c'e' solo per i CC (vale num), come prima.
        {
            const uint64_t seq = g_midi_seq.load(std::memory_order_relaxed);
            if (seq > 0) {
                const int kind = g_midi_kind.load(std::memory_order_relaxed);
                const int num = g_midi_num.load(std::memory_order_relaxed);
                nlohmann::json last = {
                    {"seq", seq},
                    {"kind", kind == 1 ? "pc" : "cc"},
                    {"num", num},
                    {"value", g_midi_value.load(std::memory_order_relaxed)},
                    {"channel", g_midi_channel.load(std::memory_order_relaxed)},
                };
                // Campo storico della UI: c'e' solo per i CC, dove vale num.
                // Per un PC non esiste un CC a cui corrisponda: meglio
                // ometterlo che far leggere un numero finto.
                if (kind == 0) last["cc"] = num;
                s["midi_last"] = last;
            }
        }
        // Diagnostica MIDI: quanti eventi sono arrivati e l'ultimo che non ha
        // comandato niente. E' la risposta a "il pedale non fa nulla": o non
        // manda niente, o manda un numero diverso da quello configurato.
        s["midi_diag"] = {
            {"events", g_midi_events.load(std::memory_order_relaxed)},
            {"unmatched", g_midi_unmatched.load(std::memory_order_relaxed)},
            {"last_unmatched", g_midi_unmatched_num.load(std::memory_order_relaxed)},
            {"last_unmatched_channel", g_midi_unmatched_channel.load(std::memory_order_relaxed)},
            {"last_unmatched_kind",
             g_midi_unmatched_kind.load(std::memory_order_relaxed) == 1 ? "pc" : "cc"},
        };
        return s.dump();
    };

    // Un parametro o un comando che il motore non conosce veniva ignorato in
    // silenzio: la UI cambiava una manopola e non succedeva niente, senza un
    // indizio. Ora si scrive sul log. Con deduplica: la UI puo' mandare lo
    // stesso parametro molte volte (trascinamento della manopola), e senza
    // filtro si riempirebbe il journal di righe identiche.
    // Ogni messaggio distinto si stampa una volta sola: la UI puo' ripetere lo
    // stesso parametro molte volte (trascinamento della manopola) e senza
    // filtro il journal si riempirebbe. Non un solo "ultimo messaggio": con
    // due errori alternati si stamperebbe a ogni alternanza.
    std::mutex unknown_mtx;
    std::set<std::string> seen_unknown;

    auto log_unknown = [&](const std::string& msg) {
        std::lock_guard<std::mutex> lk(unknown_mtx);
        if (!seen_unknown.insert(msg).second) return;
        std::fprintf(stderr, "%s\n", msg.c_str());
        std::fflush(stderr);
    };
    auto unknown_param = [&](const std::string& slot, const std::string& key) {
        log_unknown("param sconosciuto: slot=\"" + slot + "\" key=\"" + key +
                    "\"");
    };

    auto handle_ctl = [&](const std::string& line) {
        nlohmann::json j;
        try {
            j = nlohmann::json::parse(line);
        } catch (...) {
            return;
        }
        const std::string cmd = j.value("cmd", "");
        if (cmd == "state") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            // Lo stato va a tutti: chi si e' appena collegato (o ha aperto la
            // connessione insieme a un cambio preset) non deve aspettare.
            ctl.broadcast(build_state());
        } else if (cmd == "ping") {
            // Keepalive della connessione SSE: nessuna azione, serve solo a
            // far vedere al motore che il client e' ancora vivo (idle 10 s).
        } else if (cmd == "tuner") {
            // Tre forme indipendenti, combinabili in un solo messaggio:
            // {"on":bool}, {"mute":bool}, {"reference_hz":float} (415..450),
            // {"transpose":int} (-6..+6). Nessun re-exec: l'analisi legge gli
            // atomici al giro successivo e lo snapshot cambia da solo.
            if (j.contains("on")) tuner_on.store(j.value("on", false));
            if (j.contains("mute")) tuner_muted.store(j.value("mute", false));
            if (j.contains("reference_hz")) {
                const double v = std::clamp(j.value("reference_hz", tuner_ref),
                                            namzero::kTunerRefMin,
                                            namzero::kTunerRefMax);
                tuner_reference_hz.store(v, std::memory_order_relaxed);
            }
            if (j.contains("transpose")) {
                const int v = std::clamp(
                    static_cast<int>(std::lround(j.value("transpose", 0.0))),
                    namzero::kTunerTransposeMin, namzero::kTunerTransposeMax);
                tuner_transpose.store(v, std::memory_order_relaxed);
            }
        } else if (cmd == "slot") {
            // Il limite era 10 (array fisso). Ora vale il numero di slot del
            // file: oltre quello si ignora, perche' non c'e' niente da
            // caricare e il motore ri-eseguirebbe per poi non trovare il file.
            const int n = j.value("n", -1);
            if (n >= 0 && n < slot_count()) {
                switch_slot.store(n);
                current_slot.store(n);
            }
        } else if (cmd == "reload") {
            switch_slot.store(current_slot.load());
        } else if (cmd == "save_options") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            try {
                std::ifstream gin("config/presets.json");
                if (!gin) throw std::runtime_error("presets.json non leggibile");
                nlohmann::json gj;
                gin >> gj;
                gj["gate"]["threshold_db"] = cfg.gate_threshold_db;
                gj["gate"]["attack_ms"] = cfg.gate_attack_ms;
                gj["gate"]["release_ms"] = cfg.gate_release_ms;
                gj["autoengage"]["threshold"] = g_midi->wah_threshold;
                gj["autoengage"]["release_threshold"] = g_midi->wah_release_threshold;
                gj["autoengage"]["engage_ms"] = g_midi->wah_engage_ms;
                gj["autoengage"]["release_ms"] = g_midi->wah_release_ms;
                gj["nam"]["full"] = cfg.nam_full;
                gj["boost"]["on"] = g_boost_on;
                gj["boost"]["db"] = g_midi->boost_db;
                gj["eq"]["on"] = cfg.eq_on;
                gj["eq"]["gains"] = cfg.eq_gains;
                gj["eq"]["volume_db"] = cfg.eq_volume_db;
                // Looper: autostart, soglia e durata massima sono opzioni
                // generali, riscritte come le altre (il valore live vince).
                gj["looper"]["autostart"] = cfg.looper_autostart;
                gj["looper"]["autostart_threshold_db"] =
                    cfg.looper_autostart_threshold_db;
                gj["looper"]["max_seconds"] = cfg.looper_max_seconds;
                // Blocco tuner: solo riferimento e transpose (on/mute non si
                // persistono, vedi il commento all'avvio).
                nlohmann::json tuner_json;
                tuner_json["reference_hz"] =
                    tuner_reference_hz.load(std::memory_order_relaxed);
                tuner_json["transpose"] =
                    tuner_transpose.load(std::memory_order_relaxed);
                gj["tuner"] = tuner_json;
                // Interfaccia audio: la config live (non il fallback usato).
                gj["audio"] = audio_json(cfg);
                std::ofstream gout("config/presets.json");
                if (!gout) throw std::runtime_error("presets.json non scrivibile");
                gout << gj.dump(2) << '\n';
                if (!gout) throw std::runtime_error("scrittura fallita");
                std::printf("  opzioni generali salvate\n");
            } catch (const std::exception& e) {
                std::printf("  opzioni: %s\n", e.what());
            }
            std::fflush(stdout);
        } else if (cmd == "save") {
            std::string e;
            if (save_preset(preset_path, cfg, e, amp_gear)) {
                std::printf("  preset salvato: %s\n", preset_path.c_str());
            } else {
                std::printf("  save: %s\n", e.c_str());
            }
            std::fflush(stdout);
        } else if (cmd == "rename") {
            std::string name = j.value("name", "");
            std::string clean;
            for (char ch : name) {
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
                    clean += ch;
                } else if (ch == ' ') {
                    clean += '_';
                }
            }
            if (clean.empty() || preset_path.empty()) {
                std::printf("  rename: nome non valido\n");
                std::fflush(stdout);
                return;
            }
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const std::string old_path = preset_path;
            const std::string old_name = old_path.substr(old_path.find_last_of('/') + 1);
            const std::string new_path = "config/presets/" + clean + ".json";
            std::ifstream exists(new_path);
            if (exists.good()) {
                std::printf("  rename: %s esiste gia'\n", new_path.c_str());
                std::fflush(stdout);
                return;
            }
            if (std::rename(old_path.c_str(), new_path.c_str()) != 0) {
                std::printf("  rename: errore nel rinominare il file\n");
                std::fflush(stdout);
                return;
            }
            preset_path = new_path;
            try {
                std::ifstream gin("config/presets.json");
                nlohmann::json pj;
                gin >> pj;
                for (auto& slot : pj["slots"]) {
                    if (slot.is_string()) {
                        const std::string v = slot.get<std::string>();
                        if (v.size() >= old_name.size() &&
                            v.compare(v.size() - old_name.size(), old_name.size(), old_name) == 0) {
                            slot = "presets/" + clean + ".json";
                        }
                    }
                }
                std::ofstream gout("config/presets.json");
                gout << pj.dump(2) << '\n';
            } catch (...) {
                std::printf("  rename: presets.json non aggiornato\n");
            }
            std::printf("  rename: %s -> %s\n", old_path.c_str(), new_path.c_str());
            std::fflush(stdout);
        } else if (cmd == "file") {
            const std::string fslot = j.value("slot", "");
            std::string file = j.value("file", "");
            if (file.empty()) return;
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            std::string e;
            if (fslot == "amp") {
                if (file.find('/') == std::string::npos) file = "models/" + file;
                namzero::NamSlot probe;  // valida PRIMA di salvare
                // Con "Run A2 Full" la validazione deve usare la stessa
                // taglia che usera' il motore, non lo slim del preset.
                if (!probe.load(file, cfg.nam_full ? 1.0 : cfg.amp_slim, e)) {
                    std::printf("  file amp: %s\n", e.c_str());
                    std::fflush(stdout);
                    return;
                }
                cfg.amp_file = file;
            } else if (fslot == "ir") {
                if (file.find('/') == std::string::npos) file = "irs/" + file;
                namzero::IrSlot probe;
                if (!probe.load(file, cfg.ir_taps, e)) {
                    std::printf("  file ir: %s\n", e.c_str());
                    std::fflush(stdout);
                    return;
                }
                cfg.ir_file = file;
            } else {
                return;
            }
            save_preset(preset_path, cfg, e, amp_gear);  // persiste la scelta solo se valida
            switch_slot.store(current_slot.load());  // ricarica con il nuovo file
        } else if (cmd == "defaults") {
            const std::string slot = j.value("slot", "");
            Config d;  // default compilati
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "gate") {
                cfg.gate_on = d.gate_on;
                cfg.gate_threshold_db = d.gate_threshold_db;
                cfg.gate_attack_ms = d.gate_attack_ms;
                cfg.gate_release_ms = d.gate_release_ms;
                gate_ptr->set_threshold_db(static_cast<float>(cfg.gate_threshold_db));
                gate_ptr->set_attack_ms(static_cast<float>(cfg.gate_attack_ms));
                gate_ptr->set_release_ms(static_cast<float>(cfg.gate_release_ms));
                if (i_gate != kNoSlot) chain.set_enabled(i_gate, cfg.gate_on);
            } else if (slot == "comp") {
                cfg.comp_on = d.comp_on;
                cfg.comp_threshold_db = d.comp_threshold_db;
                cfg.comp_ratio = d.comp_ratio;
                cfg.comp_attack_ms = d.comp_attack_ms;
                cfg.comp_release_ms = d.comp_release_ms;
                cfg.comp_makeup_db = d.comp_makeup_db;
                comp_ptr->set_threshold_db(static_cast<float>(cfg.comp_threshold_db));
                comp_ptr->set_ratio(static_cast<float>(cfg.comp_ratio));
                comp_ptr->set_attack_ms(static_cast<float>(cfg.comp_attack_ms));
                comp_ptr->set_release_ms(static_cast<float>(cfg.comp_release_ms));
                comp_ptr->set_makeup_db(static_cast<float>(cfg.comp_makeup_db));
                if (i_comp != kNoSlot) chain.set_enabled(i_comp, cfg.comp_on);
            } else if (slot == "drive") {
                // Il ↺ resetta il tipo attivo, quello i cui parametri sono a
                // schermo. Gli altri set restano: non si vedono, e cambiarli di
                // nascosto sarebbe peggio che non resettarli. Tipo e on/off non
                // si toccano.
                const std::size_t i = cfg.drive_cur_index();
                cfg.drive_params[i] = namzero::kDriveParamsDefaults[i];
                push_drive_params();
                apply_leds();
            } else if (slot == "mod") {
                const std::size_t i = cfg.mod_cur_index();
                cfg.mod_params[i] = namzero::kModParamsDefaults[i];
                // mod_position non si ripristina: e' la posizione nella catena,
                // non un parametro dell'effetto (e cambiarla richiede un reload).
                push_mod_params();
                apply_leds();
            } else if (slot == "filter") {
                cfg.filter_rate_hz = d.filter_rate_hz;
                cfg.filter_depth = d.filter_depth;
                cfg.filter_q = d.filter_q;
                cfg.filter_mix = d.filter_mix;
                cfg.filter_low_hz = d.filter_low_hz;
                cfg.filter_high_hz = d.filter_high_hz;
                cfg.filter_position = d.filter_position;
                filter_ptr->set_type(namzero::ModSlot::Type::kWah);
                filter_ptr->set_rate_hz(static_cast<float>(cfg.filter_rate_hz));
                filter_ptr->set_depth(static_cast<float>(cfg.filter_depth));
                filter_ptr->set_wah_q(static_cast<float>(cfg.filter_q));
                filter_ptr->set_wah_mix(static_cast<float>(cfg.filter_mix));
                filter_ptr->set_wah_low_hz(static_cast<float>(cfg.filter_low_hz));
                filter_ptr->set_wah_high_hz(static_cast<float>(cfg.filter_high_hz));
                filter_ptr->set_position(static_cast<float>(cfg.filter_position));
                // filter_on resta com'e': lo comandano l'espressione e il MIDI,
                // non l'editor dei parametri.
            } else if (slot == "amp") {
                cfg.amp_on = d.amp_on;
                cfg.amp_trim_db = d.amp_trim_db;
                cfg.amp_input_db = d.amp_input_db;
                if (amp_ptr != nullptr) {
                    amp_ptr->set_output_db(cfg.amp_trim_db);
                    amp_ptr->set_input_db(cfg.amp_input_db);
                }
                if (i_amp != kNoSlot) chain.set_enabled(i_amp, cfg.amp_on);
            } else if (slot == "ir") {
                cfg.ir_on = d.ir_on;
                cfg.ir_output_db = d.ir_output_db;
                if (ir_ptr != nullptr) ir_ptr->set_output_db(cfg.ir_output_db);
                if (i_ir != kNoSlot) chain.set_enabled(i_ir, cfg.ir_on);
            } else if (slot == "delay") {
                const std::size_t i = cfg.delay_cur_index();
                cfg.delay_params[i] = namzero::kDelayParamsDefaults[i];
                push_delay_params();
            } else if (slot == "reverb") {
                cfg.reverb_on = d.reverb_on;
                cfg.reverb_mix = d.reverb_mix;
                cfg.reverb_size = d.reverb_size;
                cfg.reverb_damp = d.reverb_damp;
                reverb_ptr->set_wet(static_cast<float>(cfg.reverb_mix));
                reverb_ptr->set_room_size(static_cast<float>(cfg.reverb_size));
                reverb_ptr->set_damp(static_cast<float>(cfg.reverb_damp));
                if (i_reverb != kNoSlot) chain.set_enabled(i_reverb, cfg.reverb_on);
            } else if (slot == "boost") {
                namzero::MidiConfig dm;
                midi_cfg.boost_db = dm.boost_db;
                update_master();
            } else if (slot == "eq") {
                cfg.eq_on = d.eq_on;
                cfg.eq_gains = d.eq_gains;
                cfg.eq_volume_db = d.eq_volume_db;
                volume_db.store(static_cast<float>(cfg.eq_volume_db),
                                std::memory_order_relaxed);
                for (std::size_t i = 0; i < cfg.eq_gains.size(); ++i) {
                    eq_ptr->set_gain(static_cast<int>(i), static_cast<float>(cfg.eq_gains[i]));
                }
                chain.set_enabled(i_eq, cfg.eq_on);
                update_master();
            }
        } else if (cmd == "looper") {
            const std::string action = j.value("action", "");
            if (looper_ptr != nullptr) {
                if (action == "toggle") looper_ptr->command(namzero::LooperSlot::Command::kToggle);
                else if (action == "stop") looper_ptr->command(namzero::LooperSlot::Command::kStop);
                else if (action == "clear") looper_ptr->command(namzero::LooperSlot::Command::kClear);
                // Opzioni globali dell'autostart: si applicano subito allo slot
                // e restano in cfg per "Salva opzioni"/tasto s.
                if (j.contains("autostart")) {
                    if (!j["autostart"].is_boolean()) {
                        std::printf("  looper: autostart deve essere true/false\n");
                    } else {
                        const bool v = j["autostart"].get<bool>();
                        {
                            std::lock_guard<std::mutex> lk(ctrl_mtx);
                            cfg.looper_autostart = v;
                        }
                        looper_ptr->set_autostart(v);
                        std::printf("  looper: autostart %s\n", v ? "on" : "off");
                    }
                }
                // threshold_db e' il nome "live" della stessa soglia: la UI e i
                // test usano questo, il file presets.json usa
                // looper.autostart_threshold_db (accettato come alias). Se
                // arrivano entrambi vince threshold_db.
                const char* thr_key = nullptr;
                if (j.contains("threshold_db")) {
                    thr_key = "threshold_db";
                } else if (j.contains("autostart_threshold_db")) {
                    thr_key = "autostart_threshold_db";
                }
                if (thr_key != nullptr) {
                    if (!j[thr_key].is_number()) {
                        std::printf("  looper: %s deve essere un numero\n", thr_key);
                    } else {
                        const double raw = j[thr_key].get<double>();
                        double v = namzero::LooperSlot::kDefaultAutostartThresholdDb;
                        if (std::isfinite(raw)) {
                            v = std::clamp(raw,
                                           namzero::LooperSlot::kAutostartThresholdMinDb,
                                           namzero::LooperSlot::kAutostartThresholdMaxDb);
                        }
                        {
                            std::lock_guard<std::mutex> lk(ctrl_mtx);
                            cfg.looper_autostart_threshold_db = v;
                        }
                        looper_ptr->set_autostart_threshold_db(v);
                        std::printf("  looper: soglia autostart %.1f dBFS\n", v);
                    }
                }
                std::fflush(stdout);
            }
        } else if (cmd == "autoengage") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const std::string key = j.value("key", "");
            const double v = j.value("value", 0.0);
            if (key == "threshold") g_midi->wah_threshold = v;
            else if (key == "release_threshold") g_midi->wah_release_threshold = v;
            else if (key == "engage_ms") g_midi->wah_engage_ms = static_cast<int>(v);
            else if (key == "release_ms") g_midi->wah_release_ms = static_cast<int>(v);
            ae_rev.fetch_add(1, std::memory_order_relaxed);
        } else if (cmd == "boost") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            g_boost_on = j.value("on", g_boost_on);
            update_master();
            apply_leds();
        } else if (cmd == "eq") {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            // Tre forme: {"cmd":"eq","on":bool}, {"cmd":"eq","band":0..4,
            // "gain":db} e {"cmd":"eq","volume":db}. Nessuna fa re-exec: lo
            // slot e' sempre in catena e i guadagni sono atomici.
            if (j.contains("on")) {
                cfg.eq_on = j.value("on", cfg.eq_on);
                chain.set_enabled(i_eq, cfg.eq_on);
            }
            if (j.contains("band")) {
                const int band = j.value("band", -1);
                if (band >= 0 && band < namzero::EqSlot::kBandCount) {
                    const double gain = std::clamp(
                        j.value("gain", cfg.eq_gains[static_cast<std::size_t>(band)]),
                        static_cast<double>(namzero::EqSlot::kMinDb),
                        static_cast<double>(namzero::EqSlot::kMaxDb));
                    cfg.eq_gains[static_cast<std::size_t>(band)] = gain;
                    eq_ptr->set_gain(band, static_cast<float>(gain));
                }
            }
            // Terza forma: {"cmd":"eq","volume":dB}. Volume globale: clamp
            // -24..+24 e gain master ricalcolato subito (anche a EQ spento).
            if (j.contains("volume")) {
                const double vol = std::clamp(
                    j.value("volume", cfg.eq_volume_db), kVolumeMinDb, kVolumeMaxDb);
                cfg.eq_volume_db = vol;
                volume_db.store(static_cast<float>(vol), std::memory_order_relaxed);
                update_master();
            }
        } else if (cmd == "set") {
            const std::string slot = j.value("slot", "");
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "mod") {
                if (j.contains("type")) {
                    const std::string type = j["type"].get<std::string>();
                    if (namzero::mod_type_index(type) >= 0) {
                        cfg.mod_type = type;
                        mod_ptr->set_type(mod_type_enum(namzero::mod_type_index(cfg.mod_type)));
                        // Il tipo scelto porta i suoi parametri (non quelli
                        // dell'effetto che si stava usando).
                        push_mod_params();
                    } else {
                        std::printf("  mod: tipo \"%s\" non valido (", type.c_str());
                        for (std::size_t i = 0; i < namzero::kModTypeCount; ++i) {
                            std::printf("%s%s", i == 0 ? "" : "/",
                                        namzero::kModTypeNames[i]);
                        }
                        std::printf(")\n");
                        std::fflush(stdout);
                    }
                }
                // La posizione nella catena si applica solo ricaricando: si
                // salva il preset e si chiede il re-exec, come il comando file.
                if (j.contains("position")) {
                    const std::string position = j["position"].get<std::string>();
                    if (position != "pre_amp" && position != "post_ir") {
                        std::printf("  mod: posizione \"%s\" non valida (pre_amp/post_ir)\n",
                                    position.c_str());
                        std::fflush(stdout);
                    } else if (position != cfg.mod_position) {
                        cfg.mod_position = position;
                        std::string e;
                        if (!preset_path.empty() && save_preset(preset_path, cfg, e, amp_gear)) {
                            std::printf("  mod: posizione %s, ricarico il preset\n",
                                        position.c_str());
                            std::fflush(stdout);
                            switch_slot.store(current_slot.load());
                        } else {
                            std::printf("  mod: posizione %s non salvata (%s)\n",
                                        position.c_str(),
                                        preset_path.empty() ? "nessun preset" : e.c_str());
                            std::fflush(stdout);
                        }
                    }
                }
                cfg.mod_on = j.value("on", cfg.mod_on);
                if (i_mod != kNoSlot) chain.set_enabled(i_mod, cfg.mod_on);
                apply_leds();
            } else if (slot == "drive") {
                if (j.contains("type")) {
                    cfg.drive_type = j["type"].get<std::string>();
                    drive_ptr->set_type(drive_type_enum(namzero::drive_type_index(cfg.drive_type)));
                    push_drive_params();
                }
                cfg.drive_on = j.value("on", cfg.drive_on);
                if (i_drive != kNoSlot) chain.set_enabled(i_drive, cfg.drive_on);
                apply_leds();
            } else if (slot == "gate") {
                cfg.gate_on = j.value("on", cfg.gate_on);
                if (i_gate != kNoSlot) chain.set_enabled(i_gate, cfg.gate_on);
            } else if (slot == "comp") {
                cfg.comp_on = j.value("on", cfg.comp_on);
                if (i_comp != kNoSlot) chain.set_enabled(i_comp, cfg.comp_on);
            } else if (slot == "amp") {
                cfg.amp_on = j.value("on", cfg.amp_on);
                if (i_amp != kNoSlot) chain.set_enabled(i_amp, cfg.amp_on);
            } else if (slot == "ir") {
                cfg.ir_on = j.value("on", cfg.ir_on);
                if (i_ir != kNoSlot) chain.set_enabled(i_ir, cfg.ir_on);
            } else if (slot == "reverb") {
                cfg.reverb_on = j.value("on", cfg.reverb_on);
                if (i_reverb != kNoSlot) chain.set_enabled(i_reverb, cfg.reverb_on);
            } else if (slot == "delay") {
                if (j.contains("mode")) {
                    cfg.delay_mode = j["mode"].get<std::string>();
                    delay_slot->set_mode(delay_mode_enum(namzero::delay_mode_index(cfg.delay_mode)));
                    push_delay_params();
                }
                cfg.delay_on = j.value("on", cfg.delay_on);
                if (i_delay != kNoSlot) chain.set_enabled(i_delay, cfg.delay_on);
            }
            // Un solo punto, fuori dai singoli casi: prima solo mod e drive
            // aggiornavano i LED, quindi accendendo il delay dalla UI il LED
            // restava spento. I LED riflettono lo stato degli slot, e questo
            // comando e' l'unica strada con cui la UI li cambia.
            apply_leds();
        } else if (cmd == "param") {
            const std::string slot = j.value("slot", "");
            const std::string key = j.value("key", "");
            // Il valore puo' essere numerico (manopole) o stringa (type del
            // filter): si legge solo se e' un numero, cosi' nlohmann non lancia.
            const double v = (j.contains("value") && j["value"].is_number())
                                 ? j["value"].get<double>()
                                 : 0.0;
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            if (slot == "boost") {
                // Il boost non e' uno slot della catena: e' un guadagno del
                // master. Il parametro arriva dalla manopola della web UI.
                if (key == "db") {
                    midi_cfg.boost_db = std::clamp(v, 0.0, 24.0);
                    update_master();
                }
            } else if (slot == "gate") {
                if (key == "threshold") { cfg.gate_threshold_db = v; gate_ptr->set_threshold_db(static_cast<float>(v)); }
                else if (key == "attack") { cfg.gate_attack_ms = v; gate_ptr->set_attack_ms(static_cast<float>(v)); }
                else if (key == "release") { cfg.gate_release_ms = v; gate_ptr->set_release_ms(static_cast<float>(v)); }
            } else if (slot == "comp") {
                if (key == "threshold") { cfg.comp_threshold_db = v; comp_ptr->set_threshold_db(static_cast<float>(v)); }
                else if (key == "ratio") { cfg.comp_ratio = v; comp_ptr->set_ratio(static_cast<float>(v)); }
                else if (key == "makeup") { cfg.comp_makeup_db = v; comp_ptr->set_makeup_db(static_cast<float>(v)); }
                else if (key == "attack") { cfg.comp_attack_ms = v; comp_ptr->set_attack_ms(static_cast<float>(v)); }
                else if (key == "release") { cfg.comp_release_ms = v; comp_ptr->set_release_ms(static_cast<float>(v)); }
            } else if (slot == "drive") {
                if (key == "amount") { cfg.drive_cur().amount = v; drive_ptr->set_drive(static_cast<float>(v)); }
                else if (key == "tone") { cfg.drive_cur().tone = v; drive_ptr->set_tone(static_cast<float>(v)); }
                else if (key == "blend") { cfg.drive_cur().blend = v; drive_ptr->set_blend(static_cast<float>(v)); }
                else if (key == "level") { cfg.drive_cur().level_db = v; drive_ptr->set_level_db(static_cast<float>(v)); }
                else if (key == "mid") { cfg.drive_cur().mid_db = v; drive_ptr->set_mid_db(static_cast<float>(v)); }
                else if (key == "low") { cfg.drive_cur().low_db = v; drive_ptr->set_low_db(static_cast<float>(v)); }
            } else if (slot == "mod") {
                if (key == "rate") { cfg.mod_cur().rate_hz = v; mod_ptr->set_rate_hz(static_cast<float>(v)); }
                else if (key == "depth") { cfg.mod_cur().depth = v; mod_ptr->set_depth(static_cast<float>(v)); }
                else if (key == "feedback") { cfg.mod_cur().feedback = v; mod_ptr->set_feedback(static_cast<float>(v)); }
                else if (key == "fx_mix") { cfg.mod_cur().fx_mix = v; mod_ptr->set_fx_mix(static_cast<float>(v)); }
                else if (key == "level") {
                    cfg.mod_cur().level_db = std::clamp(v, -24.0, 24.0);
                    mod_ptr->set_level_db(static_cast<float>(cfg.mod_cur().level_db));
                }
            } else if (slot == "filter") {
                if (key == "rate") { cfg.filter_rate_hz = v; filter_ptr->set_rate_hz(static_cast<float>(v)); }
                else if (key == "depth") { cfg.filter_depth = v; filter_ptr->set_depth(static_cast<float>(v)); }
                else if (key == "q") { cfg.filter_q = v; filter_ptr->set_wah_q(static_cast<float>(v)); }
                else if (key == "mix") {
                    cfg.filter_mix = std::clamp(v, 0.0, 1.0);
                    filter_ptr->set_wah_mix(static_cast<float>(cfg.filter_mix));
                }
                else if (key == "low_hz") { cfg.filter_low_hz = v; filter_ptr->set_wah_low_hz(static_cast<float>(v)); }
                else if (key == "high_hz") { cfg.filter_high_hz = v; filter_ptr->set_wah_high_hz(static_cast<float>(v)); }
                else if (key == "position") { cfg.filter_position = v; filter_ptr->set_position(static_cast<float>(v)); }
            } else if (slot == "amp") {
                // amp_ptr e' null quando il modello non si e' caricato (slot in
                // bypass): i valori vanno comunque salvati nella config, ma non
                // c'e' uno slot a cui applicarli.
                if (key == "trim" || key == "output_db") {
                    cfg.amp_trim_db = v;
                    if (amp_ptr != nullptr) amp_ptr->set_output_db(v);
                } else if (key == "input_db") {
                    cfg.amp_input_db = v;
                    if (amp_ptr != nullptr) amp_ptr->set_input_db(v);
                } else {
                    unknown_param(slot, key);
                }
            } else if (slot == "ir") {
                if (key == "output_db") {
                    cfg.ir_output_db = v;
                    if (ir_ptr != nullptr) ir_ptr->set_output_db(v);
                } else if (key == "taps") {
                    // I tap cambiano la lunghezza del convolutore, quindi il
                    // filtro va ricostruito: non e' un parametro applicabile
                    // a caldo come il volume. Ricostruirlo mentre il thread
                    // audio processa sarebbe una corsa, e il costo (FFT e
                    // allocazioni) non puo' stare nel loop.
                    //
                    // Si salva e si ri-esegue, come per il cambio di file IR:
                    // il processo nuovo carica la IR con la nuova lunghezza.
                    // La UI manda questo valore solo al rilascio della
                    // manopola, non durante il trascinamento, altrimenti
                    // sarebbe un re-exec ogni 60 ms.
                    const unsigned taps = static_cast<unsigned>(
                        std::clamp(v, 64.0, 8192.0));
                    cfg.ir_taps = taps;
                    // Fuori dal lock: save_preset e il re-exec non vanno fatti
                    // mentre si tiene ctrl_mtx (il processo nuovo lo ricrea).
                    pending_reload_after_save.store(true);
                } else {
                    unknown_param(slot, key);
                }
            } else if (slot == "delay") {
                if (key == "time") { cfg.delay_cur().time_ms = v; delay_slot->set_time_ms(static_cast<float>(v)); }
                else if (key == "feedback") { cfg.delay_cur().feedback = v; delay_slot->set_feedback(static_cast<float>(v)); }
                else if (key == "mix") { cfg.delay_cur().mix = v; delay_slot->set_mix(static_cast<float>(v)); }
                else if (key == "tone") { cfg.delay_cur().tone = v; delay_slot->set_tone(static_cast<float>(v)); }
            } else if (slot == "reverb") {
                if (key == "mix") { cfg.reverb_mix = v; reverb_ptr->set_wet(static_cast<float>(v)); }
                else if (key == "size") { cfg.reverb_size = v; reverb_ptr->set_room_size(static_cast<float>(v)); }
                else if (key == "damp") { cfg.reverb_damp = v; reverb_ptr->set_damp(static_cast<float>(v)); }
                else unknown_param(slot, key);
            } else {
                unknown_param(slot, key);
            }
        } else {
            // Comando che il motore non conosce: prima veniva ignorato in
            // silenzio, e un refuso della UI sembrava un comando che non aveva
            // effetto. Con la deduplica sul messaggio (sotto) non si riempie il
            // journal se la UI lo ripete.
            log_unknown("comando sconosciuto: \"" + cmd + "\"");
        }
        // Dopo il rilascio di ctrl_mtx (il lock del ramo param e' locale): i
        // parametri che richiedono di ricostruire uno slot si applicano qui.
        if (pending_reload_after_save.exchange(false)) {
            std::string e;
            {
                // Il lock e' per save_preset (legge cfg e amp_gear), non per il
                // re-exec: switch_slot lo legge il thread principale.
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                save_preset(preset_path, cfg, e, amp_gear);
            }
            switch_slot.store(current_slot.load());
        }
    };
    // Il filter non ha un tasto on/off: lo comanda solo l'auto-engage
    // dell'espressione. Qui la tastiera ne regola al massimo la posizione.
    std::thread kb_thread([&chain, &cfg, &preset_path, &ctrl_mtx, &switch_slot, &current_slot, &apply_leds, looper_ptr,
                           drive_ptr, amp_ptr, amp_gear, i_gate, i_comp, i_drive, i_mod,
                           i_delay, i_ir, i_reverb, mod_ptr, filter_ptr, delay_slot,
                           &push_mod_params, &push_drive_params, &push_delay_params,
                           &tuner_reference_hz, &tuner_transpose]() {
#if defined(_WIN32)
        // Su Windows non ci sono termios ne' poll: la tastiera e' la console
        // Win32 (_kbhit/_getch). Se stdin non e' una console vera (input
        // rediretto, avvio da servizio) non c'e' tastiera e il thread esce: la
        // web UI basta, come dice il piano (F4).
        if (_isatty(_fileno(stdin)) == 0) return;
#else
        termios oldt{};
        const bool is_tty = (tcgetattr(STDIN_FILENO, &oldt) == 0);
        if (is_tty) {
            termios raw = oldt;
            cfmakeraw(&raw);
            // cfmakeraw spegne ISIG: senza, ^C non arriva come SIGINT ma come
            // byte 0x03, che il ciclo dei tasti non riconosce. Il programma si
            // fermava solo con 'q'.
            raw.c_lflag |= ISIG;
            // ^Z resta disattivato: sospendere un processo che tiene il device
            // audio aperto lascia il terminale in raw mode e il device occupato.
            raw.c_cc[VSUSP] = _POSIX_VDISABLE;
            // cfmakeraw toglie anche OPOST: senza di esso '\n' scende di una
            // riga senza tornare a capo, e le stampe si sfalsano a scaletta.
            raw.c_oflag |= (OPOST | ONLCR);
            tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
#endif

        auto toggle = [&](const char* label, std::size_t idx, bool& flag) {
            if (idx == kNoSlot) {
                std::printf("  %s: non presente in questo preset\n", label);
                std::fflush(stdout);
                return;
            }
            flag = !flag;
            chain.set_enabled(idx, flag);
            apply_leds();
            std::printf("  %s: %s%s\n", label, flag ? "on" : "off",
                        preset_path.empty() ? "" : "   (s per salvare)");
            std::fflush(stdout);
        };

        // Tap tempo: la media degli ultimi intervalli, non l'ultimo.
        auto last_tap = std::chrono::steady_clock::now();
        bool have_tap = false;
        double tap_ms = 0.0;

        // Un tasto -> un'azione. Estratto dal ciclo di lettura perche' su
        // Windows la console si legge in un altro modo (_kbhit/_getch) ma i
        // tasti e i comandi sono gli stessi.
        auto handle_key = [&](int ch) {
            switch (ch) {
                case '0': case '1': case '2': case '3': case '4':
                case '5': case '6': case '7': case '8': case '9':
                    switch_slot.store(ch - '0');
                    current_slot.store(ch - '0');
                    std::printf("  preset: slot %c\n", ch);
                    std::fflush(stdout);
                    break;
                case 'g': toggle("gate", i_gate, cfg.gate_on); break;
                case 'c': toggle("comp", i_comp, cfg.comp_on); break;
                case 'o': {
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    toggle("overdrive", i_drive, cfg.drive_on);
                    break;
                }
                case 'k': {
                    if (drive_ptr == nullptr) break;
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    int idx = namzero::drive_type_index(cfg.drive_type);
                    idx = (idx + 1) % static_cast<int>(namzero::kDriveTypeCount);
                    cfg.drive_type = namzero::kDriveTypeNames[idx];
                    drive_ptr->set_type(drive_type_enum(idx));
                    push_drive_params();
                    apply_leds();
                    std::printf("  drive: %s\n", cfg.drive_type.c_str());
                    std::fflush(stdout);
                    break;
                }
                case 'p': {
                    if (delay_slot == nullptr) break;
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    if (cfg.delay_mode == "stereo") {
                        cfg.delay_mode = "ping_pong";
                        delay_slot->set_mode(namzero::DelaySlot::Mode::kPingPong);
                    } else if (cfg.delay_mode == "ping_pong") {
                        cfg.delay_mode = "ping_pong_stereo";
                        delay_slot->set_mode(namzero::DelaySlot::Mode::kPingPongStereo);
                    } else {
                        cfg.delay_mode = "stereo";
                        delay_slot->set_mode(namzero::DelaySlot::Mode::kStereo);
                    }
                    push_delay_params();
                    std::printf("  delay: %s\n", cfg.delay_mode.c_str());
                    std::fflush(stdout);
                    break;
                }
                case '+':
                case '=': {
                    if (amp_ptr == nullptr) {
                        std::printf("  amp: non presente in questo preset\n");
                        std::fflush(stdout);
                        break;
                    }
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    cfg.amp_trim_db = cfg.amp_trim_db >= 24.0 ? 24.0 : cfg.amp_trim_db + 1.0;
                    amp_ptr->set_trim_db(cfg.amp_trim_db);
                    std::printf("  amp: %+.1f dB\n", cfg.amp_trim_db);
                    std::fflush(stdout);
                    break;
                }
                case '-': {
                    if (amp_ptr == nullptr) {
                        std::printf("  amp: non presente in questo preset\n");
                        std::fflush(stdout);
                        break;
                    }
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    cfg.amp_trim_db = cfg.amp_trim_db <= -24.0 ? -24.0 : cfg.amp_trim_db - 1.0;
                    amp_ptr->set_trim_db(cfg.amp_trim_db);
                    std::printf("  amp: %+.1f dB\n", cfg.amp_trim_db);
                    std::fflush(stdout);
                    break;
                }
                case 'l':
                    if (looper_ptr != nullptr) looper_ptr->command(namzero::LooperSlot::Command::kToggle);
                    break;
                case ';':
                    if (looper_ptr != nullptr) looper_ptr->command(namzero::LooperSlot::Command::kStop);
                    break;
                case 'L':
                    if (looper_ptr != nullptr) looper_ptr->command(namzero::LooperSlot::Command::kClear);
                    break;
                case 'd': toggle("delay", i_delay, cfg.delay_on); break;
                case 't': {
                    if (delay_slot == nullptr) break;
                    const auto now = std::chrono::steady_clock::now();
                    if (have_tap) {
                        const double dt = std::chrono::duration<double, std::milli>(
                                              now - last_tap).count();
                        if (dt > 120.0 && dt < 2000.0) {
                            // Media pesata: il primo intervallo vale 1, poi 0,3.
                            tap_ms = (tap_ms > 0.0) ? (0.7 * tap_ms + 0.3 * dt) : dt;
                            cfg.delay_cur().time_ms = tap_ms;
                            delay_slot->set_time_ms(static_cast<float>(tap_ms));
                            std::printf("  delay: %.0f ms (tap)\n", tap_ms);
                            std::fflush(stdout);
                        } else {
                            tap_ms = 0.0;  // pausa lunga: riparte
                        }
                    }
                    have_tap = true;
                    last_tap = now;
                    break;
                }
                case 'm': {
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    toggle("mod", i_mod, cfg.mod_on);
                    break;
                }
                case 'w': {
                    if (mod_ptr == nullptr) break;
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    // I tipi noti, in cerchio: il wah non e' piu' di casa qui.
                    int next = namzero::mod_type_index(cfg.mod_type) + 1;
                    if (next < 0 || next >= static_cast<int>(namzero::kModTypeCount)) next = 0;
                    cfg.mod_type = namzero::kModTypeNames[next];
                    mod_ptr->set_type(mod_type_enum(next));
                    push_mod_params();
                    apply_leds();
                    std::printf("  mod: %s (rate %.1f Hz)\n", cfg.mod_type.c_str(),
                                cfg.mod_cur().rate_hz);
                    std::fflush(stdout);
                    break;
                }
                case ',':
                case '.': {
                    if (filter_ptr == nullptr) break;
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    double p = cfg.filter_position + (ch == '.' ? 0.1 : -0.1);
                    p = p < 0.0 ? 0.0 : (p > 1.0 ? 1.0 : p);
                    cfg.filter_position = p;
                    filter_ptr->set_position(static_cast<float>(p));
                    std::printf("  filter: %.2f%s\n", p,
                                cfg.filter_on ? "" : " (spento: si accende col pedale)");
                    std::fflush(stdout);
                    break;
                }
                case 'i': toggle("ir", i_ir, cfg.ir_on); break;
                case 'r': toggle("reverb", i_reverb, cfg.reverb_on); break;
                case 's': {
                    if (preset_path.empty()) {
                        std::printf("  preset: nessun file da salvare (avviato con i flag)\n");
                    } else {
                        std::string e;
                        if (save_preset(preset_path, cfg, e, amp_gear)) {
                            std::printf("  preset salvato: %s\n", preset_path.c_str());
                // Il gate e' globale: persiste anche in presets.json, altrimenti
                // al reload le sue manopole tornano ai valori del file.
                try {
                    std::ifstream gin("config/presets.json");
                    nlohmann::json gj;
                    gin >> gj;
                    gj["gate"]["threshold_db"] = cfg.gate_threshold_db;
                    gj["gate"]["attack_ms"] = cfg.gate_attack_ms;
                    gj["gate"]["release_ms"] = cfg.gate_release_ms;
                    gj["autoengage"]["threshold"] = g_midi->wah_threshold;
                    gj["autoengage"]["release_threshold"] = g_midi->wah_release_threshold;
                    gj["autoengage"]["engage_ms"] = g_midi->wah_engage_ms;
                    gj["autoengage"]["release_ms"] = g_midi->wah_release_ms;
                    gj["nam"]["full"] = cfg.nam_full;
                    gj["boost"]["on"] = g_boost_on;
                    gj["boost"]["db"] = g_midi->boost_db;
                    gj["eq"]["on"] = cfg.eq_on;
                    gj["eq"]["gains"] = cfg.eq_gains;
                    gj["eq"]["volume_db"] = cfg.eq_volume_db;
                    gj["looper"]["autostart"] = cfg.looper_autostart;
                    gj["looper"]["autostart_threshold_db"] =
                        cfg.looper_autostart_threshold_db;
                    gj["looper"]["max_seconds"] = cfg.looper_max_seconds;
                    nlohmann::json tuner_json;
                    tuner_json["reference_hz"] =
                        tuner_reference_hz.load(std::memory_order_relaxed);
                    tuner_json["transpose"] =
                        tuner_transpose.load(std::memory_order_relaxed);
                    gj["tuner"] = tuner_json;
                    gj["audio"] = audio_json(cfg);
                    std::ofstream gout("config/presets.json");
                    gout << gj.dump(2) << '\n';
                } catch (...) {
                    std::printf("  save: presets.json non aggiornato\n");
                }
                        } else {
                            std::printf("  errore: %s\n", e.c_str());
                        }
                    }
                    std::fflush(stdout);
                    break;
                }
                case 'q':
                case '\x03':  // ^C arrivato come byte (stdin non TTY, o ISIG off)
                    g_running.store(false);
                    break;
                default: break;
            }
        };

#if defined(_WIN32)
        // Console Win32: _kbhit non blocca, quindi si dorme 100 ms come faceva
        // poll(). Se stdin non e' una console il thread e' gia' uscito sopra.
        while (g_running.load()) {
            if (!_kbhit()) {
                Sleep(100);
                continue;
            }
            handle_key(_getch());
        }
#else
        while (g_running.load()) {
            pollfd p{STDIN_FILENO, POLLIN, 0};
            const int r = poll(&p, 1, 100);
            if (r <= 0) continue;

            char ch = 0;
            if (::read(STDIN_FILENO, &ch, 1) != 1) {
                if (!is_tty) break;
                continue;
            }
            handle_key(ch);
        }
        if (is_tty) tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
#endif
    });

    // MIDI: assegnazioni fisse, uguali in ogni preset.

    std::thread ctl_thread([&]() {
        std::string last;
        std::uint64_t seen_clients = 0;
        while (g_running.load()) {
            std::vector<namzero::CtlLine> lines;
            ctl.poll(lines);
            for (const auto& in : lines) {
                try {
                    handle_ctl(in.line);
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "ctl: %s\n", e.what());
                }
            }
            std::string snap;
            {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                snap = build_state();
            }
            // Broadcast: snapshot a TUTTI i client, anche a chi si e' appena
            // collegato (accepted_total cambia anche se il client e' gia'
            // uscito) e a ogni cambiamento di stato.
            const std::uint64_t accepted = ctl.accepted_total();
            if (ctl.connected() && (accepted != seen_clients || snap != last)) {
                ctl.broadcast(snap);
                last = snap;
            }
            seen_clients = accepted;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    // Accordatore: thread dedicato (~15 Hz). Analizza il DRY e pubblica la
    // lettura con isteresi: lo snapshot cambia solo quando serve, cosi' il
    // broadcast SSE resta fluido senza spam.
    std::atomic<bool> tuner_stop{false};
    const bool tuner_verbose = cfg.stats;
    std::thread tuner_thread([&]() {
        namzero::TunerDetector detector;
        std::array<float, namzero::TunerDetector::kWindow> window{};
        uint64_t analyses = 0;
        uint64_t total_us = 0;
        bool was_on = false;
        auto on_since = std::chrono::steady_clock::now();
        auto last_analysis = std::chrono::steady_clock::now();
        while (g_running.load() && !tuner_stop.load()) {
            for (int i = 0; i < 3 && g_running.load() && !tuner_stop.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!g_running.load() || tuner_stop.load()) break;
            const bool on = tuner_on.load(std::memory_order_relaxed);
            if (!on) {
                // Spento: azzera l'hold, altrimenti riaccendendolo in silenzio
                // si vedrebbe per 600 ms l'ultima nota rimasta in memoria.
                detector.reset();
                was_on = false;
                last_analysis = std::chrono::steady_clock::now();
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (!was_on) {
                was_on = true;
                on_since = now;
                last_analysis = now;
            }
            // La finestra e' 85 ms: dopo l'accensione si aspetta che il ring
            // contenga solo audio nuovo (niente nota fantasma da dati vecchi).
            if (now - on_since < std::chrono::milliseconds(120)) continue;

            tuner_tap.read_latest(window.data(), window.size());
            const auto t0 = std::chrono::steady_clock::now();
            // dt reale fra le analisi: l'hold (600 ms) e il gate adattivo
            // seguono il tempo vero, non il numero di frame.
            const double dt =
                std::chrono::duration<double>(t0 - last_analysis).count();
            last_analysis = t0;
            const auto p = detector.analyze(window.data(), window.size(),
                                            io.rate(), dt);
            const auto t1 = std::chrono::steady_clock::now();
            const auto us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            ++analyses;
            total_us += us;

            {
                std::lock_guard<std::mutex> lk(tuner_mtx);
                const namzero::TunerPitch& pub = tuner_reading;
                bool changed = p.voiced != pub.voiced;
                if (!changed && p.voiced) {
                    const double df = std::fabs(p.freq - pub.freq);
                    // Isteresi: 0.02% di frequenza (circa 0.35 cent a 440 Hz)
                    // e 5% di confidenza. Sotto questa soglia la lettura
                    // pubblicata non cambia e il broadcast non parte.
                    changed = df > std::max(0.02, pub.freq * 0.0002) ||
                              std::fabs(p.confidence - pub.confidence) > 0.05;
                }
                if (changed) tuner_reading = p;
            }
            if (tuner_verbose && analyses % 100 == 0) {
                const double avg_us = static_cast<double>(total_us) / analyses;
                std::printf("tuner: %" PRIu64
                            " analisi, media %.2f ms (~%.1f%% di un core)\n",
                            analyses, avg_us / 1000.0, avg_us * 15.0 / 1e4);
                std::fflush(stdout);
            }
        }
        if (analyses > 0) {
            const double avg_us = static_cast<double>(total_us) / analyses;
            std::printf("tuner: %" PRIu64
                        " analisi, media %.2f ms (~%.1f%% di un core a 15 Hz)\n",
                        analyses, avg_us / 1000.0, avg_us * 15.0 / 1e4);
            std::fflush(stdout);
        }
    });

    std::thread midi_thread([&]() {
        if (midis.empty() && !ble.is_open()) return;

        std::vector<namzero::MidiEvent> events;
        // I footswitch mandano 127 alla pressione e 0 al rilascio: conta il
        // fronte, non il singolo evento (vedi SwitchDebounce).
        namzero::SwitchDebounce switches;
        switches.set_mode(midi_cfg.switches == "edge" ? namzero::SwitchDebounce::Mode::kEdge
                                                        : namzero::SwitchDebounce::Mode::kAny);
        // La G-Board manda 127 alla pressione e 0 al rilascio: per lei conta
        // sempre e solo il fronte di salita, indipendentemente da `switches`
        // (che vale per gli switch a stato dell'XTONE).
        namzero::SwitchDebounce gboard_switches;
        gboard_switches.set_mode(namzero::SwitchDebounce::Mode::kEdge);

        // Le tre azioni della G-Board stanno qui una volta sola: le usano sia i
        // CC (50-57) sia i vecchi Program Change. I LED si aggiornano sempre
        // con le note di midi.json, mai con il numero del messaggio ricevuto.
        auto gboard_mod = [&](int idx, const char* kind, int number) {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const bool same = (cfg.mod_type == namzero::kModTypeNames[idx] && cfg.mod_on);
            cfg.mod_type = namzero::kModTypeNames[idx];
            mod_ptr->set_type(mod_type_enum(idx));
            push_mod_params();
            cfg.mod_on = !same;
            if (i_mod != kNoSlot) chain.set_enabled(i_mod, cfg.mod_on);
            apply_leds();
            std::printf("  mod: %s %s (%s%d)\n", cfg.mod_type.c_str(),
                        cfg.mod_on ? "on" : "off", kind, number);
            std::fflush(stdout);
        };
        auto gboard_drive = [&](int idx, const char* kind, int number) {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            const bool same =
                (cfg.drive_type == namzero::kDriveTypeNames[idx] && cfg.drive_on);
            cfg.drive_type = namzero::kDriveTypeNames[idx];
            drive_ptr->set_type(drive_type_enum(idx));
            push_drive_params();
            cfg.drive_on = !same;
            if (i_drive != kNoSlot) chain.set_enabled(i_drive, cfg.drive_on);
            apply_leds();
            std::printf("  drive: %s %s (%s%d)\n", cfg.drive_type.c_str(),
                        cfg.drive_on ? "on" : "off", kind, number);
            std::fflush(stdout);
        };
        auto gboard_boost = [&](const char* kind, int number) {
            std::lock_guard<std::mutex> lk(ctrl_mtx);
            g_boost_on = !g_boost_on;
            update_master();
            apply_leds();
            std::printf("  boost: %s (%s%d)\n", g_boost_on ? "on" : "off", kind, number);
            std::fflush(stdout);
        };

        // Esegue l'azione kGate..kReverb (indice di MidiAction). Estratta
        // perche' ci arrivano DUE percorsi: il CC mappato in "cc" e il
        // Program Change/CC del blocco "triggers". Prima la logica viveva
        // solo nel ramo CC: duplicarla avrebbe significato sbagliare due
        // volte i casi speciali (mod, amp/ir assenti dal preset) e i LED.
        // `source` e' solo l'etichetta del log (es. "CC11" o "PC11 ch9").
        auto run_action = [&](int action, const std::string& source) {
            const auto act = static_cast<namzero::MidiAction>(action);
            const char* name = namzero::midi_action_name(act);

            if (act == namzero::MidiAction::kMod) {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                // Il filter e' un altro slot: il mod cambia solo on/off,
                // senza sovrascrivere il tipo scelto dall'utente.
                cfg.mod_on = !cfg.mod_on;
                if (i_mod != kNoSlot) chain.set_enabled(i_mod, cfg.mod_on);
                apply_leds();
                std::printf("  mod: %s (%s, %s)\n", cfg.mod_on ? "on" : "off",
                            cfg.mod_type.c_str(), source.c_str());
                std::fflush(stdout);
                return;
            }

            // amp e ir possono non esistere nel preset corrente.
            if (act == namzero::MidiAction::kAmp && !has_amp) {
                std::printf("  amp: non presente in questo preset (%s)\n",
                            source.c_str());
                std::fflush(stdout);
                return;
            }
            const std::size_t idx = slot_index[action];
            if (idx == kNoSlot) {
                std::printf("  %s: non presente in questo preset (%s)\n", name,
                            source.c_str());
                std::fflush(stdout);
                return;
            }

            {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                bool& flag = *slot_flag[action];
                flag = !flag;
                chain.set_enabled(idx, flag);
                apply_leds();
                if (act == namzero::MidiAction::kDrive) {
                    std::printf("  drive: %s (%s, %s)\n", flag ? "on" : "off",
                                source.c_str(), cfg.drive_type.c_str());
                } else {
                    std::printf("  %s: %s (%s)\n", name, flag ? "on" : "off",
                                source.c_str());
                }
                std::fflush(stdout);
            }
        };

        namzero::WahAutoEngage ae;
        ae.configure(static_cast<float>(midi_cfg.wah_threshold), midi_cfg.wah_engage_ms,
                     midi_cfg.wah_release_ms,
                     static_cast<float>(midi_cfg.wah_release_threshold));
        const auto t0 = std::chrono::steady_clock::now();
        ae.reset(0.0);
        float pos = 0.0f;
        // Finche' il pedale non ha parlato non si conosce la sua posizione:
        // meglio restare spenti che accendersi su un valore inventato.
        bool have_expr = false;
        int ae_seen = ae_rev.load();

        // Il wah vive nel blocco FILTER, che e' separato dal mod: l'auto-engage
        // accende e spegne solo quello, senza toccare il tipo di modulazione.
        while (g_running.load()) {
            if (ae_rev.load(std::memory_order_relaxed) != ae_seen) {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                ae.configure(static_cast<float>(midi_cfg.wah_threshold),
                             midi_cfg.wah_engage_ms, midi_cfg.wah_release_ms,
                             static_cast<float>(midi_cfg.wah_release_threshold));
                ae_seen = ae_rev.load(std::memory_order_relaxed);
            }
            // Hotplug: un pedale USB collegato dopo l'avvio viene aperto qui.
            static std::int64_t last_retry = 0;
            const auto now_retry = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
            if (now_retry - last_retry > 2000) {
                last_retry = now_retry;
                for (const auto& dev : midi_dev_names) {
                    bool already = false;
                    for (const auto& n : midi_open_names) {
                        if (n == dev) already = true;
                    }
                    if (already) continue;
                    auto in = std::make_unique<namzero::MidiInput>();
                    std::string e;
                    if (in->open(dev, e)) {
                        std::printf("midi: %s (collegato a caldo)\n", dev.c_str());
                        std::fflush(stdout);
                        midis.push_back(std::move(in));
                        midi_open_names.push_back(dev);
                    }
                }
                if (!led_out.is_open() && !midi_cfg.gboard_device.empty()) {
                    std::lock_guard<std::mutex> lk(ctrl_mtx);
                    std::string e;
                    if (led_out.open(midi_cfg.gboard_device, e)) {
                        apply_leds();
                    }
                }
            }

            events.clear();
            if (!midis.empty()) {
                midis[0]->poll(2, events);
                for (std::size_t i = 1; i < midis.size(); ++i) {
                    midis[i]->poll(0, events);
                }
            }
            if (ble.is_open()) {
                ble.poll(events);
            }
            if (midis.empty() && events.empty()) {
                // Solo BLE: senza il poll del rawmidi non c'e' attesa, quindi
                // si dorme qui per non bruciare la CPU.
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }

            const auto now = std::chrono::steady_clock::now();
            const double now_ms =
                std::chrono::duration<double, std::milli>(now - t0).count();

            for (const auto& e : events) {
                const uint8_t type = e.status & 0xF0;
                const bool is_cc = (type == 0xB0);
                const bool is_pc = (type == 0xC0);
                const int ev_channel = (e.status & 0x0F) + 1;  // canale MIDI 1-16
                // Prima di ogni altro filtro, debounce compreso: il MIDI learn
                // deve vedere ogni CC e ogni PC, anche quelli che non
                // corrispondono a nessuna azione o che il debounce scarta. Un
                // PC non ha valore: si riporta 127, come una pressione piena.
                if (is_cc || is_pc) {
                    g_midi_kind.store(is_pc ? 1 : 0, std::memory_order_relaxed);
                    g_midi_num.store(e.cc, std::memory_order_relaxed);
                    g_midi_value.store(is_pc ? 127 : e.value, std::memory_order_relaxed);
                    g_midi_channel.store(ev_channel, std::memory_order_relaxed);
                    g_midi_seq.fetch_add(1, std::memory_order_relaxed);
                    g_midi_events.fetch_add(1, std::memory_order_relaxed);
                }
                bool is_expr = false;
                if (is_cc) {
                    for (int c : midi_cfg.expression_ccs) {
                        if (c == e.cc) is_expr = true;
                    }
                }
                if (is_expr) {
                    const float lo = static_cast<float>(midi_cfg.expression_min_raw);
                    const float hi = static_cast<float>(midi_cfg.expression_max_raw);
                    const float span = (hi > lo) ? (hi - lo) : 1.0f;
                    float p = (static_cast<float>(e.value) - lo) / span;
                    p = p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
                    pos = midi_cfg.expression_invert ? 1.0f - p : p;
                    have_expr = true;
                    {
                        std::lock_guard<std::mutex> lk(ctrl_mtx);
                        cfg.filter_position = pos;
                        if (filter_ptr != nullptr) filter_ptr->set_position(pos);
                    }
                }

                // G-Board configurata per mandare CC (50-57): fronte di
                // salita = una pressione, il rilascio (0) non fa nulla. Il
                // debounce e' dedicato e in modo edge, cosi' non dipende da
                // `switches` (che descrive gli switch a stato dell'XTONE).
                if (is_cc) {
                    int mod_idx = -1;
                    int drive_idx = -1;
                    // Le tabelle storiche della G-Board sono per i suoi tasti
                    // fisici (4 mod + 3 drive): la dimensione dice quanti tipi
                    // coprono, non quanti tipi esistono.
                    for (std::size_t i = 0; i < midi_cfg.gboard_mod_cc.size(); ++i) {
                        if (midi_cfg.gboard_mod_cc[i] == e.cc) {
                            mod_idx = static_cast<int>(i);
                        }
                    }
                    for (std::size_t i = 0; i < midi_cfg.gboard_drive_cc.size(); ++i) {
                        if (midi_cfg.gboard_drive_cc[i] == e.cc) {
                            drive_idx = static_cast<int>(i);
                        }
                    }
                    const bool is_gboard_boost =
                        midi_cfg.gboard_boost_cc >= 0 && e.cc == midi_cfg.gboard_boost_cc;
                    if (mod_idx >= 0 || drive_idx >= 0 || is_gboard_boost) {
                        if (gboard_switches.pressed(e.cc, e.value, now_ms)) {
                            if (mod_idx >= 0) {
                                gboard_mod(mod_idx, "CC", e.cc);
                            } else if (drive_idx >= 0) {
                                gboard_drive(drive_idx, "CC", e.cc);
                            } else {
                                gboard_boost("CC", e.cc);
                            }
                        }
                        continue;
                    }
                }

                if (is_pc) {
                    // Canali separati: i PC sul canale preset cambiano slot,
                    // quelli sul canale effetti comandano mod/drive/boost.
                    const int ch = ev_channel;
                    // Debounce: la G-Board in Program mode manda lo stesso PC
                    // due volte (pressione + rilascio). Senza filtro ogni tasto
                    // farebbe on+off. Stessa finestra delle CC (150 ms).
                    static int last_pc_ch = -1;
                    static int last_pc_num = -1;
                    static std::chrono::steady_clock::time_point last_pc_at;
                    const auto pc_now = std::chrono::steady_clock::now();
                    const bool pc_repeat =
                        ch == last_pc_ch && e.cc == last_pc_num &&
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            pc_now - last_pc_at).count() < 150;
                    last_pc_ch = ch;
                    last_pc_num = e.cc;
                    last_pc_at = pc_now;
                    if (pc_repeat) continue;
                    // Ogni pressione lascia traccia (il debounce ha gia'
                    // scartato la copia del rilascio). Un PC e' raro, quindi
                    // non sporca il log; e senza questa riga "la pedaliera non
                    // fa nulla" e' indistinguibile da "manda un altro numero".
                    std::printf("  midi: PC %d ch%d\n", e.cc, ch);
                    std::fflush(stdout);
                    // Il debounce sta PRIMA del trigger di proposito: il PC e'
                    // una pressione, non un livello, e la seconda copia che la
                    // G-Board manda ~10 ms dopo non deve riportare l'effetto
                    // allo stato di partenza (on+off). midi_last e' gia' stato
                    // aggiornato qui sopra, quindi il learn vede comunque
                    // entrambe le copie e i PC non mappati.
                    // Un PC puo' selezionare una variante (mod/drive/delay) o
                    // il boost, esattamente come un CC: e' la stessa necessita'
                    // della pedaliera, che manda solo Program Change.
                    {
                        const int ssel = namzero::match_select_trigger(
                            midi_cfg, true, e.cc, ch);
                        if (ssel >= 0) {
                            do_select(ssel, "PC" + std::to_string(e.cc) + " ch" +
                                                std::to_string(ch));
                            continue;
                        }
                    }
                    const int trig_action =
                        namzero::match_trigger(midi_cfg, true, e.cc, ch);
                    if (trig_action >= 0) {
                        // Un trigger esplicito ha la precedenza sul percorso
                        // preset/effetti legacy: chi scrive "triggers" sa
                        // quale PC comanda cosa.
                        run_action(trig_action, "PC" + std::to_string(e.cc) +
                                                    " ch" + std::to_string(ch));
                        continue;
                    }
                    // Un Program Change copre tutti i 128 valori possibili
                    // (0-127): il numero e' l'indice dello slot. Prima ci si
                    // fermava a 7 perche' la G-Board ha otto tasti, ma la
                    // pedaliera puo' mandarne di piu' (banchi, altri
                    // controller) e con gli slot illimitati quel limite non ha
                    // piu' ragione. Il canale resta separato da quello degli
                    // effetti legacy (default 9), quindi non c'e' ambiguita'.
                    if (ch == midi_cfg.gboard_pc_preset_channel &&
                        midi_cfg.gboard_preset_pc && e.cc <= 127 &&
                        e.cc < slot_count()) {
                        switch_slot.store(e.cc);
                        current_slot.store(e.cc);
                        std::printf("  preset: slot %d (PC ch%d)\n", e.cc, ch);
                        std::fflush(stdout);
                    } else if (ch == midi_cfg.gboard_pc_effects_channel) {
                        const auto route = namzero::route_gboard_pc_effects(midi_cfg, e.cc);
                        if (route.action == namzero::GboardPcAction::kMod) {
                            gboard_mod(route.index, "PC", e.cc);
                        } else if (route.action == namzero::GboardPcAction::kDrive) {
                            gboard_drive(route.index, "PC", e.cc);
                        } else if (route.action == namzero::GboardPcAction::kBoost) {
                            gboard_boost("PC", e.cc);
                        } else {
                            midi_note_unmatched(e.cc, ch, true);
                        }
                    } else {
                        midi_note_unmatched(e.cc, ch, true);
                    }
                    continue;
                }

                if (!is_cc || is_expr) continue;

                // Looper: gruppo rosso dell'XTONE.
                if (looper_ptr != nullptr) {
                    namzero::LooperSlot::Command lc = namzero::LooperSlot::Command::kNone;
                    if (midi_cfg.looper_toggle_cc >= 0 && e.cc == midi_cfg.looper_toggle_cc)
                        lc = namzero::LooperSlot::Command::kToggle;
                    else if (midi_cfg.looper_stop_cc >= 0 && e.cc == midi_cfg.looper_stop_cc)
                        lc = namzero::LooperSlot::Command::kStop;
                    else if (midi_cfg.looper_clear_cc >= 0 && e.cc == midi_cfg.looper_clear_cc)
                        lc = namzero::LooperSlot::Command::kClear;
                    if (lc != namzero::LooperSlot::Command::kNone) {
                        looper_ptr->command(lc);
                        std::printf("  looper: CC%d\n", e.cc);
                        std::fflush(stdout);
                        continue;
                    }
                }

                // Gruppo blu dell'XTONE: navigazione preset. 22 = indietro,
                // 24 = avanti, 25 = primo slot. I CC sono presi prima della
                // mappa degli slot, cosi' non vengono interpretati due volte.
                if (is_cc) {
                    int target = -1;
                    const int cur = current_slot.load();
                    // La navigazione usa il numero reale di slot: prima era
                    // fissa a 8, quindi con piu' preset si girava solo sui
                    // primi otto e gli altri non erano raggiungibili.
                    const int n = slot_count();
                    if (n > 0) {
                        if (e.cc == 22) target = (cur - 1 + n) % n;
                        else if (e.cc == 24) target = (cur + 1) % n;
                        else if (e.cc == 25) target = 0;
                    }
                    if (target >= 0) {
                        switch_slot.store(target);
                        current_slot.store(target);
                        std::printf("  preset: slot %d (nav CC%d)\n", target, e.cc);
                        std::fflush(stdout);
                        continue;
                    }
                }



                // Solo il fronte di salita e' una pressione: il rilascio non
                // deve contare, altrimenti tenere premuto spegne subito il blocco.
                if (!switches.pressed(e.cc, e.value, now_ms)) continue;

                // Trigger esplicito per una selezione di tipo o il boost: puo'
                // essere un CC o un PC. Si guarda prima delle mappe storiche,
                // cosi' chi scrive "triggers" sa quale messaggio comanda cosa.
                {
                    const int ssel = namzero::match_select_trigger(
                        midi_cfg, false, e.cc, ev_channel);
                    if (ssel >= 0) {
                        do_select(ssel, "CC" + std::to_string(e.cc) + " ch" +
                                            std::to_string(ev_channel));
                        continue;
                    }
                }
                if (midi_cfg.boost_cc >= 0 && e.cc == midi_cfg.boost_cc) {
                    do_boost("CC" + std::to_string(e.cc));
                    continue;
                }

                const int dsel = cc_drive_select[e.cc];
                if (dsel >= 0) {
                    do_drive_select(dsel, "CC" + std::to_string(e.cc));
                    continue;
                }

                const int lsel = cc_delay_select[e.cc];
                if (lsel >= 0) {
                    do_delay_select(lsel, "CC" + std::to_string(e.cc));
                    continue;
                }

                const int sel = cc_mod_select[e.cc];
                if (sel >= 0) {
                    do_mod_select(sel, "CC" + std::to_string(e.cc));
                    continue;
                }

                int action = cc_action[e.cc];
                if (action < 0) {
                    // Trigger esplicito ("triggers") di tipo CC: stesso
                    // dispatch del percorso cc_action, ma con canale scelto.
                    // Se un'azione ha un trigger, il suo vecchio cc non e' in
                    // cc_action (vedi effective_action_cc), quindi non puo'
                    // scattare due volte.
                    action = namzero::match_trigger(midi_cfg, false, e.cc, ev_channel);
                }
                if (action < 0) continue;  // CC non mappato in midi.json
                run_action(action, "CC" + std::to_string(e.cc));
            }

            const float activation =
                have_expr ? namzero::wah_activation(pos, midi_cfg.wah_invert) : 0.0f;
            const int transition = ae.update(activation, now_ms);

            if (transition == 1) {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                cfg.filter_on = true;
                chain.set_enabled(i_filter, true);
                std::printf("  filter: wah acceso dal pedale\n");
                std::fflush(stdout);
            } else if (transition == -1) {
                std::lock_guard<std::mutex> lk(ctrl_mtx);
                cfg.filter_on = false;
                chain.set_enabled(i_filter, false);
                std::printf("  filter: wah spento dal pedale\n");
                std::fflush(stdout);
            }
        }
    });

    // Muto dell'accordatore: l'uscita va a zero (e torna) con una rampa
    // esponenziale da ~4 ms, abbastanza breve da non sentire il click ma non
    // istantanea. L'analisi resta sul DRY, quindi funziona anche mutati.
    const float mute_coef =
        1.0f - std::exp(-1.0f / (0.004f * static_cast<float>(io.rate())));
    float mute_gain = 1.0f;
    // Uscita scelta in config audio.output (0 = stereo, 1/2 = mono su un lato).
    const unsigned out_ch = io.output_channel();

    while (g_running.load()) {
        const int pending = switch_slot.load();
        if (pending >= 0) {
            if (slot_file(pending).empty()) {
                std::printf("  slot %d vuoto, resta il preset attuale\n", pending);
                std::fflush(stdout);
                switch_slot.store(-1);
            } else {
                break;
            }
        }
        if (!audio_online) {
            // Modalita' offline: nessun device apribile. Si resta vivi per la
            // web UI (ctl/socket), che puo' correggere il blocco audio e
            // chiedere un reload -> re-exec -> nuovo tentativo di apertura.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        const long n = io.read_i32(in_i32.data(), frames);
        if (n < 0) {
            if (io.recover(static_cast<int>(n), /*capture_side=*/true)) {
                stats.xruns.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            std::fprintf(stderr, "read: %s\n", audio_error_text(static_cast<int>(n)));
            break;
        }
        if (static_cast<std::size_t>(n) != frames) continue;

        // Un solo canale d'ingresso (config audio.input) entra nella catena,
        // duplicato su L/R: l'XTONE porta la chitarra su un canale solo e il
        // vecchio pass-through stereo lasciava l'altro muto.
        const std::size_t in_ch = io.input_channel();
        for (std::size_t i = 0; i < frames; ++i) {
            const float mono = to_float(in_i32[i * 2 + in_ch]);
            buf[i * 2] = mono;
            buf[i * 2 + 1] = mono;
        }

        // Copia DRY: PRIMA della catena, cosi' il tuner vede la chitarra e non
        // il segnale processato (distorsione, delay, riverbero...).
        if (tuner_on.load(std::memory_order_relaxed)) tuner_tap.push(buf.data(), frames);

        const MonoTime t0 = mono_now();
        chain.process(buf.data(), frames);
        const float mg = master_gain.load(std::memory_order_relaxed);
        const float mute_target = tuner_muted.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
        for (std::size_t i = 0; i < samples; ++i) {
            mute_gain += (mute_target - mute_gain) * mute_coef;
            if (std::fabs(mute_target - mute_gain) < 1e-4f) mute_gain = mute_target;
            buf[i] = soft_clip(buf[i] * mg) * mute_gain;
        }
        const MonoTime t1 = mono_now();
        store_max(stats.max_us, elapsed_us(t0, t1));

        // Meter: ~2 operazioni per campione, nessuna allocazione, quindi puo'
        // stare nel thread audio. Si pubblica al dB per non far partire un
        // broadcast a ogni blocco (lo snapshot viene confrontato col
        // precedente per decidere se trasmettere).
        {
            meter.process(buf.data(), frames, io.rate());
            meter_level_db.store(std::round(meter.level_db), std::memory_order_relaxed);
            meter_peak_db.store(std::round(meter.peak_db), std::memory_order_relaxed);
        }

        // Uscita: con output 0 la catena resta stereo L/R; con output 1/2 il
        // mix mono (L+R)/2 va sul canale scelto e l'altro canale va a zero.
        if (out_ch == 0) {
            for (std::size_t i = 0; i < samples; ++i) out_i32[i] = to_i32(buf[i]);
        } else {
            const std::size_t ch = out_ch - 1;
            for (std::size_t i = 0; i < frames; ++i) {
                const float mono = 0.5f * (buf[i * 2] + buf[i * 2 + 1]);
                out_i32[i * 2] = 0;
                out_i32[i * 2 + 1] = 0;
                out_i32[i * 2 + ch] = to_i32(mono);
            }
        }

        const long w = io.write_i32(out_i32.data(), frames);
        if (w < 0) {
            if (io.recover(static_cast<int>(w), /*capture_side=*/false)) {
                stats.xruns.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            std::fprintf(stderr, "write: %s\n", audio_error_text(static_cast<int>(w)));
            break;
        }

        stats.blocks.fetch_add(1, std::memory_order_relaxed);
    }

    // Cambio preset: si ri-esegue il processo con -p. Il device viene chiuso
    // prima, cosi' il nuovo processo lo trova libero.
    const int wanted = switch_slot.load();
    if (wanted >= 0 && g_running.load()) {
        const std::string file = slot_file(wanted);
        if (!file.empty()) {
            // Nessun flash del LED all'avvio del preset: la G-Board accendeva
            // la nota uguale all'indice dello slot, che non ha niente a che
            // vedere con i LED degli effetti (note 0-7) e faceva lampeggiare un
            // tasto a caso. I LED vengono riallineati dal processo nuovo.
            write_last_slot(wanted);
#if defined(_WIN32)
            // Su Windows il re-exec cambia il PID (execv lo conserva): il lock
            // va rilasciato PRIMA di creare il figlio, che lo riprende. Per
            // non perdere la corsa contro l'uscita del padre, il figlio ritenta
            // per ~2 s quando NAMZERO_REEXEC=1.
            SetEnvironmentVariableW(L"NAMZERO_SLOT", win_wide(std::to_string(wanted)).c_str());
            SetEnvironmentVariableW(L"NAMZERO_REEXEC", L"1");
            std::printf("slot %d: %s\n", wanted, file.c_str());
            std::fflush(stdout);
            io.close();
            instance_lock.release();
            wchar_t exe[32768] = {0};
            const DWORD exe_len = GetModuleFileNameW(nullptr, exe,
                                                     sizeof(exe) / sizeof(exe[0]));
            if (exe_len > 0 && exe_len < sizeof(exe) / sizeof(exe[0])) {
                // Si esegue il percorso VERO dell'eseguibile, non argv[0]: con
                // un path relativo o uno shortcut il nuovo processo non
                // partirebbe. GetModuleFileNameW e' il /proc/self/exe di
                // Windows e non cambia il nome del processo.
                std::wstring cmd = L"\"" + std::wstring(exe) + L"\" -p \"" +
                                   win_wide(file) + L"\"";
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(exe, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                                   &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    std::fflush(stdout);
                    // exit(0) del padre: il figlio e' gia' partito e il lock e'
                    // suo. ExitProcess evita di far girare i distruttori dei
                    // thread di controllo, che stanno ancora aspettando.
                    ::ExitProcess(0);
                }
                std::fprintf(stderr, "re-exec: CreateProcessW fallita (codice %lu)\n",
                             static_cast<unsigned long>(GetLastError()));
            } else {
                std::fprintf(stderr, "re-exec: percorso dell'eseguibile non leggibile\n");
            }
#else
            setenv("NAMZERO_SLOT", std::to_string(wanted).c_str(), 1);
            std::printf("slot %d: %s\n", wanted, file.c_str());
            std::fflush(stdout);
            io.close();
            char* args[] = {argv[0], const_cast<char*>("-p"), const_cast<char*>(file.c_str()),
                            nullptr};
            // Si esegue il percorso VERO dell'eseguibile, non argv[0]: con
            // un path relativo o un symlink il nuovo processo non partirebbe.
            // Eseguire "/proc/self/exe" cambierebbe il nome del processo in
            // "exe": pgrep/pkill del servizio non lo troverebbero piu'.
#if defined(__APPLE__)
            char raw[4096];
            uint32_t raw_size = sizeof(raw);
            char resolved[PATH_MAX];
            if (_NSGetExecutablePath(raw, &raw_size) == 0 && ::realpath(raw, resolved) != nullptr) {
                execv(resolved, args);
            }
#else
            char real[4096];
            const ssize_t n = ::readlink("/proc/self/exe", real, sizeof(real) - 1);
            if (n > 0) {
                real[n] = '\0';
                execv(real, args);
            }
#endif
            execv(argv[0], args);
            std::perror("execv");
#endif  // _WIN32
        }
    }

    // Se si arriva qui con g_running ancora vero il loop audio e' uscito per un
    // errore (device perso, read/write fallita) oppure il re-exec non e'
    // riuscito. Uscire con 0 farebbe credere a systemd (Restart=on-failure) che
    // va tutto bene: il servizio resterebbe morto. Codice 1 = da riavviare.
    const bool abnormal_stop = g_running.load();
    g_running.store(false);
    stats_stop.store(true);
    tuner_stop.store(true);
    if (stats_thread.joinable()) stats_thread.join();
    if (kb_thread.joinable()) kb_thread.join();
    if (midi_thread.joinable()) midi_thread.join();
    if (ctl_thread.joinable()) ctl_thread.join();
    if (tuner_thread.joinable()) tuner_thread.join();
    for (auto& m : midis) m->close();

    io.close();

    std::printf("\nriepilogo: %" PRIu64 " blocchi, %" PRIu64 " xrun, %" PRIu64
                " drop cattura, %" PRIu64 " buchi uscita\n",
                stats.blocks.load(), stats.xruns.load(),
                stats.ring_over.load(), stats.ring_under.load());
    return abnormal_stop ? 1 : 0;
}
