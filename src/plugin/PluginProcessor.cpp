#include "PluginProcessor.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "engine/data_root.h"
#include "engine/instances_registry.h"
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

    namzero::build_chain(engine_.cfg, engine_.chain, engine_.w, err);
    engine_.base_master_ =
        static_cast<float>(std::pow(10.0, engine_.cfg.gain_db / 20.0));
    engine_.update_master();
    engine_.chain.set_enabled(engine_.w.i_gate, engine_.cfg.gate_on);
    engine_.chain.set_enabled(engine_.w.i_comp, engine_.cfg.comp_on);
    engine_.chain.set_enabled(engine_.w.i_filter, false);
    engine_.chain.set_enabled(engine_.w.i_amp, engine_.w.has_amp);
    engine_.chain.set_enabled(engine_.w.i_delay, engine_.cfg.delay_on);
    engine_.chain.set_enabled(engine_.w.i_reverb, engine_.cfg.reverb_on);
    engine_.chain.set_enabled(engine_.w.i_eq, engine_.cfg.eq_on);
    if (engine_.w.i_mod != namzero::kNoSlot) {
        engine_.chain.set_enabled(engine_.w.i_mod, engine_.cfg.mod_on);
    }
    if (engine_.w.i_ir != namzero::kNoSlot) {
        engine_.chain.set_enabled(engine_.w.i_ir, engine_.cfg.ir_on);
    }
    engine_.chain.set_enabled(engine_.w.i_drive, engine_.cfg.drive_on);
}

NamzeroProcessor::~NamzeroProcessor() { close_gui_channel(); }

void NamzeroProcessor::prepareToPlay(double sample_rate, int samples_per_block) {
    // La catena si riconfigura al rate del host: a 44.1 kHz una IR 48k va in
    // bypass (rifiuto gia' documentato in ir_slot; il ricampionamento e' I2).
    engine_.chain.prepare(sample_rate, static_cast<std::size_t>(samples_per_block));
    prepared_rate_.store(sample_rate);
    scratch_.assign(static_cast<std::size_t>(samples_per_block) * 2, 0.0f);
    setLatencySamples(static_cast<int>(engine_.chain.latency_frames()));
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
        for (int i = 0; i < frames; ++i) {
            const float mono = r != nullptr ? 0.5f * (l[i] + r[i]) : l[i];
            interleaved[static_cast<std::size_t>(i) * 2] = mono;
            interleaved[static_cast<std::size_t>(i) * 2 + 1] = mono;
        }
    }

    engine_.chain.process(interleaved, static_cast<std::size_t>(frames));

    const float mg = engine_.master_gain.load(std::memory_order_relaxed);
    float* out_l = buffer.getWritePointer(0);
    float* out_r = in_ch > 1 ? buffer.getWritePointer(1) : out_l;
    for (int i = 0; i < frames; ++i) {
        const float x = soft_clip(interleaved[static_cast<std::size_t>(i) * 2] * mg);
        out_l[i] = x;
        out_r[i] = x;
    }
}

juce::AudioProcessorEditor* NamzeroProcessor::createEditor() {
    // Apertura del canale GUI (D2): la socket e l'iscrizione nel registro
    // valgono finche' l'editor e' aperto. La GUI vera (web app via server.py)
    // trova l'istanza dal registro.
    open_gui_channel();
    class Editor : public juce::AudioProcessorEditor {
    public:
        explicit Editor(NamzeroProcessor& p) : juce::AudioProcessorEditor(p) {
            const std::string uri = p.gui_endpoint_uri();
            auto* label = new juce::Label(
                "hint", "namzero-lite: editor aperto.\nCanale GUI: " +
                            juce::String(uri.empty() ? "non aperto" : uri.c_str()) +
                            "\nLa web UI (app desktop o browser) si collega "
                            "tramite il registro istanze.");
            addAndMakeVisible(label);
            setSize(420, 120);
        }
        void paint(juce::Graphics& g) override {
            g.fillAll(juce::Colour(0xff202024));
        }
        void resized() override {
            if (auto* l = dynamic_cast<juce::Label*>(getChildComponent(0)))
                l->setBounds(getLocalBounds().reduced(12));
        }
    };
    return new Editor(*this);
}

bool NamzeroProcessor::open_gui_channel() {
    if (gui_online_) return true;
    const int pid = namzero::Engine::self_pid();
#if !defined(_WIN32)
    ::mkdir((engine_.data_root() + "/state").c_str(), 0755);  // EEXIST va bene
#endif
    // Il file-porta e' per-istanza: il registro ha l'endpoint, il file resta
    // come riscontro per chi guarda senza la GUI.
    const std::string port_file =
        engine_.data_root() + "/state/namzero-plugin-" + std::to_string(pid) + ".port";
    const auto ep = engine_.open_for_gui(port_file, "plugin",
                                         "istanza " + std::to_string(pid));
    if (!ep.ok) {
        std::fprintf(stderr, "namzero: canale GUI non aperto: %s\n", ep.err.c_str());
        return false;
    }
    gui_uri_ = ep.uri;
    gui_port_file_ = port_file;
    gui_online_.store(true);
    return true;
}

void NamzeroProcessor::close_gui_channel() {
    if (!gui_online_) return;
    engine_.close_for_gui();
    gui_online_.store(false);
    gui_uri_.clear();
    std::remove(gui_port_file_.c_str());
    gui_port_file_.clear();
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
