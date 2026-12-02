#pragma once
// Duduck v0.11 — enveloppe JUCE autour du cœur DSP (dsp/TriDuckDSP.h)

#include <juce_audio_processors/juce_audio_processors.h>
#include "TriDuckDSP.h"

class TriDuckAudioProcessor final : public juce::AudioProcessor
{
public:
    TriDuckAudioProcessor();
    ~TriDuckAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;
    using AudioProcessor::processBlockBypassed;
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    // Comp : intensité 0..100 % → seuil 0 → -50 dB
    static float compThresholdFor (float intensityPct) { return -0.5f * juce::jlimit (0.0f, 100.0f, intensityPct); }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    juce::AudioProcessorValueTreeState apvts;

    // Données d'affichage écrites par le thread audio (atomiques, sans verrou)
    triduck::Telemetry& getTelemetry() { return engine.getTelemetry(); }

    // Courbe dessinée du shaper : sauvegardée avec le projet. Protégée par un verrou (jamais pris
    // par le thread audio, qui lit la table publiée sans verrou) : certaines DAW sauvegardent
    // depuis un autre fil que celui de l'interface.
    std::vector<triduck::CurvePoint> getCurve() const { const juce::ScopedLock sl (curveLock); return curvePoints; }
    void setCurve (const std::vector<triduck::CurvePoint>& pts);
    int getCurveVersion() const { return curveVersion.load(); }   // change quand un projet est rechargé

private:
    triduck::Params readParams() const;
    void publishCurveLocked();     // appelé verrou pris

    triduck::Engine engine;
    mutable juce::CriticalSection curveLock;
    std::vector<triduck::CurvePoint> curvePoints;
    std::atomic<int> curveVersion { 0 };

    struct Raw
    {
        std::atomic<float>* scGain = nullptr; std::atomic<float>* ab = nullptr;
        std::atomic<float>* delta = nullptr; std::atomic<float>* live = nullptr;
        std::atomic<float>* os = nullptr;
        std::atomic<float>* compOn = nullptr; std::atomic<float>* compInt = nullptr;
        std::atomic<float>* specOn = nullptr; std::atomic<float>* specDepth = nullptr;
        std::atomic<float>* specSharp = nullptr; std::atomic<float>* specRel = nullptr;
        std::atomic<float>* specLow = nullptr; std::atomic<float>* specHigh = nullptr;
        std::atomic<float>* shOn = nullptr; std::atomic<float>* shDepth = nullptr;
    } raw;
    juce::AudioProcessorParameter* bypassParam = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TriDuckAudioProcessor)
};
