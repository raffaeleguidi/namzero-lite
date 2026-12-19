#pragma once

// Wrapper plugin (PIANO_PLUGIN.md I1-I3, forma minima per la validazione
// GUI-registro-socket in GarageBand): un AudioProcessor JUCE che possiede
// una namzero::Engine. Una Engine per istanza del wrapper (D1).
//
// Stato v0 (documentato nel piano): lo stato del host contiene il percorso
// del preset; il live va riacquisito con la GUI. La ricostruzione della
// catena avviene solo al costruttore: il cambio preset in-process e' E6.

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "engine/engine.h"
#include "dsp/meter.h"
#include "dsp/tuner.h"

class NamzeroProcessor : public juce::AudioProcessor {
public:
    NamzeroProcessor();
    ~NamzeroProcessor() override;

    void prepareToPlay(double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    // Editor minimo con auto-apertura (I4, forma del 19-12): il click sul
    // plugin nel host apre la web UI da sola. La finestretta la disegna il
    // host (un AU non puo' sostituirla con un URL): la facciamo utile invece
    // della vista generica dei parametri.
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "namzero-lite"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& dest) override;
    void setStateInformation(const void* data, int size) override;

    // Canale GUI: il plugin e' client del server GUI (porta fissa) e il
    // canale vive con l'istanza, non con una finestra: ogni istanza e'
    // raggiungibile dalla web UI da subito.
    bool gui_online() const { return gui_online_; }
    std::string gui_endpoint_uri() const { return gui_uri_; }

    namzero::Engine& engine() { return engine_; }

private:
    void start_gui_client();
    void stop_gui_client();
    void start_tuner_thread();
    void stop_tuner_thread();
    void tuner_loop();

    namzero::Engine engine_;
    juce::AudioParameterBool* bypass_ = nullptr;
    std::atomic<double> prepared_rate_{0.0};
    // Buffer interleaved stereo preallocato in prepareToPlay: niente
    // allocazioni nel processBlock.
    std::vector<float> scratch_;

    std::atomic<bool> gui_online_{false};
    std::string gui_uri_;

    // Accordatore e meter: stessi pezzi del standalone, qui nel wrapper.
    // Il tap e' lock-free (thread audio -> thread tuner); TunerDetector gira
    // nel thread dedicato, mai nel processBlock.
    namzero::TunerTap tuner_tap_;
    std::atomic<bool> tuner_stop_{false};
    std::thread tuner_thread_;
    namzero::Meter meter_;
    // Mute dell'accordatore: rampa ~4 ms come nello standalone.
    float mute_gain_ = 1.0f;
    float mute_coef_ = 0.001f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NamzeroProcessor)
};
