#include "control/winmm_midi.h"

#if !defined(_WIN32)
#error "winmm_midi.cpp e' il backend MIDI Windows: non compilarlo altrove"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace namzero {
namespace {

std::string wide_to_utf8(const wchar_t* s) {
    if (s == nullptr || *s == L'\0') return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], n, nullptr, nullptr);
    return out;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string mm_error_text(MMRESULT rc) {
    wchar_t buf[256] = {0};
    // mingw non ha la mmGetErrorTextW generica; quella MIDI traduce anche
    // i codici MMSYSERR_* comuni ai due versi.
    if (midiInGetErrorTextW(rc, buf, sizeof(buf) / sizeof(buf[0])) != MMSYSERR_NOERROR) {
        char hex[32];
        std::snprintf(hex, sizeof(hex), "%u", static_cast<unsigned>(rc));
        return hex;
    }
    std::string out = wide_to_utf8(buf);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out.empty() ? std::to_string(static_cast<unsigned>(rc)) : out;
}

struct NamedDevice {
    unsigned index = 0;
    std::string name;
};

std::vector<NamedDevice> list_devices(bool inputs) {
    std::vector<NamedDevice> out;
    const UINT n = inputs ? midiInGetNumDevs() : midiOutGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        NamedDevice d;
        d.index = i;
        if (inputs) {
            MIDIINCAPSW caps{};
            if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
                d.name = wide_to_utf8(caps.szPname);
            }
        } else {
            MIDIOUTCAPSW caps{};
            if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
                d.name = wide_to_utf8(caps.szPname);
            }
        }
        if (d.name.empty()) continue;
        out.push_back(std::move(d));
    }
    return out;
}

// Corrispondenza per nome, con la stessa regola di CoreMIDI: esatta, poi
// sottostringa, e un nome che non corrisponde NON vale "prendi il primo" a
// meno che non ci sia UN SOLO device (li' non c'e' ambiguita'). Su un portatile
// con un altro controller collegato, "primo disponibile" significa il pedalino
// sbagliato.
bool find_device(const std::vector<NamedDevice>& all, const std::string& want, unsigned& index,
                 std::string& available) {
    available.clear();
    for (const auto& d : all) {
        if (!available.empty()) available += ", ";
        available += "\"" + d.name + "\"";
    }
    if (all.empty()) return false;

    if (want.empty() || want == "default") {
        index = all.front().index;
        return true;
    }
    const std::string needle = lower_ascii(want);
    const NamedDevice* partial = nullptr;
    for (const auto& d : all) {
        if (d.name == want) {
            index = d.index;
            return true;
        }
        if (partial == nullptr && lower_ascii(d.name).find(needle) != std::string::npos) {
            partial = &d;
        }
    }
    if (partial != nullptr) {
        index = partial->index;
        return true;
    }
    if (all.size() == 1) {
        index = all.front().index;
        return true;
    }
    return false;
}

std::string array_json(const std::vector<NamedDevice>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ",";
        out += "\"" + v[i].name + "\"";
    }
    out += "]";
    return out;
}

// Un messaggio WinMM arriva impacchettato in un DWORD: status nel byte basso,
// poi i dati. Il parser lavora a byte e completa i messaggi.
std::size_t unpack_message(std::uintptr_t packed, std::uint8_t bytes[3]) {
    const auto status = static_cast<std::uint8_t>(packed & 0xFF);
    bytes[0] = status;
    const std::uint8_t type = status & 0xF0;
    if (type >= 0xF0) return 1;   // system: non arriva da MIM_DATA come 3 byte
    bytes[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFF);
    if (type == 0xC0 || type == 0xD0) return 2;
    bytes[2] = static_cast<std::uint8_t>((packed >> 16) & 0xFF);
    return 3;
}

}  // namespace

// ── elenco device ─────────────────────────────────────────────────────────

std::string list_midi_devices_json() {
    const auto sources = list_devices(true);
    const auto destinations = list_devices(false);
    return "{\"sources\":" + array_json(sources) +
           ",\"destinations\":" + array_json(destinations) + "}";
}

// ── ingresso ──────────────────────────────────────────────────────────────

MidiInput::~MidiInput() { close(); }

void __stdcall MidiInput::on_bytes(void*, unsigned msg, std::uintptr_t inst,
                                   std::uintptr_t param1, std::uintptr_t) {
    if (msg != MIM_DATA) return;
    auto* self = reinterpret_cast<MidiInput*>(inst);
    if (self == nullptr) return;

    std::uint8_t bytes[3] = {0, 0, 0};
    const std::size_t n = unpack_message(param1, bytes);
    std::vector<MidiEvent> events;
    {
        // Il parser non e' thread-safe e questa callback arriva da un thread
        // di sistema: si tiene il lock anche qui, non solo sulla coda.
        std::lock_guard<std::mutex> lock(self->mu_);
        self->parser_.feed(bytes, n, events);
        // Un controller che scarica troppi eventi in un colpo non deve far
        // crescere la coda senza limite: si tiene il piu' recente.
        constexpr std::size_t kMaxQueued = 1024;
        for (auto& e : events) {
            if (self->queue_.size() >= kMaxQueued) self->queue_.pop_front();
            self->queue_.push_back(e);
        }
    }
}

