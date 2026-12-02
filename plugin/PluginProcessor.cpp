#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ParamIDs.h"

namespace
{
    namespace ids = triduck::ids;

    juce::String fr (const char* utf8) { return juce::String::fromUTF8 (utf8); }

    juce::NormalisableRange<float> skewed (float lo, float hi, float step, float centre)
    {
        juce::NormalisableRange<float> r (lo, hi, step);
        r.setSkewForCentre (centre);
        return r;
    }

    // Points de la courbe ⇄ texte « x y c;x y c;… » (point décimal, indépendant de la langue)
    juce::String curveToString (const std::vector<triduck::CurvePoint>& pts)
    {
        juce::StringArray parts;
        for (const auto& p : pts)
            parts.add (juce::String (p.x, 5) + " " + juce::String (p.y, 5) + " " + juce::String (p.c, 4));
        return parts.joinIntoString (";");
    }

    std::vector<triduck::CurvePoint> curveFromString (const juce::String& s)
    {
        std::vector<triduck::CurvePoint> pts;
        for (const auto& part : juce::StringArray::fromTokens (s, ";", ""))
        {
            const auto v = juce::StringArray::fromTokens (part.trim(), " ", "");
            if (v.size() < 3) continue;
            pts.push_back ({ juce::jlimit (0.0f, 1.0f, v[0].getFloatValue()),
                             juce::jlimit (0.0f, 1.0f, v[1].getFloatValue()),
                             juce::jlimit (-1.0f, 1.0f, v[2].getFloatValue()) });
        }
        if (pts.size() < 2) return triduck::defaultCurveEighth();
        std::sort (pts.begin(), pts.end(), [] (const auto& a, const auto& b) { return a.x < b.x; });
        pts.front().x = 0.0f;
        pts.back().x = 1.0f;
        return pts;
    }
}

TriDuckAudioProcessor::TriDuckAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",     juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output",    juce::AudioChannelSet::stereo(), true)
                          .withInput  ("Sidechain", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "TriDuckParams", createParameterLayout())
{
    raw.scGain    = apvts.getRawParameterValue (ids::scGain);
    raw.ab        = apvts.getRawParameterValue (ids::ab);
    raw.delta     = apvts.getRawParameterValue (ids::delta);
    raw.live      = apvts.getRawParameterValue (ids::live);
    raw.os        = apvts.getRawParameterValue (ids::os);
    raw.compOn    = apvts.getRawParameterValue (ids::compOn);
    raw.compInt   = apvts.getRawParameterValue (ids::compInt);
    raw.specOn    = apvts.getRawParameterValue (ids::specOn);
    raw.specDepth = apvts.getRawParameterValue (ids::specDepth);
    raw.specSharp = apvts.getRawParameterValue (ids::specSharp);
    raw.specRel   = apvts.getRawParameterValue (ids::specRel);
    raw.specLow   = apvts.getRawParameterValue (ids::specLow);
    raw.specHigh  = apvts.getRawParameterValue (ids::specHigh);
    raw.shOn      = apvts.getRawParameterValue (ids::shOn);
    raw.shDepth   = apvts.getRawParameterValue (ids::shDepth);
    bypassParam   = apvts.getParameter (ids::ab);

    engine.getTelemetry().displayWanted.store (false);   // l'interface l'active quand elle s'ouvre

    curvePoints = triduck::defaultCurveEighth();
    const juce::ScopedLock sl (curveLock);
    publishCurveLocked();
}

