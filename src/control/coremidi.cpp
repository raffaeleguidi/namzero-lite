#include "control/coremidi.h"

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstring>

namespace namzero {
namespace {

std::string cf_to_std(CFStringRef s) {
    if (s == nullptr) return "";
    char buf[512];
    if (!CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8)) return "";
    return buf;
}

std::string endpoint_name(MIDIEndpointRef ep) {
    CFStringRef ref = nullptr;
    if (MIDIObjectGetStringProperty(ep, kMIDIPropertyDisplayName, &ref) != noErr || ref == nullptr) {
        if (MIDIObjectGetStringProperty(ep, kMIDIPropertyName, &ref) != noErr) return "";
    }
    std::string name = cf_to_std(ref);
    if (ref) CFRelease(ref);
    return name;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Prima sorgente/destinazione che corrisponde. "default"/vuoto prende la
// prima disponibile: su macOS la scelta di quale device usare la fa gia' il
// sistema, e pretending di indovinare meglio sarebbe solo fragile.
MIDIEndpointRef find_endpoint(bool sources, const std::string& want, std::string& available) {
    const ItemCount n = sources ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    // I nomi in stile ALSA ("hw:XTONE", "plughw:...") qui non esistono, ma sono
    // quelli scritti in un presets.json o in un midi.json arrivato da Linux:
    // trattarli come "il primo disponibile" evita che una configurazione nata
    // sul Pi resti senza MIDI sul Mac.
    const bool alsa_style = want.rfind("hw:", 0) == 0 || want.rfind("plughw:", 0) == 0;
    const bool any = want.empty() || want == "default" || alsa_style;
    const std::string needle = lower(want);
    MIDIEndpointRef partial = 0;
    for (ItemCount i = 0; i < n; ++i) {
        MIDIEndpointRef ep = sources ? MIDIGetSource(i) : MIDIGetDestination(i);
        if (ep == 0) continue;
        const std::string name = endpoint_name(ep);
        if (name.empty()) continue;
        if (!available.empty()) available += ", ";
        available += "\"" + name + "\"";
        if (any && partial == 0) partial = ep;          // prima disponibile
        if (!any && name == want) return ep;            // esatta: vince
        if (!any && partial == 0 && lower(name).find(needle) != std::string::npos) partial = ep;
    }
    return partial;
}

}  // namespace

// ── ingresso ──────────────────────────────────────────────────────────────

MidiInput::~MidiInput() { close(); }

void MidiInput::read_proc(const MIDIPacketList* list, void* ref, void*) {
    auto* self = static_cast<MidiInput*>(ref);
    std::vector<MidiEvent> events;
    const MIDIPacket* packet = &list->packet[0];
    for (UInt32 i = 0; i < list->numPackets; ++i) {
        self->parser_.feed(packet->data, packet->length, events);
        packet = MIDIPacketNext(packet);
    }
    if (events.empty()) return;
    std::lock_guard<std::mutex> lock(self->mu_);
    // Un controller che scarica troppi eventi in un colpo non deve far
    // crescere la coda senza limite: si tiene il piu' recente.
    constexpr std::size_t kMaxQueued = 1024;
    for (auto& e : events) {
        if (self->queue_.size() >= kMaxQueued) self->queue_.pop_front();
        self->queue_.push_back(e);
    }
}

bool MidiInput::open(const std::string& device, std::string& err) {
    close();

    // Un client senza notify proc: qui non interessa sapere quando i device
    // cambiano, il motore usa quello che ha trovato all'avvio (come in ALSA).
    OSStatus rc = MIDIClientCreate(CFSTR("namzero-lite"), nullptr, nullptr, &client_);
    if (rc != noErr) {
        err = "CoreMIDI: creazione del client non riuscita (" + std::to_string(rc) + ")";
        return false;
    }
    rc = MIDIInputPortCreate(client_, CFSTR("namzero-in"), &MidiInput::read_proc, this, &port_);
    if (rc != noErr) {
        err = "CoreMIDI: porta di ingresso non creata (" + std::to_string(rc) + ")";
        close();
        return false;
    }

    std::string available;
    source_ = find_endpoint(true, device, available);
    if (source_ == 0) {
        err = "nessuna sorgente MIDI" +
              (available.empty() ? std::string(" disponibile") : " (disponibili: " + available + ")");
        close();
        return false;
    }
    rc = MIDIPortConnectSource(port_, source_, nullptr);
    if (rc != noErr) {
        err = "CoreMIDI: connessione alla sorgente non riuscita (" + std::to_string(rc) + ")";
        close();
        return false;
    }
    parser_.reset();
    return true;
}

void MidiInput::close() {
    if (port_ != 0) {
        if (source_ != 0) MIDIPortDisconnectSource(port_, source_);
        MIDIPortDispose(port_);
        port_ = 0;
    }
    if (client_ != 0) {
        MIDIClientDispose(client_);
        client_ = 0;
    }
    source_ = 0;
    std::lock_guard<std::mutex> lock(mu_);
    queue_.clear();
}

void MidiInput::poll(int timeout_ms, std::vector<MidiEvent>& out) {
    if (port_ == 0) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        while (!queue_.empty()) {
            out.push_back(queue_.front());
            queue_.pop_front();
        }
    }
    if (out.empty() && timeout_ms > 0) {
        // Stessa scelta di midi.cpp: non serve un'attesa precisa, i comandi
        // arrivano a mano e 2 ms non si sentono.
        timespec ts{};
        ts.tv_sec = 0;
        ts.tv_nsec = 2000000L;
        nanosleep(&ts, nullptr);
    }
}

