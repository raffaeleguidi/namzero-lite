#pragma once

#include <CoreMIDI/CoreMIDI.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "control/midi_parser.h"

namespace namzero {

// MIDI su CoreMIDI, con la stessa interfaccia dei corrispondenti ALSA
// (control/midi.h e control/midi_output.h). main.cpp include l'uno o l'altro
// in base alla piattaforma e non cambia una riga.
//
// Nota che vale la pena: qui il bridge BLE non serve. CoreMIDI vede i device
// BLE MIDI in modo nativo, quindi il Chocolate (o qualunque altra cosa) compare
// come sorgente esattamente come l'XTONE via USB. Un pezzo in meno da
// manutenere, non uno in piu'.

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
    bool is_open() const { return port_ != 0; }

    void poll(int timeout_ms, std::vector<MidiEvent>& out);

private:
    static void read_proc(const MIDIPacketList* list, void* ref, void* conn);

    MIDIClientRef client_ = 0;
    MIDIPortRef port_ = 0;
    MIDIEndpointRef source_ = 0;
    MidiParser parser_;
    std::mutex mu_;
    std::deque<MidiEvent> queue_;
    std::vector<uint8_t> scratch_;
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
    bool is_open() const { return port_ != 0; }

    void send_note(uint8_t channel, uint8_t note, uint8_t velocity);

private:
    MIDIClientRef client_ = 0;
    MIDIPortRef port_ = 0;
    MIDIEndpointRef dest_ = 0;
};

// Elenco dei device MIDI visti dal sistema, in JSON. Lo consuma la web UI
// (Impostazioni > MIDI): qui il nome E' l'identificativo con cui si apre il
// device, quindi e' l'unica lista che serve compilare a mano.
std::string list_midi_devices_json();

}  // namespace namzero