juce::AudioProcessorValueTreeState::ParameterLayout TriDuckAudioProcessor::createParameterLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> ps;

    const auto dB  = AudioParameterFloatAttributes().withLabel ("dB");
    const auto ms  = AudioParameterFloatAttributes().withLabel ("ms");
    const auto hz  = AudioParameterFloatAttributes().withLabel ("Hz");
    const auto pct = AudioParameterFloatAttributes().withLabel ("%");
    const auto plain = AudioParameterFloatAttributes()
                           .withStringFromValueFunction ([] (float v, int) { return String (v, 1); });

    auto addFloat = [&] (const char* id, const char* name, NormalisableRange<float> range, float def,
                         const AudioParameterFloatAttributes& attr)
    {
        ps.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, fr (name), range, def, attr));
    };
    auto addBool = [&] (const char* id, const char* name, bool def)
    {
        ps.push_back (std::make_unique<AudioParameterBool> (ParameterID { id, 1 }, fr (name), def));
    };
    auto addChoice = [&] (const char* id, const char* name, StringArray items, int def)
    {
        ps.push_back (std::make_unique<AudioParameterChoice> (ParameterID { id, 1 }, fr (name), items, def));
    };

    // Global : le bypass garde la latence (fondu de 10 ms) et sert aussi de bypass à l'hôte
    addFloat  (ids::scGain, "0 Gain d'entrée sidechain", { -24.0f, 24.0f, 0.1f }, 0.0f, dB);
    addBool   (ids::ab,     "0 Bypass", false);
    addBool   (ids::delta,  "0 Delta : écouter ce qui est retiré", false);
    addBool   (ids::live,   "0 Mode Live (sans latence)", false);
    addChoice (ids::os,     "0 Suréchantillonnage", { "x1", "x2", "x4", "x8", "x16" }, 0);

    // Module 1 — Comp : un seul réglage. Ratio ∞:1, attaque 0,01 ms, release 1 ms, RMS, knee 6 dB,
    // coupe-bas de la clé à 90 Hz et mix à 50 % : figés
    addBool  (ids::compOn,  "1 Comp : actif", true);
    addFloat (ids::compInt, "1 Comp : intensité", { 0.0f, 100.0f, 0.1f }, 40.0f, pct);

    // Module 2 — Spectral façon soothe, mode Hard, sidechain externe, attaque la plus rapide
    addBool  (ids::specOn,    "2 Spectral : actif", true);
    addFloat (ids::specDepth, "2 Spectral : profondeur", { 0.0f, 10.0f, 0.01f }, 5.0f, plain);
    addFloat (ids::specSharp, "2 Spectral : détail", { 0.0f, 100.0f, 0.1f }, 70.0f, pct);
    addFloat (ids::specRel,   "2 Spectral : release", skewed (10.0f, 500.0f, 0.1f, 80.0f), 40.0f, ms);
    addFloat (ids::specLow,   "2 Spectral : filtre bas", skewed (20.0f, 1000.0f, 1.0f, 120.0f), 25.0f, hz);
    addFloat (ids::specHigh,  "2 Spectral : filtre haut", skewed (40.0f, 5000.0f, 1.0f, 500.0f), 400.0f, hz);

    // Module 3 — Shaper : courbe dessinée, déclenchée par le kick, longueur 1/8
    addBool  (ids::shOn,    "3 Shaper : actif", true);
    addFloat (ids::shDepth, "3 Shaper : profondeur", { 0.0f, 100.0f, 0.1f }, 100.0f, pct);

    return { ps.begin(), ps.end() };
}

