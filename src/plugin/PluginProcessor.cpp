#include "PluginProcessor.h"

#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginServer.h"

#if defined(__APPLE__)
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>


#include "engine/data_root.h"
#include "engine/chain_build.h"
#include "engine/preset_io.h"
#include "control/presets_config.h"
#include "json.hpp"

namespace {
// Stesso soft-clip del loop del standalone: la forma d'onda in uscita dal
// plugin e' quella a cui l'utente e' abituato.
inline float soft_clip(float x) {
    constexpr float t = 0.8f;
    if (x > t) return t + (1.0f - t) * std::tanh((x - t) / (1.0f - t));
    if (x < -t) return -t - (1.0f - t) * std::tanh((-x - t) / (1.0f - t));
    return x;
}
}  // namespace

NamzeroProcessor::NamzeroProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
    addParameter(bypass_ = new juce::AudioParameterBool(
                     juce::ParameterID{"bypass", 1}, "Bypass", false));

    // Root dati per-utente (E3): il plugin non ha un launcher.
    std::string err;
    engine_.set_data_root(namzero::data_root(err));
    if (!err.empty()) {
        std::fprintf(stderr, "namzero: %s\n", err.c_str());
    }
    engine_.set_slot_counter([]() { return 0; });
    engine_.set_leds_applier([]() {});
    // Il pezzo device dello snapshot, versione host: nessun device, il rate
    // e il buffer sono quelli del processo del DAW.
    engine_.set_host_provider([this]() {
        nlohmann::json h;
        h["audio"] = {
            {"config_device", std::string("host")},
            {"device", std::string("host")},
            {"open", true},
            {"fallback", false},
            {"rate", static_cast<double>(prepared_rate_.load())},
            {"buffer", static_cast<double>(scratch_.size() / 2)},
            {"periods", 1.0},
            {"input", 0.0},
            {"output", 0.0},
            {"outputs", nlohmann::json::array()},
            {"error", std::string{}},
            {"boot_id", std::string("plugin")},
            {"overruns", 0ul},
            {"underruns", 0ul},
            {"xruns", 0ul},
            {"worst_block_ms", 0.0},
        };
        return h;
    });

    // Preset corrente: lo stesso del standalone (ultimo slot usato nel
    // presets.json della root dati). Modello o IR mancanti non bloccano:
    // build_chain avvisa e lascia lo slot in bypass (comportamento 0.2.x).
    const std::string presets_path =
        engine_.resolve_data("config/presets.json");
    namzero::PresetsConfig pc;
    int slot = 0;
    if (namzero::load_presets_config(presets_path, pc, err)) {
        if (pc.start_slot >= 0 && pc.start_slot < static_cast<int>(pc.slots.size())) {
            slot = pc.start_slot;
        }
        const std::string file = pc.slots.empty()
                                     ? std::string{}
                                     : pc.slots[static_cast<std::size_t>(slot)];
        if (!file.empty()) {
            const std::string path = file.front() == '/'
                                         ? file
                                         : engine_.resolve_data("config/" + file);
            if (namzero::load_preset(path, engine_.cfg, err)) {
                engine_.preset_path = path;
                engine_.current_slot.store(slot);
            } else {
                std::fprintf(stderr, "namzero: preset: %s\n", err.c_str());
            }
        }
    } else {
        std::fprintf(stderr, "namzero: presets: %s\n", err.c_str());
    }

    // Il locator degli slot (cambio preset in-process, E6): rilegge
    // presets.json a ogni richiesta, cosi' i preset rinominati dalla UI
    // restano aggiornati. Solo controllo-thread: lo chiama
    // service_pending_swap.
    engine_.set_preset_locator([this](int index) -> std::string {
        namzero::PresetsConfig cfg_now;
        std::string lerr;
        if (!namzero::load_presets_config(
                engine_.resolve_data("config/presets.json"), cfg_now, lerr)) {
            return {};
        }
        if (index < 0 || index >= static_cast<int>(cfg_now.slots.size())) {
            return {};
        }
        const std::string& f = cfg_now.slots[static_cast<std::size_t>(index)];
        if (f.empty()) return {};
        return f.front() == '/' ? f : engine_.resolve_data("config/" + f);
    });
    engine_.set_slot_counter([this]() -> int {
        namzero::PresetsConfig cfg_now;
        std::string lerr;
        if (!namzero::load_presets_config(
                engine_.resolve_data("config/presets.json"), cfg_now, lerr)) {
            return 0;
        }
        return static_cast<int>(cfg_now.slots.size());
    });
    // Stessi globali del standalone (gate/boost/eq/tuner/looper/nam/
    // autoengage da presets.json): il plugin legge lo stesso file e usa
    // apply_globals_from_file, cosi' le due forme non divergono.
    engine_.apply_globals_from_file();
    // La latenza dichiarata al host segue la catena (IR = un blocco).
    engine_.set_chain_changed_hook([this]() {
        setLatencySamples(static_cast<int>(engine_.chain_latency()));
    });

    engine_.base_master_ =
        static_cast<float>(std::pow(10.0, engine_.cfg.gain_db / 20.0));
    engine_.update_master();

    // Canale GUI sempre attivo per tutta la vita dell'istanza. L'apertura
    // della web UI avviene all'apertura dell'editor (il click nel host), non
    // qui: il lancio al costruttore attivava l'app durante il caricamento
    // del progetto e lo bloccava (trovato sul vivo, 19-12).
    start_gui_client();
}

