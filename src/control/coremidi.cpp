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

// Nome che corrisponde a un endpoint reale, oppure 0.
//
// Regola deliberata: un nome che non corrisponde NON viene interpretato come
// "prendi il primo disponibile". Faceva comodo per una config nata su Linux
// (dove i device si chiamano hw:XTONE), ma su un Mac con piu' di un device
// significa collegarsi a quello sbagliato: e' esattamente quello che capitava
// con la G-Board, dove hw:XTONE e hw:V106 finivano entrambi sulla prima
// sorgente, cioe' una tastiera. Meglio un errore che elenca i nomi veri.
//
// Unica eccezione: se il sistema espone UN SOLO endpoint non c'e' ambiguita',
// quindi si usa quello e la configurazione eredita dal Pi funziona lo stesso.
MIDIEndpointRef find_endpoint(bool sources, const std::string& want, std::string& available) {
    const ItemCount n = sources ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    const bool any = want.empty() || want == "default";
    const std::string needle = lower(want);
    MIDIEndpointRef first = 0;
    MIDIEndpointRef partial = 0;
    for (ItemCount i = 0; i < n; ++i) {
        MIDIEndpointRef ep = sources ? MIDIGetSource(i) : MIDIGetDestination(i);
        if (ep == 0) continue;
        const std::string name = endpoint_name(ep);
        if (name.empty()) continue;
        if (!available.empty()) available += ", ";
        available += "\"" + name + "\"";
        if (first == 0) first = ep;
        if (any) continue;
        if (name == want) return ep;                    // esatta: vince subito
        if (partial == 0 && lower(name).find(needle) != std::string::npos) partial = ep;
    }
    if (any) return first;
    if (partial != 0) return partial;
    // Nessuna corrispondenza: un solo endpoint = nessuna scelta da sbagliare.
    if (n == 1 && first != 0) return first;
    return 0;
}

}  // namespace

// ── elenco device ─────────────────────────────────────────────────────────

std::string list_midi_devices_json() {
    auto raccogli = [](bool sources) {
        const ItemCount n = sources ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
        std::string out = "[";
        for (ItemCount i = 0; i < n; ++i) {
            MIDIEndpointRef ep = sources ? MIDIGetSource(i) : MIDIGetDestination(i);
            if (ep == 0) continue;
            const std::string name = endpoint_name(ep);
            if (name.empty()) continue;
            if (out.size() > 1) out += ",";
            out += "\"" + name + "\"";
        }
        out += "]";
        return out;
    };
    return "{\"sources\":" + raccogli(true) + ",\"destinations\":" + raccogli(false) + "}";
}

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
        const bool alsa_style = device.rfind("hw:", 0) == 0 || device.rfind("plughw:", 0) == 0;
        err = "nessuna sorgente MIDI che corrisponda a \"" + device + "\"" +
              (alsa_style ? " (nome in stile ALSA: su macOS va scritto il nome del device)" : "") +
              (available.empty() ? std::string(", nessuna disponibile")
                                 : ", disponibili: " + available);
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
        err = "nessuna destinazione MIDI che corrisponda a \"" + device + "\"" +
              (available.empty() ? std::string(", nessuna disponibile")
                                 : ", disponibili: " + available);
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