triduck::Params TriDuckAudioProcessor::readParams() const
{
    triduck::Params p;
    p.scGainDb        = raw.scGain->load();
    p.bypassAll       = raw.ab->load() > 0.5f;
    p.delta           = raw.delta->load() > 0.5f;
    p.mode            = raw.live->load() > 0.5f ? 0 : 2;          // Live, sinon Linéaire (le mode Normal n'est plus proposé)
    p.osStages        = (int) std::lround (raw.os->load());
    p.compOn          = raw.compOn->load() > 0.5f;
    p.compThresholdDb = compThresholdFor (raw.compInt->load());
    p.compScHpfHz     = 90.0f;
    p.compMix         = 0.5f;
    p.spectralOn      = raw.specOn->load() > 0.5f;
    p.specDepth       = raw.specDepth->load();
    p.specDetail      = raw.specSharp->load() * 0.01f;
    p.specAttackMs    = 0.1f;                                       // attaque la plus rapide
    p.specReleaseMs   = raw.specRel->load();
    p.specMaxCutDb    = 20.0f;
    p.specLowHz       = raw.specLow->load();
    p.specHighHz      = raw.specHigh->load();
    p.shaperOn        = raw.shOn->load() > 0.5f;
    p.shDepth         = raw.shDepth->load() * 0.01f;
    p.shOffsetMs      = 0.0f;
    p.shSensitivity   = 0.5f;                                       // 12 dB de montée en 4 ms
    p.shMode          = 0;                                          // déclenché par le kick, jamais par l'horloge
    p.shRate          = 2;                                          // 1/8
    return p;
}

void TriDuckAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    engine.prepare (sampleRate, juce::jmax (512, samplesPerBlock));   // toutes les allocations se font ici
    engine.snapToParams (readParams());
    setLatencySamples (engine.getLatencySamples());
}

bool TriDuckAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
    const auto& out = layouts.getMainOutputChannelSet();

    if (out != mono && out != stereo) return false;
    if (layouts.getMainInputChannelSet() != out) return false;

    if (layouts.inputBuses.size() > 1)
    {
        const auto& sc = layouts.inputBuses.getReference (1);
        if (! sc.isDisabled() && sc != mono && sc != stereo) return false;
    }
    return true;
}

void TriDuckAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    auto mainBuf = getBusBuffer (buffer, true, 0);
    const int numCh = mainBuf.getNumChannels();
    const int n = buffer.getNumSamples();
    if (numCh == 0 || n == 0) return;

    const float* sc0 = nullptr;
    const float* sc1 = nullptr;
    if (getBusCount (true) > 1)
    {
        if (auto* scBus = getBus (true, 1); scBus != nullptr && scBus->isEnabled())
        {
            auto scBuf = getBusBuffer (buffer, true, 1);
            if (scBuf.getNumChannels() > 0) sc0 = scBuf.getReadPointer (0);
            if (scBuf.getNumChannels() > 1) sc1 = scBuf.getReadPointer (1);
        }
    }

    // Tempo de l'hôte : longueur de la courbe du shaper (1/8)
    triduck::HostClock clk;
    if (auto* ph = getPlayHead())
        if (const auto pos = ph->getPosition())
        {
            if (const auto bpm = pos->getBpm()) clk.bpm = *bpm;
            if (const auto ts = pos->getTimeSignature()) { clk.numerator = ts->numerator; clk.denominator = ts->denominator; }
            if (const auto ppq = pos->getPpqPosition())
            {
                clk.valid = true;
                clk.ppq = *ppq;
                const double qnPerBar = juce::jmax (1.0, clk.numerator * 4.0 / juce::jmax (1, clk.denominator));
                const auto bar = pos->getPpqPositionOfLastBarStart();
                clk.barStartPpq = bar ? *bar : std::floor (*ppq / qnPerBar) * qnPerBar;
            }
            clk.playing = pos->getIsPlaying();
        }

    const auto p = readParams();
    float* l = mainBuf.getWritePointer (0);
    float* r = numCh > 1 ? mainBuf.getWritePointer (1) : nullptr;
    engine.process (l, r, sc0, sc1, l, r, n, p, &clk);   // traitement en place

    // Live / Linéaire / suréchantillonnage changent la latence : l'hôte est prévenu (de façon asynchrone)
    if (engine.getLatencySamples() != getLatencySamples())
        setLatencySamples (engine.getLatencySamples());
}

juce::AudioProcessorEditor* TriDuckAudioProcessor::createEditor()
{
    return new TriDuckEditor (*this);
}

