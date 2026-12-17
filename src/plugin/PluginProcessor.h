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
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "engine/engine.h"

class NamzeroProcessor : public juce::AudioProcessor {
public:
    NamzeroProcessor();
    ~NamzeroProcessor() override;

    void prepareToPlay(double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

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

    // La socket e il registro si aprono con l'editor (D2): le istanze a
    // riposo non espongono nulla, e auval non vede mai un listener.
    bool gui_online() const { return gui_online_; }
    std::string gui_endpoint_uri() const { return gui_uri_; }
    bool open_gui_channel();
    void close_gui_channel();

    namzero::Engine& engine() { return engine_; }

private:
    namzero::Engine engine_;
    juce::AudioParameterBool* bypass_ = nullptr;
    std::atomic<double> prepared_rate_{0.0};
    // Buffer interleaved stereo preallocato in prepareToPlay: niente
    // allocazioni nel processBlock.
    std::vector<float> scratch_;

    std::atomic<bool> gui_online_{false};
    std::string gui_uri_;
    std::string gui_port_file_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NamzeroProcessor)
};
