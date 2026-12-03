#include "control/midi.h"

#include <cstdlib>
#include <ctime>

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

namespace namzero {

std::string list_midi_devices_json() {
    // snd_device_name_hint enumera i dispositivi ALSA per interfaccia: con
    // "rawmidi" si ottengono le porte MIDI, e il hint IOID dice se la porta e'
    // di ingresso o di uscita ("Input"/"Output"). Un pedale USB compare
    // tipicamente come due voci (una per verso) sullo stesso CARD/DEV.
    std::vector<std::string> sources;
    std::vector<std::string> destinations;

    void** hints = nullptr;
    if (snd_device_name_hint(-1, "rawmidi", &hints) == 0 && hints != nullptr) {
        for (void** h = hints; *h != nullptr; ++h) {
            char* name = snd_device_name_get_hint(*h, "NAME");
            char* ioid = snd_device_name_get_hint(*h, "IOID");
            if (name != nullptr) {
                const std::string n(name);
                // Le voci "null"/"default" non sono porte reali.
                const bool reale = n != "null" && n != "default" && !n.empty();
                if (reale) {
                    if (ioid == nullptr) {
                        // Senza IOID la porta fa entrambi i versi.
                        sources.push_back(n);
                        destinations.push_back(n);
                    } else if (std::strcmp(ioid, "Input") == 0) {
                        sources.push_back(n);
                    } else if (std::strcmp(ioid, "Output") == 0) {
                        destinations.push_back(n);
                    }
                }
            }
            if (name != nullptr) free(name);
            if (ioid != nullptr) free(ioid);
        }
        snd_device_name_free_hint(hints);
    }

    auto array = [](const std::vector<std::string>& v) {
        std::string out = "[";
        for (std::size_t i = 0; i < v.size(); ++i) {
            if (i > 0) out += ",";
            out += "\"" + v[i] + "\"";
        }
        out += "]";
        return out;
    };
    return "{\"sources\":" + array(sources) + ",\"destinations\":" + array(destinations) + "}";
}

MidiInput::~MidiInput() { close(); }

bool MidiInput::open(const std::string& device, std::string& err) {
    close();
    int rc = snd_rawmidi_open(&in_, nullptr, device.c_str(), SND_RAWMIDI_NONBLOCK);
    if (rc < 0) {
        err = std::string("midi ") + device + ": " + snd_strerror(rc);
        in_ = nullptr;
        return false;
    }
    buf_.resize(256);
    parser_.reset();
    return true;
}

void MidiInput::close() {
    if (in_ != nullptr) {
        snd_rawmidi_close(in_);
        in_ = nullptr;
    }
}

void MidiInput::poll(int timeout_ms, std::vector<MidiEvent>& out) {
    if (in_ == nullptr) return;

    bool got_any = false;
    for (;;) {
        const ssize_t n = snd_rawmidi_read(in_, buf_.data(), buf_.size());
        if (n > 0) {
            got_any = true;
            parser_.feed(buf_.data(), static_cast<std::size_t>(n), out);
            continue;
        }
        break;  // -EAGAIN o errore: si torna al chiamante
    }

    if (!got_any && timeout_ms > 0) {
        // Il rawmidi in non-blocking non offre un poll() portabile qui: si
        // dorme 2 ms, irrilevante rispetto alla granularita' dei comandi.
        timespec ts{};
        ts.tv_sec = 0;
        ts.tv_nsec = 2000000L;
        nanosleep(&ts, nullptr);
    }
}

}  // namespace namzero