void TriDuckAudioProcessor::setCurve (const std::vector<triduck::CurvePoint>& pts)
{
    const juce::ScopedLock sl (curveLock);
    curvePoints = curveFromString (curveToString (pts));   // même validation qu'au chargement
    publishCurveLocked();
}

void TriDuckAudioProcessor::publishCurveLocked()
{
    std::array<float, triduck::CurveTable::kSize> t {};
    triduck::renderCurve (curvePoints, t.data(), triduck::CurveTable::kSize);
    engine.curve.publish (t.data());   // un seul écrivain à la fois (verrou), le thread audio lit sans verrou
}

void TriDuckAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    {
        const juce::ScopedLock sl (curveLock);
        state.getOrCreateChildWithName ("Courbe", nullptr).setProperty ("points", curveToString (curvePoints), nullptr);
    }
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void TriDuckAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            juce::String pts;
            if (auto* c = xml->getChildByName ("Courbe"))
                pts = c->getStringAttribute ("points");

            // Projets d'avant la v0.11 : seuil du comp → intensité, mode → Live / Linéaire,
            // courbe du shaper recalée sur 1/8 (mêmes durées qu'avant)
            auto oldValue = [&xml] (const char* id, double& v)
            {
                if (auto* e = xml->getChildByAttribute ("id", id)) { v = e->getDoubleAttribute ("value"); return true; }
                return false;
            };
            double v = 0.0;
            double curveScale = 1.0;
            if (xml->getChildByAttribute ("id", ids::compInt) == nullptr && oldValue ("compThr", v))
            {
                auto* e = xml->createNewChildElement ("PARAM");
                e->setAttribute ("id", ids::compInt);
                e->setAttribute ("value", juce::jlimit (0.0, 100.0, -2.0 * v));
            }
            if (xml->getChildByAttribute ("id", ids::live) == nullptr && oldValue ("procMode", v))
            {
                auto* e = xml->createNewChildElement ("PARAM");
                e->setAttribute ("id", ids::live);
                e->setAttribute ("value", std::lround (v) == 0 ? 1.0 : 0.0);
            }
            if (oldValue ("shLength", v))
            {
                static constexpr double qn[] = { 0.125, 0.25, 0.5, 1.0, 2.0, 4.0 };
                curveScale = qn[juce::jlimit (0, 5, (int) std::lround (v))] / 0.5;
            }

            apvts.replaceState (juce::ValueTree::fromXml (*xml));
            {
                const juce::ScopedLock sl (curveLock);
                curvePoints = pts.isNotEmpty() ? curveFromString (pts) : triduck::defaultCurveEighth();
                if (pts.isNotEmpty() && std::abs (curveScale - 1.0) > 1.0e-6)
                {
                    std::vector<triduck::CurvePoint> scaled;
                    for (const auto& q : curvePoints)
                    {
                        const double x = q.x * curveScale;
                        if (x < 1.0 - 1.0e-4) scaled.push_back ({ (float) x, q.y, q.c });
                    }
                    scaled.push_back ({ 1.0f, (float) triduck::curveValue (curvePoints, 1.0 / curveScale), 0.0f });
                    for (size_t i = 1; i + 1 < scaled.size();)      // un point au milieu d'un palier ne sert à rien
                    {
                        const bool flat = std::abs (scaled[i - 1].y - scaled[i].y) < 1.0e-6f && std::abs (scaled[i + 1].y - scaled[i].y) < 1.0e-6f;
                        if (flat) scaled.erase (scaled.begin() + (long) i); else ++i;
                    }
                    curvePoints = curveFromString (curveToString (scaled));
                }
                publishCurveLocked();
            }
            curveVersion.fetch_add (1);
        }
}

// Bypass de l'hôte = notre Bypass : même chemin, latence gardée, fondu sans clic
void TriDuckAudioProcessor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    processBlock (buffer, midi);
}

// Point d'entrée exigé par JUCE
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new TriDuckAudioProcessor();
}
