#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "control/midi_parser.h"

namespace namzero {

// MIDI su WinMM, con la stessa interfaccia dei corrispondenti ALSA
// (control/midi.h e control/midi_output.h) e di CoreMIDI (control/coremidi.h):
// main.cpp include l'uno o l'altro in base alla piattaforma e non cambia una
// riga.
//
// Il nome del device e' quello che WinMM riporta (`XTONE MIDI 1`): la stessa
// specie di stringa che l'utente scrive gia' oggi su macOS, quindi midi.json
// non cambia formato. Un nome in stile ALSA ("hw:XTONE") non corrisponde e
// l'errore lo dice, elencando i nomi veri.
class MidiInput {
public:
    MidiInput() = default;
    ~MidiInput();

    MidiInput(const MidiInput&) = delete;
    MidiInput& operator=(const MidiInput&) = delete;

    // device: nome (anche parziale, senza distinzione di maiuscole) oppure
    // "default"/vuoto per la prima sorgente disponibile.
    bool open(const std::string& device, std::string& err);
    void close();
    bool is_open() const { return handle_ != nullptr; }

    void poll(int timeout_ms, std::vector<MidiEvent>& out);

private:
    // Callback di WinMM: arriva su un thread di sistema, quindi il parser e la
    // coda stanno sotto mu_. HMIDIIN e' void* per non mettere <windows.h>
    // nell'header (lo includono solo main.cpp e questo .cpp).
    static void __stdcall on_bytes(void* hmi, unsigned msg, std::uintptr_t inst,
                                   std::uintptr_t param1, std::uintptr_t param2);

    void* handle_ = nullptr;
    MidiParser parser_;
    std::mutex mu_;
    std::deque<MidiEvent> queue_;
};

// Uscita MIDI: serve ai LED del G-Board (Note On canale 1, note 0-7,
// velocity 127 = acceso / 0 = spento).
class MidiOutput {
public:
    MidiOutput() = default;
    ~MidiOutput();

    MidiOutput(const MidiOutput&) = delete;
    MidiOutput& operator=(const MidiOutput&) = delete;

    bool open(const std::string& device, std::string& err);
    void close();
    bool is_open() const { return handle_ != nullptr; }

    void send_note(std::uint8_t channel, std::uint8_t note, std::uint8_t velocity);

private:
    void* handle_ = nullptr;
};

// Elenco dei device MIDI visti da WinMM, in JSON (sources = ingressi,
// destinations = uscite). Stessa forma del corrispettivo CoreMIDI: la web UI
// non sa da che piattaforma arriva.
std::string list_midi_devices_json();

}  // namespace namzero