bool MidiInput::open(const std::string& device, std::string& err) {
    close();

    const auto all = list_devices(true);
    unsigned index = 0;
    std::string available;
    if (!find_device(all, device, index, available)) {
        const bool alsa_style = device.rfind("hw:", 0) == 0 || device.rfind("plughw:", 0) == 0;
        err = "nessuna sorgente MIDI che corrisponda a \"" + device + "\"" +
              (alsa_style ? " (nome in stile ALSA: su Windows va scritto il nome WinMM del device)"
                          : "") +
              (available.empty() ? std::string(", nessuna disponibile")
                                 : ", disponibili: " + available);
        return false;
    }

    HMIDIIN h = nullptr;
    const MMRESULT rc = midiInOpen(&h, index, reinterpret_cast<DWORD_PTR>(&MidiInput::on_bytes),
                                   reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION);
    if (rc != MMSYSERR_NOERROR || h == nullptr) {
        err = "WinMM: apertura di \"" + device + "\" non riuscita (" + mm_error_text(rc) + ")";
        return false;
    }
    const MMRESULT start = midiInStart(h);
    if (start != MMSYSERR_NOERROR) {
        err = "WinMM: avvio di \"" + device + "\" non riuscito (" + mm_error_text(start) + ")";
        midiInClose(h);
        return false;
    }
    handle_ = h;
    {
        std::lock_guard<std::mutex> lock(mu_);
        parser_.reset();
        queue_.clear();
    }
    return true;
}

void MidiInput::close() {
    if (handle_ != nullptr) {
        auto* h = static_cast<HMIDIIN>(handle_);
        midiInStop(h);
        midiInReset(h);
        midiInClose(h);
        handle_ = nullptr;
    }
    std::lock_guard<std::mutex> lock(mu_);
    queue_.clear();
}

void MidiInput::poll(int timeout_ms, std::vector<MidiEvent>& out) {
    if (handle_ == nullptr) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        while (!queue_.empty()) {
            out.push_back(queue_.front());
            queue_.pop_front();
        }
    }
    if (out.empty() && timeout_ms > 0) {
        // Stessa scelta di midi.cpp e coremidi.cpp: i comandi arrivano a mano
        // e 2 ms non si sentono.
        Sleep(2);
    }
}

// ── uscita ────────────────────────────────────────────────────────────────

MidiOutput::~MidiOutput() { close(); }

bool MidiOutput::open(const std::string& device, std::string& err) {
    close();

    const auto all = list_devices(false);
    unsigned index = 0;
    std::string available;
    if (!find_device(all, device, index, available)) {
        err = "nessuna destinazione MIDI che corrisponda a \"" + device + "\"" +
              (available.empty() ? std::string(", nessuna disponibile")
                                 : ", disponibili: " + available);
        return false;
    }

    HMIDIOUT h = nullptr;
    const MMRESULT rc = midiOutOpen(&h, index, 0, 0, CALLBACK_NULL);
    if (rc != MMSYSERR_NOERROR || h == nullptr) {
        err = "WinMM: apertura di \"" + device + "\" non riuscita (" + mm_error_text(rc) + ")";
        return false;
    }
    handle_ = h;
    return true;
}

void MidiOutput::close() {
    if (handle_ != nullptr) {
        // midiOutReset scarica i messaggi in sospeso: senza, chiudere con un
        // Note On appeso lascia il LED acceso fino al prossimo device.
        auto* h = static_cast<HMIDIOUT>(handle_);
        midiOutReset(h);
        midiOutClose(h);
        handle_ = nullptr;
    }
}

void MidiOutput::send_note(std::uint8_t channel, std::uint8_t note, std::uint8_t velocity) {
    if (handle_ == nullptr) return;
    const DWORD msg = static_cast<DWORD>(0x90 | (channel & 0x0F)) |
                      (static_cast<DWORD>(note & 0x7F) << 8) |
                      (static_cast<DWORD>(velocity & 0x7F) << 16);
    // Non bloccante: se il G-Board sparisce a meta' sessione la scrittura
    // fallisce e basta, senza fermare il thread di controllo (come in ALSA).
    midiOutShortMsg(static_cast<HMIDIOUT>(handle_), msg);
}

}  // namespace namzero
