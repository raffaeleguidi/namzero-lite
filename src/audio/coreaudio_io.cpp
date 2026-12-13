#include "audio/coreaudio_io.h"

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <vector>

namespace namzero {
namespace {

constexpr unsigned kChannels = 2;

// Stessa scala di main.cpp: i livelli fra Linux e macOS devono coincidere.
constexpr float kIntToFloat = 1.0f / 2147483648.0f;
constexpr float kFloatToInt = 2147483520.0f;

// Attesa di un periodo: se il device non consegna nulla per questo tempo si
// ricontrolla lo stato invece di restare appesi per sempre.
constexpr long kWaitMs = 100;

std::string cf_to_std(CFStringRef s) {
    if (s == nullptr) return "";
    char buf[512];
    if (!CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8)) return "";
    return buf;
}

std::string fourcc(UInt32 id) {
    char c[5] = {static_cast<char>((id >> 24) & 0xff), static_cast<char>((id >> 16) & 0xff),
                 static_cast<char>((id >> 8) & 0xff), static_cast<char>(id & 0xff), 0};
    return c;
}

std::string describe_format(const AudioStreamBasicDescription& f) {
    std::string s;
    if (f.mFormatID == kAudioFormatLinearPCM) {
        s = (f.mFormatFlags & kAudioFormatFlagIsFloat) ? "float" : "int";
        s += std::to_string(f.mBitsPerChannel);
    } else {
        s = fourcc(f.mFormatID);
    }
    s += " " + std::to_string(f.mChannelsPerFrame) + "ch " +
         std::to_string(static_cast<unsigned>(f.mSampleRate)) + "Hz";
    if (f.mFormatFlags & kAudioFormatFlagIsNonInterleaved) s += " non-interleaved";
    return s;
}

mach_timespec_t wait_ts(long ms) {
    mach_timespec_t ts{};
    ts.tv_sec = static_cast<unsigned>(ms / 1000);
    ts.tv_nsec = static_cast<clock_res_t>((ms % 1000) * 1000000L);
    return ts;
}

AudioObjectPropertyAddress addr(AudioObjectPropertySelector sel,
                                AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return AudioObjectPropertyAddress{sel, scope, kAudioObjectPropertyElementMain};
}

// Canali fisici di uno scope: 0 se lo scope non esiste (device solo-ingresso
// o solo-uscita).
unsigned channel_count(AudioDeviceID dev, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size == 0) return 0;
    std::vector<char> storage(size);
    auto* list = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, list) != noErr) return 0;
    unsigned total = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) total += list->mBuffers[i].mNumberChannels;
    return total;
}

}  // namespace

// ── elenco device ─────────────────────────────────────────────────────────

std::string list_devices_json() {
    AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr)
        return "[]";
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data());

    AudioObjectPropertyAddress da = addr(kAudioHardwarePropertyDefaultOutputDevice);
    AudioDeviceID def = kAudioObjectUnknown;
    UInt32 dsize = sizeof(def);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &da, 0, nullptr, &dsize, &def);

    std::string out = "[";
    for (AudioDeviceID id : ids) {
        const unsigned ins = channel_count(id, kAudioObjectPropertyScopeInput);
        const unsigned outs = channel_count(id, kAudioObjectPropertyScopeOutput);
        // Solo i device che possono fare duplex: gli altri non sono
        // selezionabili e mostrarli confonderebbe soltanto.
        if (ins == 0 || outs == 0) continue;

        AudioObjectPropertyAddress na = addr(kAudioObjectPropertyName);
        CFStringRef ref = nullptr;
        UInt32 nsize = sizeof(ref);
        std::string name;
        if (AudioObjectGetPropertyData(id, &na, 0, nullptr, &nsize, &ref) == noErr && ref) {
            name = cf_to_std(ref);
            CFRelease(ref);
        }
        if (name.empty()) continue;

        AudioObjectPropertyAddress ra = addr(kAudioDevicePropertyNominalSampleRate);
        Float64 rate = 0;
        UInt32 rsize = sizeof(rate);
        AudioObjectGetPropertyData(id, &ra, 0, nullptr, &rsize, &rate);

        if (out.size() > 1) out += ",";
        out += "{\"name\":\"" + name + "\",\"in\":" + std::to_string(ins) +
               ",\"out\":" + std::to_string(outs) +
               ",\"rate\":" + std::to_string(static_cast<unsigned>(rate)) +
               ",\"default\":" + (id == def ? "true" : "false") + "}";
    }
    out += "]";
    return out;
}

