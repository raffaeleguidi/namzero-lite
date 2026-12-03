// Accende i LED della G-Board uno alla volta, in ordine, con pausa.
//
// Serve a stabilire quale nota corrisponde a quale tasto fisico: e' l'unica
// cosa che il codice non puo' dedurre, perche' dipende da come e' programmata
// la pedaliera. Il motore deriva la nota del LED dal Program Change del tasto
// (un LED per tasto, la nota coincide col PC); se un LED si accende sotto il
// tasto sbagliato, si scopre qui e si corregge con "triggers": {"<azione>":
// {..., "led": <nota>}} in midi.json.
//
// Uso:  ./scripts/led-sweep            (note 0..7, 3 s ciascuna)
//       ./scripts/led-sweep 0 127 3    (intervallo e pausa)
// Solo macOS: usa CoreMIDI. Su Linux si usa "amidi -p hw:V106 -S ...".
#include <CoreMIDI/CoreMIDI.h>
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>
#include <cstdio>
#include <string>
#include <vector>

static std::string nome(MIDIObjectRef o) {
    CFStringRef s = nullptr; std::string n;
    if (MIDIObjectGetStringProperty(o, kMIDIPropertyDisplayName, &s) == noErr && s) {
        char b[256];
        if (CFStringGetCString(s, b, sizeof(b), kCFStringEncodingUTF8)) n = b;
        CFRelease(s);
    }
    return n;
}

int main(int argc, char** argv) {
    const int primo = argc > 1 ? std::atoi(argv[1]) : 0;
    const int ultimo = argc > 2 ? std::atoi(argv[2]) : 7;
    const int pausa = argc > 3 ? std::atoi(argv[3]) : 3;

    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    if (MIDIClientCreate(CFSTR("namzero-led-sweep"), nullptr, nullptr, &client) != noErr) return 1;
    if (MIDIOutputPortCreate(client, CFSTR("out"), &port) != noErr) return 1;

    MIDIEndpointRef dest = 0;
    for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); ++i) {
        MIDIEndpointRef e = MIDIGetDestination(i);
        const std::string n = nome(e);
        std::printf("uscita %u: %s\n", (unsigned)i, n.c_str());
        if (n.find("G_Boar") != std::string::npos) dest = e;
    }
    if (dest == 0) { std::printf("G-Board non trovata fra le uscite\n"); return 1; }

    auto send = [&](int nota, int vel) {
        Byte buf[64];
        auto* list = reinterpret_cast<MIDIPacketList*>(buf);
        MIDIPacket* p = MIDIPacketListInit(list);
        const uint8_t msg[3] = {0x90, static_cast<uint8_t>(nota & 0x7F),
                                static_cast<uint8_t>(vel & 0x7F)};
        if (MIDIPacketListAdd(list, sizeof(buf), p, 0, 3, msg) != nullptr) MIDISend(port, dest, list);
    };

    // Spengo tutto prima, cosi' si parte da uno stato noto.
    for (int n = primo; n <= ultimo; ++n) send(n, 0);
    usleep(500000);

    for (int n = primo; n <= ultimo; ++n) {
        send(n, 127);
        std::printf("ACCESO nota %d\n", n);
        std::fflush(stdout);
        sleep(pausa);
        send(n, 0);
        std::printf("spento nota %d\n", n);
        std::fflush(stdout);
        usleep(400000);
    }
    MIDIPortDispose(port);
    MIDIClientDispose(client);
    return 0;
}
