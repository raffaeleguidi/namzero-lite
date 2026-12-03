#pragma once

#include <string>

#include "audio/audio_defaults.h"

namespace namzero {

// Parametri con cui si apre l'interfaccia audio. Sta in un header a parte
// perche' e' l'unica cosa che i backend (ALSA, CoreAudio) hanno in comune:
// cosi' coreaudio_io.h non deve includere <alsa/asoundlib.h>.
struct AudioConfig {
    std::string device = "hw:XTONE";
    unsigned rate = kAudioRate;
    unsigned period_frames = 64;
    unsigned periods = 3;
    // Canale di cattura (0 = L, 1 = R) che il chiamante usa come ingresso.
    // Il backend apre comunque 2 canali: la selezione avviene nel loop audio.
    unsigned input = 0;
    // Uscita (0 = stereo L/R, 1 = mono sul canale 1, 2 = mono sul canale 2).
    // Il mix mono (L+R)/2 viene fatto dal chiamante nel loop di playback.
    unsigned output = 0;
};

}  // namespace namzero