// ── ciclo di vita ─────────────────────────────────────────────────────────

CoreAudioDuplex::~CoreAudioDuplex() { close(); }

void CoreAudioDuplex::clear() {
    running_.store(false, std::memory_order_release);
    primed_read_ = false;  // riapertura: il primo read riallinea di nuovo
    if (proc_ != nullptr) {
        AudioDeviceStop(dev_id_, proc_);
        AudioDeviceDestroyIOProcID(dev_id_, proc_);
        proc_ = nullptr;
    }
    if (in_sem_ != MACH_PORT_NULL) {
        semaphore_destroy(mach_task_self(), in_sem_);
        in_sem_ = MACH_PORT_NULL;
    }
    if (out_sem_ != MACH_PORT_NULL) {
        semaphore_destroy(mach_task_self(), out_sem_);
        out_sem_ = MACH_PORT_NULL;
    }
    dev_id_ = kAudioObjectUnknown;
    frames_seen_ = 0;   // il prossimo open riparte col warmup
    in_ring_.reset(0);
    out_ring_.reset(0);
    in_scratch_.clear();
    out_scratch_.clear();
}

void CoreAudioDuplex::close() {
    stopping_.store(true, std::memory_order_release);
    clear();
    stopping_.store(false, std::memory_order_release);
    rate_ = 0;
    period_frames_ = 0;
    periods_ = 0;
    buffer_frames_ = 0;
    bytes_per_frame_ = 0;
    device_channels_ = 2;
    format_ = AudioStreamBasicDescription{};
}

void CoreAudioDuplex::configure_offline(unsigned rate, unsigned period_frames, unsigned periods,
                                        unsigned input, unsigned output) {
    close();
    rate_ = rate;
    period_frames_ = period_frames;
    periods_ = periods;
    buffer_frames_ = period_frames * periods;
    input_ = clamp_audio_input(input);
    output_ = clamp_audio_output(output);
}

// ── dispositivo ───────────────────────────────────────────────────────────

bool CoreAudioDuplex::resolve_device(const std::string& want, AudioDeviceID& out,
                                     std::string& err) {
    // "default" e stringa vuota: il device di uscita di sistema. E' la scelta
    // che l'utente ha gia' fatto in Preferenze di Sistema, quindi non c'e'
    // motivo di indovinare un altro.
    if (want.empty() || want == "default") {
        AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDefaultOutputDevice);
        AudioDeviceID dev = kAudioObjectUnknown;
        UInt32 size = sizeof(dev);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, &dev) !=
                noErr ||
            dev == kAudioObjectUnknown) {
            err = "nessun device audio di uscita predefinito";
            return false;
        }
        out = dev;
        return true;
    }

    AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr) {
        err = "enumerazione dei device non riuscita";
        return false;
    }
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data());

    std::string needle = want;
    std::transform(needle.begin(), needle.end(), needle.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    AudioDeviceID partial = kAudioObjectUnknown;
    std::string available;
    for (AudioDeviceID id : ids) {
        AudioObjectPropertyAddress na = addr(kAudioObjectPropertyName);
        CFStringRef ref = nullptr;
        UInt32 nsize = sizeof(ref);
        std::string name;
        if (AudioObjectGetPropertyData(id, &na, 0, nullptr, &nsize, &ref) == noErr && ref) {
            name = cf_to_std(ref);
            CFRelease(ref);
        }
        if (name.empty()) continue;
        if (!available.empty()) available += ", ";
        available += name;
        if (name == want) {   // corrispondenza esatta: vince sempre
            out = id;
            return true;
        }
        std::string lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // Altrimenti il primo che contiene la stringa: "Scarlett" trova
        // "Scarlett Solo USB" senza obbligare a scrivere il nome intero.
        if (partial == kAudioObjectUnknown && lower.find(needle) != std::string::npos) partial = id;
    }
    if (partial != kAudioObjectUnknown) {
        out = partial;
        return true;
    }
    err = "device \"" + want + "\" non trovato (disponibili: " + available + ")";
    return false;
}