NamzeroProcessor::~NamzeroProcessor() {
    stop_tuner_thread();
    engine_.stop_gui_client();
}

void NamzeroProcessor::start_gui_client() {
    unsigned port = namzero::kGuiPort;
    if (const char* env = std::getenv("NAMZERO_GUI_PORT");
        env != nullptr && *env != '\0') {
        const long v = std::strtol(env, nullptr, 10);
        if (v > 0 && v < 65536) port = static_cast<unsigned>(v);
    }
    engine_.start_gui_client(port);
    gui_uri_ = "client -> 127.0.0.1:" + std::to_string(port) +
               " (istanza " + engine_.gui_iid() + ")";
    gui_online_.store(true);
}

void NamzeroProcessor::stop_gui_client() {
    engine_.stop_gui_client();
    gui_online_.store(false);
    gui_uri_.clear();
}

namespace {
#if defined(__APPLE__)
bool tcp_port_open(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int fl = ::fcntl(fd, F_GETFL, 0);
    (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    if (rc != 0 && errno != EINPROGRESS) {
        ::close(fd);
        return false;
    }
    pollfd p{fd, POLLOUT, 0};
    const int ready = rc == 0 ? 1 : ::poll(&p, 1, 100);
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    const bool ok = ready == 1 &&
                    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 &&
                    so_err == 0;
    ::close(fd);
    return ok;
}
#else
bool tcp_port_open(int) { return true; }
#endif
}  // namespace

// Editor con la web UI incorporata (WebBrowserComponent/WKWebView): la
// finestra del host mostra direttamente la pagina servita dal server Python
// figlio del plugin. Niente app esterna, niente URL scheme.
class NamzeroWebEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    NamzeroWebEditor(NamzeroProcessor& p, unsigned http_port, juce::String iid)
        : juce::AudioProcessorEditor(p),
          port_(static_cast<int>(http_port)),
          target_("http://127.0.0.1:" + std::to_string(http_port) +
                  "/?instance=" + iid.toStdString()) {
        browser_ = std::make_unique<juce::WebBrowserComponent>(
            juce::WebBrowserComponent::Options{});
        addAndMakeVisible(*browser_);
        setSize(1100, 800);
        setResizable(true, true);
        browser_->setBounds(getLocalBounds());
        startTimer(120);  // aspetta che il server figlio ascolti, poi naviga
    }
    ~NamzeroWebEditor() override { stopTimer(); }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff1c1c20)); }
    void resized() override {
        if (browser_ != nullptr) browser_->setBounds(getLocalBounds());
    }

private:
    void timerCallback() override {
        if (!tcp_port_open(port_)) return;
        stopTimer();
        browser_->goToURL(juce::String(target_));
    }

    int port_ = 0;
    std::string target_;
    std::unique_ptr<juce::WebBrowserComponent> browser_;
};

