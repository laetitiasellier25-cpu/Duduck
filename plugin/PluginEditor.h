#pragma once
// Duduck v0.11 — interface : comp (vue verticale), spectral (spectres, coupe, filtres), shaper (une courbe sur la
// forme d'onde du kick, formes dessinées), tiroir « basse restante » (relief 3D, test de calage du sidechain).
// Les vues lisent la télémétrie du moteur, sans verrou. La fenêtre s'étire librement.

#include "PluginProcessor.h"

class TriDuckEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit TriDuckEditor (TriDuckAudioProcessor&);
    ~TriDuckEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    // Relit la télémétrie et redessine (appelé 60 fois par seconde ; public pour les tests)
    void refreshNow();
    void setDrawerForTests (bool open);

    static constexpr int kBaseWidth = 1200, kBaseHeight = 800, kDrawerWidth = 316;

private:
    void timerCallback() override { refreshNow(); }
    void setDrawer (bool open);
    void updateLimits();
    int baseWidth() const;
    int minW() const;
    int maxW() const;

    struct Content;
    TriDuckAudioProcessor& proc;
    std::unique_ptr<Content> content;
    bool drawer = false;
    std::unique_ptr<juce::ResizableEdgeComponent> rightEdge, bottomEdge;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TriDuckEditor)
};