bool CoreAudioDuplex::ensure_format(std::string& err) {
    // Il motore lavora su 2 canali interleaved: se il device ne espone di
    // piu' si usano i primi due, se ne espone di meno non c'e' niente da fare.
    for (AudioObjectPropertyScope scope :
         {kAudioObjectPropertyScopeInput, kAudioObjectPropertyScopeOutput}) {
        AudioObjectPropertyAddress a = addr(kAudioDevicePropertyStreamFormat, scope);
        AudioStreamBasicDescription f{};
        UInt32 size = sizeof(f);
        if (AudioObjectGetPropertyData(dev_id_, &a, 0, nullptr, &size, &f) != noErr) {
            err = std::string(scope == kAudioObjectPropertyScopeInput ? "ingresso" : "uscita") +
                  ": formato non leggibile";
            return false;
        }
        const bool usable = f.mFormatID == kAudioFormatLinearPCM &&
                            (f.mFormatFlags & kAudioFormatFlagIsFloat) != 0 &&
                            f.mBitsPerChannel == 32 &&
                            (f.mFormatFlags & kAudioFormatFlagIsNonInterleaved) == 0 &&
                            f.mChannelsPerFrame >= 2;
        if (!usable) {
            // Un formato diverso da float32 interleaved si prova a chiederlo:
            // molte interfacce accettano la conversione fatta dal HAL.
            AudioStreamBasicDescription want{};
            want.mSampleRate = f.mSampleRate;
            want.mFormatID = kAudioFormatLinearPCM;
            want.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
            want.mBytesPerPacket = 2 * sizeof(float);
            want.mFramesPerPacket = 1;
            want.mBytesPerFrame = 2 * sizeof(float);
            want.mChannelsPerFrame = 2;
            want.mBitsPerChannel = 32;
            if (AudioObjectSetPropertyData(dev_id_, &a, 0, nullptr, sizeof(want), &want) != noErr) {
                err = std::string(scope == kAudioObjectPropertyScopeInput ? "ingresso" : "uscita") +
                      ": serve float32 interleaved, il device offre " + describe_format(f);
                return false;
            }
            size = sizeof(f);
            if (AudioObjectGetPropertyData(dev_id_, &a, 0, nullptr, &size, &f) != noErr ||
                f.mChannelsPerFrame < 2) {
                err = "formato non impostabile su float32 interleaved";
                return false;
            }
        }
        if (scope == kAudioObjectPropertyScopeInput) {
            format_ = f;
            device_channels_ = f.mChannelsPerFrame;
            bytes_per_frame_ = static_cast<unsigned>(f.mBytesPerFrame);
        }
    }
    if (bytes_per_frame_ == 0) {
        err = "formato del device non determinato";
        return false;
    }
    return true;
}

bool CoreAudioDuplex::set_rate(unsigned want, std::string& err) {
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyNominalSampleRate);
    Float64 current = 0;
    UInt32 size = sizeof(current);
    if (AudioObjectGetPropertyData(dev_id_, &a, 0, nullptr, &size, &current) != noErr) {
        err = "sample rate non leggibile";
        return false;
    }
    Float64 target = static_cast<Float64>(want);
    if (current != target) {
        // Il cambio e' ASINCRONO: subito dopo la SetPropertyData il valore
        // letto e' ancora quello vecchio (verificato sul campo). Va atteso,
        // altrimenti si configura il motore su un rate che il device non ha.
        if (AudioObjectSetPropertyData(dev_id_, &a, 0, nullptr, sizeof(target), &target) != noErr) {
            std::fprintf(stderr, "audio: il device non accetta %u Hz, resta a %.0f Hz\n", want,
                         current);
        } else {
            for (int i = 0; i < 50; ++i) {
                usleep(20000);   // 20 ms x 50 = 1 s
                size = sizeof(current);
                if (AudioObjectGetPropertyData(dev_id_, &a, 0, nullptr, &size, &current) != noErr)
                    break;
                if (current == target) break;
            }
        }
    }
    rate_ = static_cast<unsigned>(current);
    if (rate_ == 0) {
        err = "sample rate non valido";
        return false;
    }
    if (rate_ != want) {
        // Non e' un errore: come ALSA con set_rate_near, si usa quello che il
        // device ha negoziato. La catena si prepara sul rate reale.
        std::fprintf(stderr, "audio: rate negoziato %u Hz (richiesti %u)\n", rate_, want);
    }
    return true;
}