class NamzeroErrorEditor : public juce::AudioProcessorEditor {
public:
    NamzeroErrorEditor(NamzeroProcessor& p, const std::string& msg)
        : juce::AudioProcessorEditor(p) {
        label_.setText("namzero-lite: server GUI non avviato.\n" + msg,
                       juce::dontSendNotification);
        label_.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(label_);
        setSize(480, 160);
    }
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff1c1c20)); }
    void resized() override { label_.setBounds(getLocalBounds().reduced(16)); }

private:
    juce::Label label_;
};

juce::AudioProcessorEditor* NamzeroProcessor::createEditor() {
    const auto info = namzero_plugin::ensure_plugin_server(engine_.data_root());
    if (info.http_port == 0) {
        std::fprintf(stderr, "namzero: %s\n", info.error.c_str());
        return new NamzeroErrorEditor(*this, info.error);
    }
    return new NamzeroWebEditor(*this, info.http_port,
                                juce::String(engine_.gui_iid()));
}

void NamzeroProcessor::prepareToPlay(double sample_rate, int samples_per_block) {
    // La catena si costruisce/ricostituisce al rate del host (l'IR si
    // ricampiona nel suo prepare). Il cambio rate richiamato dal host
    // ricostruisce tutto. Controllo-thread: prepareToPlay non e' audio.
    engine_.prepare_for(sample_rate,
                        static_cast<std::size_t>(samples_per_block));
    prepared_rate_.store(sample_rate);
    scratch_.assign(static_cast<std::size_t>(samples_per_block) * 2, 0.0f);
    mute_coef_ = 1.0f - std::exp(-1.0f / (0.004f * static_cast<float>(sample_rate)));
    mute_gain_ = 1.0f;
    setLatencySamples(static_cast<int>(engine_.chain_latency()));
    start_tuner_thread();
}

void NamzeroProcessor::start_tuner_thread() {
    if (tuner_thread_.joinable()) return;
    tuner_stop_.store(false, std::memory_order_relaxed);
    tuner_thread_ = std::thread([this]() { tuner_loop(); });
}

void NamzeroProcessor::stop_tuner_thread() {
    tuner_stop_.store(true, std::memory_order_relaxed);
    if (tuner_thread_.joinable()) tuner_thread_.join();
}

void NamzeroProcessor::tuner_loop() {
    namzero::TunerDetector detector;
    std::array<float, namzero::TunerDetector::kWindow> window{};
    bool was_on = false;
    auto on_since = std::chrono::steady_clock::now();
    auto last_analysis = std::chrono::steady_clock::now();
    while (!tuner_stop_.load(std::memory_order_relaxed)) {
        for (int i = 0; i < 3 && !tuner_stop_.load(std::memory_order_relaxed); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (tuner_stop_.load(std::memory_order_relaxed)) break;
        const bool on = engine_.tuner_on.load(std::memory_order_relaxed);
        if (!on) {
            detector.reset();
            was_on = false;
            last_analysis = std::chrono::steady_clock::now();
            continue;
        }
        const double rate = prepared_rate_.load(std::memory_order_relaxed);
        if (rate <= 0.0) continue;
        const auto now = std::chrono::steady_clock::now();
        if (!was_on) {
            was_on = true;
            on_since = now;
            last_analysis = now;
        }
        if (now - on_since < std::chrono::milliseconds(120)) continue;
        tuner_tap_.read_latest(window.data(), window.size());
        const auto t0 = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(t0 - last_analysis).count();
        last_analysis = t0;
        const auto p = detector.analyze(window.data(), window.size(),
                                        static_cast<unsigned>(rate), dt);
        {
            std::lock_guard<std::mutex> lk(engine_.tuner_mtx);
            const namzero::TunerPitch& pub = engine_.tuner_reading;
            bool changed = p.voiced != pub.voiced;
            if (!changed && p.voiced) {
                const double df = std::fabs(p.freq - pub.freq);
                changed = df > std::max(0.02, pub.freq * 0.0002) ||
                          std::fabs(p.confidence - pub.confidence) > 0.05;
            }
            if (changed) engine_.tuner_reading = p;
        }
    }
}

void NamzeroProcessor::releaseResources() { scratch_.clear(); }

bool NamzeroProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto& in = layouts.getMainInputChannelSet();
    const auto& out = layouts.getMainOutputChannelSet();
    return (in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo()) &&
           out == juce::AudioChannelSet::stereo();
}

void NamzeroProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                    juce::MidiBuffer&) {
    juce::ScopedNoDenormals no_denormals;
    if (bypass_->get()) return;

    const int frames = buffer.getNumSamples();
    if (frames <= 0) return;
    const int in_ch = buffer.getNumChannels();
    const float* l = in_ch > 0 ? buffer.getReadPointer(0) : nullptr;
    const float* r = in_ch > 1 ? buffer.getReadPointer(1) : l;

    float* interleaved = scratch_.data();
    if (l == nullptr) {
        std::fill(interleaved, interleaved + static_cast<std::size_t>(frames) * 2, 0.0f);
    } else {
        const float in_gain =
            engine_.input_gain.load(std::memory_order_relaxed);
        for (int i = 0; i < frames; ++i) {
            const float mono =
                (r != nullptr ? 0.5f * (l[i] + r[i]) : l[i]) * in_gain;
            interleaved[static_cast<std::size_t>(i) * 2] = mono;
            interleaved[static_cast<std::size_t>(i) * 2 + 1] = mono;
        }
    }

    // Tap DRY per l'accordatore: input prima della catena, come nello
    // standalone. Senza mutex: TunerTap e' un ring atomico.
    if (engine_.tuner_on.load(std::memory_order_relaxed)) {
        tuner_tap_.push(interleaved, static_cast<std::size_t>(frames));
    }
    // Il cambio preset in-process (E6) attraversa il ChainSwap con crossfade.
    engine_.process_chain(interleaved, static_cast<std::size_t>(frames));
    const float mg = engine_.master_gain.load(std::memory_order_relaxed);
    const float mute_target =
        engine_.tuner_muted.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    float* out_l = buffer.getWritePointer(0);
    float* out_r = in_ch > 1 ? buffer.getWritePointer(1) : out_l;
    for (int i = 0; i < frames; ++i) {
        mute_gain_ += (mute_target - mute_gain_) * mute_coef_;
        if (std::fabs(mute_target - mute_gain_) < 1e-4f) mute_gain_ = mute_target;
        const float x = soft_clip(interleaved[static_cast<std::size_t>(i) * 2] * mg) * mute_gain_;
        out_l[i] = x;
        out_r[i] = x;
        interleaved[static_cast<std::size_t>(i) * 2] = x;
        interleaved[static_cast<std::size_t>(i) * 2 + 1] = x;
    }
    // Meter di uscita: stessi due valori del standalone (livello RMS e picco
    // recente), pubblicati per lo snapshot.
    const double rate = prepared_rate_.load(std::memory_order_relaxed);
    if (rate > 0.0) {
        meter_.process(interleaved, static_cast<std::size_t>(frames),
                       static_cast<unsigned>(rate));
        engine_.meter_level_db.store(std::round(meter_.level_db),
                                     std::memory_order_relaxed);
        engine_.meter_peak_db.store(std::round(meter_.peak_db),
                                    std::memory_order_relaxed);
    }
}


void NamzeroProcessor::getStateInformation(juce::MemoryBlock& dest) {
    nlohmann::json j;
    j["version"] = 1;
    j["preset_path"] = engine_.preset_path;
    j["slot"] = engine_.current_slot.load();
    const std::string s = j.dump();
    dest.append(s.data(), s.size());
}

void NamzeroProcessor::setStateInformation(const void* data, int size) {
    try {
        const auto j = nlohmann::json::parse(static_cast<const char*>(data),
                                             static_cast<const char*>(data) + size);
        const std::string path = j.value("preset_path", std::string{});
        // v0: il file resta la fonte (il live tornara' con lo stato completo,
        // vedi piano I2). Se il file c'e' ancora, il prossimo caricamento lo
        // usera'; lo slot corrente si aggiorna per il display.
        if (!path.empty() && std::ifstream(path).good()) {
            engine_.preset_path = path;
            engine_.current_slot.store(j.value("slot", 0));
        }
    } catch (...) {
        // Stato sconosciuto: si ignora, come un preset corrotto.
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new NamzeroProcessor();
}