// ── uscita ────────────────────────────────────────────────────────────────

MidiOutput::~MidiOutput() { close(); }

bool MidiOutput::open(const std::string& device, std::string& err) {
    close();

    OSStatus rc = MIDIClientCreate(CFSTR("namzero-lite-out"), nullptr, nullptr, &client_);
    if (rc != noErr) {
        err = "CoreMIDI: creazione del client non riuscita (" + std::to_string(rc) + ")";
        return false;
    }
    rc = MIDIOutputPortCreate(client_, CFSTR("namzero-out"), &port_);
    if (rc != noErr) {
        err = "CoreMIDI: porta di uscita non creata (" + std::to_string(rc) + ")";
        close();
        return false;
    }
    std::string available;
    dest_ = find_endpoint(false, device, available);
    if (dest_ == 0) {
        err = "nessuna destinazione MIDI" +
              (available.empty() ? std::string(" disponibile") : " (disponibili: " + available + ")");
        close();
        return false;
    }
    return true;
}

void MidiOutput::close() {
    if (port_ != 0) {
        MIDIPortDispose(port_);
        port_ = 0;
    }
    if (client_ != 0) {
        MIDIClientDispose(client_);
        client_ = 0;
    }
    dest_ = 0;
}

void MidiOutput::send_note(uint8_t channel, uint8_t note, uint8_t velocity) {
    if (port_ == 0 || dest_ == 0) return;
    // PacketList di un solo messaggio da 3 byte: nessuna allocazione, si
    // costruisce sullo stack. Se il device e' sparito MIDISend fallisce e
    // basta, senza fermare il thread di controllo (come in ALSA).
    Byte buffer[64];
    auto* list = reinterpret_cast<MIDIPacketList*>(buffer);
    MIDIPacket* packet = MIDIPacketListInit(list);
    const Byte msg[3] = {static_cast<Byte>(0x90 | (channel & 0x0F)),
                         static_cast<Byte>(note & 0x7F), static_cast<Byte>(velocity & 0x7F)};
    if (MIDIPacketListAdd(list, sizeof(buffer), packet, 0, sizeof(msg), msg) == nullptr) return;
    MIDISend(port_, dest_, list);
}

}  // namespace namzero