bool CoreAudioDuplex::set_buffer_frames(unsigned want, std::string& err) {
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyBufferFrameSize);

    // Il HAL accetta solo valori nel suo intervallo: chiedere 64 a un device
    // che parte da 128 non e' un errore, e' un valore da limare.
    //
    // ATTENZIONE: il range ha un selettore SUO. Leggendolo con
    // kAudioDevicePropertyBufferFrameSize si ottiene noErr e 0..0, e limare
    // su quel massimo falso manda il buffer a zero (il HAL lo riporta al suo
    // minimo interno: 15 frame, misurato). Quindi selettore giusto e nessun
    // limite applicato quando il range non e' credibile.
    AudioObjectPropertyAddress ra = addr(kAudioDevicePropertyBufferFrameSizeRange);
    AudioValueRange range{};
    UInt32 rsize = sizeof(range);
    if (AudioObjectGetPropertyData(dev_id_, &ra, 0, nullptr, &rsize, &range) == noErr &&
        range.mMaximum > 0 && range.mMaximum >= range.mMinimum) {
        if (want < range.mMinimum) want = static_cast<unsigned>(range.mMinimum);
        if (want > range.mMaximum) want = static_cast<unsigned>(range.mMaximum);
    }

    UInt32 target = want;
    if (AudioObjectSetPropertyData(dev_id_, &a, 0, nullptr, sizeof(target), &target) != noErr) {
        std::fprintf(stderr, "audio: buffer di %u frame rifiutato, uso quello attuale\n", want);
    }
    UInt32 actual = 0;
    UInt32 size = sizeof(actual);
    if (AudioObjectGetPropertyData(dev_id_, &a, 0, nullptr, &size, &actual) != noErr || actual == 0) {
        err = "dimensione del buffer non leggibile";
        return false;
    }
    period_frames_ = actual;
    return true;
}

// ── apertura ──────────────────────────────────────────────────────────────

bool CoreAudioDuplex::open(const AudioConfig& cfg, std::string& err) {
    close();
    device_ = cfg.device;
    input_ = clamp_audio_input(cfg.input);
    output_ = clamp_audio_output(cfg.output);

    AudioDeviceID dev = kAudioObjectUnknown;
    if (!resolve_device(cfg.device, dev, err)) {
        clear();
        return false;
    }
    dev_id_ = dev;

    // Come ALSA: un device che non ha ingresso o uscita non puo' fare duplex.
    const unsigned ins = channel_count(dev, kAudioObjectPropertyScopeInput);
    const unsigned outs = channel_count(dev, kAudioObjectPropertyScopeOutput);
    if (ins == 0 || outs == 0) {
        err = "il device ha " + std::to_string(ins) + " canali di ingresso e " +
              std::to_string(outs) + " di uscita: serve full-duplex";
        clear();
        return false;
    }

    if (!set_rate(cfg.rate, err)) {
        clear();
        return false;
    }
    if (!ensure_format(err)) {
        clear();
        return false;
    }
    if (!set_buffer_frames(cfg.period_frames, err)) {
        clear();
        return false;
    }

    periods_ = clamp_audio_periods(cfg.periods);
    buffer_frames_ = period_frames_ * periods_;
    const std::size_t cap = static_cast<std::size_t>(buffer_frames_);
    in_ring_.reset(cap);
    out_ring_.reset(cap);
    // Capienza dei buffer di appoggio: il massimo gestibile, non il periodo
    // corrente. Se il HAL consegna piu' frame del previsto, il callback li
    // smista a blocchi dentro questa capienza: nessuna allocazione nel
    // percorso realtime e nessun overflow.
    scratch_frames_ = kAudioBufferMax;
    in_scratch_.assign(scratch_frames_ * kChannels, 0);
    out_scratch_.assign(scratch_frames_ * kChannels, 0);

    // Semafori con politica FIFO: chi aspetta viene svegliato in ordine, e il
    // segnale dal callback non blocca mai chi lo manda.
    if (semaphore_create(mach_task_self(), &in_sem_, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS ||
        semaphore_create(mach_task_self(), &out_sem_, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
        err = "creazione dei semafori non riuscita";
        clear();
        return false;
    }

    stopping_.store(false, std::memory_order_release);
    if (AudioDeviceCreateIOProcID(dev_id_, &CoreAudioDuplex::io_proc, this, &proc_) != noErr ||
        proc_ == nullptr) {
        err = "registrazione del callback audio non riuscita";
        clear();
        return false;
    }
    if (AudioDeviceStart(dev_id_, proc_) != noErr) {
        err = "avvio dello stream non riuscito";
        clear();
        return false;
    }

    running_.store(true, std::memory_order_release);
    return true;
}

// ── callback del device ───────────────────────────────────────────────────

OSStatus CoreAudioDuplex::io_proc(AudioDeviceID, const AudioTimeStamp*, const AudioBufferList* input,
                                  const AudioTimeStamp*, AudioBufferList* output, const AudioTimeStamp*,
                                  void* user) {
    return static_cast<CoreAudioDuplex*>(user)->on_io(input, output);
}

OSStatus CoreAudioDuplex::on_io(const AudioBufferList* input, AudioBufferList* output) {
    const std::size_t ch = device_channels_;
    const std::size_t chunk = scratch_frames_;   // mai allocare qui dentro

    // Warmup: i primi blocchi servono a riempire gli anelli (il device chiede
    // audio prima che il motore abbia prodotto qualcosa), quindi contano come
    // "buchi" mille volte e non sono glitch: sono l'avvio. Si contano solo
    // dopo ~1 s di device in moto, cosi' il contatore in UI parte da zero e
    // segnala soltanto quello che succede mentre si suona.
    const bool warm = frames_seen_ < static_cast<unsigned long long>(rate_);
    if (input != nullptr && input->mNumberBuffers > 0 && input->mBuffers[0].mData != nullptr &&
        bytes_per_frame_ != 0) {
        frames_seen_ += input->mBuffers[0].mDataByteSize / bytes_per_frame_;
    }

    // ── capture: float32 del device -> int32 nell'anello ──────────────────
    if (input != nullptr && input->mNumberBuffers > 0 && input->mBuffers[0].mData != nullptr &&
        bytes_per_frame_ != 0) {
        const std::size_t frames = input->mBuffers[0].mDataByteSize / bytes_per_frame_;
        const auto* src = static_cast<const float*>(input->mBuffers[0].mData);
        // A blocchi: il HAL puo' consegnare piu' frame di quelli chiesti (al
        // cambio di rate, o se il device e' condiviso). Scrivere oltre il
        // buffer di appoggio sarebbe un overflow, quindi si spezza.
        for (std::size_t off = 0; off < frames; off += chunk) {
            const std::size_t n = std::min(chunk, frames - off);
            for (std::size_t i = 0; i < n; ++i) {
                for (std::size_t c = 0; c < kChannels; ++c) {
                    float v = src[(off + i) * ch + c];
                    if (v > 1.0f) v = 1.0f;
                    if (v < -1.0f) v = -1.0f;
                    in_scratch_[i * kChannels + c] = static_cast<int32_t>(v * kFloatToInt);
                }
            }
            const std::size_t pushed = in_ring_.push(in_scratch_.data(), n);
            if (pushed < n && !warm) overruns_.fetch_add(1, std::memory_order_relaxed);
            if (pushed > 0) semaphore_signal(in_sem_);
        }
    }

    // ── playback: int32 dall'anello -> float32 del device ─────────────────
    if (output != nullptr && output->mNumberBuffers > 0 && output->mBuffers[0].mData != nullptr &&
        bytes_per_frame_ != 0) {
        const std::size_t frames = output->mBuffers[0].mDataByteSize / bytes_per_frame_;
        auto* dst = static_cast<float*>(output->mBuffers[0].mData);
        for (std::size_t off = 0; off < frames; off += chunk) {
            const std::size_t n = std::min(chunk, frames - off);
            const std::size_t got = out_ring_.pop(out_scratch_.data(), n);
            if (got < n && !warm) underruns_.fetch_add(1, std::memory_order_relaxed);
            if (got > 0) semaphore_signal(out_sem_);
            for (std::size_t i = 0; i < n; ++i) {
                for (std::size_t c = 0; c < kChannels; ++c) {
                    // Sotto il riempimento utile si manda silenzio: meglio un
                    // buco che il rumore di un buffer non inizializzato.
                    const int32_t v = (i < got) ? out_scratch_[i * kChannels + c] : 0;
                    dst[(off + i) * ch + c] = static_cast<float>(v) * kIntToFloat;
                }
                // Canali oltre il secondo (interfacce multicanale): zitti.
                for (std::size_t c = kChannels; c < ch; ++c) dst[(off + i) * ch + c] = 0.0f;
            }
        }
    }
    return noErr;
}

// ── I/O dal thread del motore ─────────────────────────────────────────────

long CoreAudioDuplex::read_i32(int32_t* dst, std::size_t frames) {
    if (!online()) return -EIO;
    if (frames == 0) return 0;
    if (frames > static_cast<std::size_t>(buffer_frames_)) return -EINVAL;

    // Riallineamento: se il device ha prodotto piu' di quanto il motore abbia
    // consumato, l'eccedenza e' latenza gia' accumulata e non si smaltisce da
    // sola (si legge sempre `frames` per volta). Oltre tre periodi si scarta
    // fino a lasciarne uno: un click raro e' meglio di un ritardo che cresce.
    // Al PRIMO read si scarta sempre l'eccedenza oltre un periodo: e' il
    // tempo speso fra l'apertura del device e l'inizio del loop (MIDI, socket,
    // LED, stampe) durante il quale il device ha gia' riempito l'anello. Non
    // c'e' audio da preservare, quindi non si sente niente.
    // Dopo, si scarta solo se l'accumulo supera due periodi: un click raro e'
    // meglio di un ritardo che cresce, ma non lo si fa per un blocco di
    // scarto fisiologico.
    const std::size_t accumulo = in_ring_.used();
    const bool primo = !primed_read_;
    primed_read_ = true;
    if (primo || accumulo > 2 * frames) {
        if (accumulo > frames) in_ring_.discard(accumulo - frames);
        if (!primo) overruns_.fetch_add(1, std::memory_order_relaxed);
    }

    std::size_t done = 0;
    int idle = 0;
    while (done < frames) {
        done += in_ring_.pop(dst + done * kChannels, frames - done);
        if (done >= frames) break;
        if (!online()) return -EIO;
        switch (semaphore_timedwait(in_sem_, wait_ts(kWaitMs))) {
            case KERN_SUCCESS:
                idle = 0;
                break;
            case KERN_OPERATION_TIMED_OUT:
                // Due secondi senza un blocco dal device: e' sparito o e'
                // stato fermato. Il motore deve uscire e riaprire, non
                // restare appeso.
                if (++idle >= 20) return -EIO;
                break;
            case KERN_ABORTED:
                // Un segnale ha interrotto l'attesa (tipico su Ctrl+C/SIGTERM).
                // Non e' un errore del device: si riprova, e se il motore sta
                // chiudendo lo dira' online() al giro dopo.
                break;
            default:
                return -EIO;
        }
    }
    return static_cast<long>(frames);
}

long CoreAudioDuplex::write_i32(const int32_t* src, std::size_t frames) {
    if (!online()) return -EIO;
    if (frames == 0) return 0;
    if (frames > static_cast<std::size_t>(buffer_frames_)) return -EINVAL;

    std::size_t done = 0;
    int idle = 0;
    while (done < frames) {
        done += out_ring_.push(src + done * kChannels, frames - done);
        if (done >= frames) break;
        if (!online()) return -EIO;
        switch (semaphore_timedwait(out_sem_, wait_ts(kWaitMs))) {
            case KERN_SUCCESS:
                idle = 0;
                break;
            case KERN_OPERATION_TIMED_OUT:
                // Il device non sta consumando: non si manda silenzio all'
                // infinito, si segnala e si lascia riaprire al chiamante.
                if (++idle >= 20) return -EIO;
                break;
            case KERN_ABORTED:
                break;   // segnale durante l'attesa: si riprova
            default:
                return -EIO;
        }
    }
    return static_cast<long>(frames);
}

bool CoreAudioDuplex::recover(int err, bool) {
    // Su CoreAudio un errore di I/O significa device fermo: non c'e' un
    // "prepare" che lo riprenda come in ALSA. Si dice di no, cosi' main.cpp
    // esce dal loop e riapre il device (stesso percorso di un device perso).
    (void)err;
    return false;
}

bool CoreAudioDuplex::prime_playback(std::size_t frames) {
    if (!online() || frames == 0) return false;
    // Riempie di silenzio lo spazio disponibile: il device parte con
    // l'anello gia' pieno invece che vuoto, evitando il buco iniziale.
    const std::size_t n = std::min(frames, out_ring_.free_frames());
    std::vector<int32_t> silence(n * kChannels, 0);
    const std::size_t pushed = out_ring_.push(silence.data(), n);
    return pushed == n;
}

}  // namespace namzero
