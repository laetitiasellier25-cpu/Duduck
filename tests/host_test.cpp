// =============================================================================
// Duduck v0.11 — test d'hôte : charge le VST3 compilé comme le ferait une DAW,
// vérifie les bus (dont le sidechain), la latence annoncée, le traitement réel
// d'un kick + basse, les paramètres et la sauvegarde d'état.
// Usage : triduck_host_test /chemin/vers/Duduck.vst3
// =============================================================================
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>
#include <cmath>
#include <cstdio>

static int failures = 0;
static juce::String S (const char* utf8) { return juce::String::fromUTF8 (utf8); }
static void check (bool ok, const juce::String& what)
{
    std::printf ("  [%s] %s\n", ok ? "OK " : "ECHEC", what.toRawUTF8());
    if (! ok) ++failures;
}

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf ("usage : triduck_host_test Duduck.vst3\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juceInit;

    const double fs = 44100.0;
    const int block = 512;

    juce::VST3PluginFormat vst3;
    juce::OwnedArray<juce::PluginDescription> types;
    vst3.findAllTypesForFile (types, juce::String (argv[1]));
    std::printf ("Duduck v0.11 — test d'hôte VST3\n\n");
    check (types.size() == 1, "Le fichier VST3 contient un plugin : " + (types.isEmpty() ? juce::String ("aucun") : types[0]->name));
    if (types.isEmpty()) return 1;

    juce::String error;
    std::unique_ptr<juce::AudioPluginInstance> plugin = vst3.createInstanceFromDescription (*types[0], fs, block, error);
    check (plugin != nullptr, "Instanciation" + (error.isEmpty() ? juce::String() : " (" + error + ")"));
    if (plugin == nullptr) return 1;

    // Bus : principal stéréo + sidechain stéréo
    auto layout = plugin->getBusesLayout();
    check (plugin->getBusCount (true) == 2, S ("Deux bus d'entrée (principal + sidechain) : ") + juce::String (plugin->getBusCount (true)));
    if (plugin->getBusCount (true) == 2)
    {
        layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();
        check (plugin->setBusesLayout (layout), S ("Sidechain stéréo activé"));
    }
    plugin->enableAllBuses();
    const int numIn = plugin->getTotalNumInputChannels(), numOut = plugin->getTotalNumOutputChannels();
    check (numIn == 4 && numOut == 2, "Canaux : " + juce::String (numIn) + S (" en entrée, ") + juce::String (numOut) + " en sortie");

    plugin->setRateAndBufferSizeDetails (fs, block);
    plugin->prepareToPlay (fs, block);
    const int latency = plugin->getLatencySamples();
    check (latency == 3583, S ("Latence annoncée à l'hôte : ") + juce::String (latency) + S (" échantillons (81,2 ms à 44,1 kHz, mode Linéaire par défaut)"));

    // Paramètres
    auto& params = plugin->getParameters();
    check (params.size() >= 14, S ("Paramètres exposés : ") + juce::String (params.size()));
    for (auto* p : params)
        std::printf ("      - %s = %s\n", p->getName (64).toRawUTF8(), p->getCurrentValueAsText().toRawUTF8());
    auto* bypassParam = plugin->getBypassParameter();
    check (bypassParam != nullptr && bypassParam->getName (64) == S ("0 Bypass"),
           S ("Le bouton marche / arrêt de l'hôte est le Bypass de Duduck : ") + (bypassParam != nullptr ? bypassParam->getName (64) : juce::String ("aucun")));
    auto findParam = [&params] (const char* name) -> juce::AudioProcessorParameter*
    {
        for (auto* prm : params) if (prm->getName (64) == S (name)) return prm;
        return nullptr;
    };

    // Signal : kick (sidechain) + basse (principal), 4 temps à 125 BPM
    const int total = (int) (2.2 * fs);
    juce::AudioBuffer<float> kick (1, total), bass (1, total);
    kick.clear(); bass.clear();
    const double beat = 60.0 / 125.0;
    std::vector<int> onsets;
    for (int b = 0; b < 4; ++b)
    {
        const int on = (int) std::lround (b * beat * fs);
        onsets.push_back (on);
        double ph = 0.0;
        for (int n = 0; n < (int) (0.45 * fs) && on + n < total; ++n)
        {
            const double t = n / fs;
            ph += 2.0 * juce::MathConstants<double>::pi * (45.0 + 115.0 * std::exp (-t / 0.03)) / fs;
            const double fade = std::min (1.0, (0.45 - t) / 0.01);     // fin du sample sans clic
            kick.addSample (0, on + n, (float) (0.85 * std::sin (ph) * std::min (1.0, t / 0.0005) * std::exp (-t / 0.12) * fade));
        }
    }
    double ph = 0.0;
    for (int n = 0; n < total; ++n)
    {
        ph += 2.0 * juce::MathConstants<double>::pi * 55.0 / fs;
        double s = 0.0;
        for (int h = 1; h <= 12; ++h) s += std::sin (h * ph) / h;
        bass.setSample (0, n, (float) (0.3 * s));
    }

    juce::AudioBuffer<float> io (juce::jmax (numIn, numOut), block);
    juce::MidiBuffer midi;
    std::vector<float> out ((size_t) total, 0.0f);
    bool finite = true;
    for (int pos = 0; pos < total; pos += block)
    {
        const int n = juce::jmin (block, total - pos);
        io.setSize (io.getNumChannels(), n, false, false, true);
        for (int c = 0; c < 2; ++c) io.copyFrom (c, 0, bass, 0, pos, n);          // principal
        for (int c = 2; c < 4; ++c) io.copyFrom (c, 0, kick, 0, pos, n);          // sidechain
        plugin->processBlock (io, midi);
        for (int i = 0; i < n; ++i)
        {
            const float v = io.getSample (0, i);
            finite = finite && std::isfinite (v);
            out[(size_t) (pos + i)] = v;
        }
    }
    check (finite, "Sortie finie sur tout le rendu");

    auto energy = [] (const float* x, int a, int b) { double e = 0; for (int i = a; i < b; ++i) e += (double) x[i] * x[i]; return e; };
    double red = 0.0, red10 = 0.0, rec = 0.0;
    int count = 0;
    for (int on : onsets)
    {
        const int a = on, b = on + (int) (0.05 * fs), b10 = on + (int) (0.01 * fs);
        if (b + latency >= total) continue;
        red += 10.0 * std::log10 (energy (out.data() + latency, a, b) / energy (bass.getReadPointer (0), a, b));
        red10 += 10.0 * std::log10 (energy (out.data() + latency, a, b10) / energy (bass.getReadPointer (0), a, b10));
        const int a2 = on + (int) (0.3 * fs), b2 = on + (int) (0.4 * fs);
        if (b2 + latency < total)
            rec += 10.0 * std::log10 (energy (out.data() + latency, a2, b2) / energy (bass.getReadPointer (0), a2, b2));
        ++count;
    }
    red /= juce::jmax (1, count); red10 /= juce::jmax (1, count); rec /= juce::jmax (1, count);
    check (red10 < -15.0, S ("Baisse de la basse pendant les 10 premières ms des kicks : ") + juce::String (red10, 1) + " dB");
    check (red < -6.0, S ("Baisse pendant les 50 premières ms (comp à mix 50 %) : ") + juce::String (red, 1) + " dB");
    check (rec > -2.0, S ("Basse revenue entre 300 et 400 ms après le kick : ") + juce::String (rec, 1) + " dB");

    // Bypass (paramètre de l'hôte) : la basse d'origine, retardée de la latence ; Delta : ce qui est retiré
    auto render = [&] (std::vector<float>& dst)
    {
        plugin->releaseResources();                // chaque rendu part du même état (sans ça, l'hôte JUCE
        plugin->prepareToPlay (fs, block);         // ne réactive pas un plugin déjà prêt)
        dst.assign ((size_t) total, 0.0f);
        for (int pos = 0; pos < total; pos += block)
        {
            const int n = juce::jmin (block, total - pos);
            io.setSize (io.getNumChannels(), n, false, false, true);
            for (int c = 0; c < 2; ++c) io.copyFrom (c, 0, bass, 0, pos, n);
            for (int c = 2; c < 4; ++c) io.copyFrom (c, 0, kick, 0, pos, n);
            plugin->processBlock (io, midi);
            for (int i = 0; i < n; ++i) dst[(size_t) (pos + i)] = io.getSample (0, i);
        }
    };
    if (bypassParam != nullptr)
    {
        bypassParam->setValueNotifyingHost (1.0f);
        std::vector<float> by;
        render (by);
        bypassParam->setValueNotifyingHost (0.0f);
        double err = 0.0, ref = 0.0;
        for (int i = (int) (0.1 * fs); i + latency < total; ++i)
        {
            const double d = by[(size_t) (i + latency)] - bass.getSample (0, i);
            err += d * d; ref += (double) bass.getSample (0, i) * bass.getSample (0, i);
        }
        check (err / ref < 1.0e-8, S ("Bypass : sortie = basse d'origine retardée de la latence (écart ") + juce::String (juce::roundToInt (10.0 * std::log10 (err / ref + 1e-30))) + " dB)");
    }
    if (auto* deltaParam = findParam ("0 Delta : écouter ce qui est retiré"))
    {
        std::vector<float> wet, del;
        render (wet);
        deltaParam->setValueNotifyingHost (1.0f);
        render (del);
        deltaParam->setValueNotifyingHost (0.0f);
        double err = 0.0, ref = 0.0;
        for (int i = (int) (0.1 * fs); i + latency < total; ++i)
        {
            const double d = (double) wet[(size_t) (i + latency)] + del[(size_t) (i + latency)] - bass.getSample (0, i);
            err += d * d; ref += (double) bass.getSample (0, i) * bass.getSample (0, i);
        }
        check (err / ref < 1.0e-6, S ("Delta : normal + delta = basse d'origine (écart ") + juce::String (juce::roundToInt (10.0 * std::log10 (err / ref + 1e-30))) + " dB)");

    }
    else check (false, S ("Paramètre « 0 Delta » trouvé"));

    // Sauvegarde / rappel d'état (paramètre retrouvé par son nom, pas par sa position)
    juce::AudioProcessorParameter* depth = nullptr;
    for (auto* prm : params)
        if (prm->getName (64) == S ("2 Spectral : profondeur")) depth = prm;
    check (depth != nullptr, S ("Paramètre « 2 Spectral : profondeur » trouvé"));
    if (depth != nullptr)
    {
        const auto name = depth->getName (64);
        depth->setValueNotifyingHost (0.25f);
        juce::MemoryBlock state;
        plugin->getStateInformation (state);
        depth->setValueNotifyingHost (0.9f);
        plugin->setStateInformation (state.getData(), (int) state.getSize());
        check (std::abs (depth->getValue() - 0.25f) < 1.0e-3f, S ("Rappel d'état (") + name + ") : " + juce::String (depth->getValue(), 3));
    }

    // Interface graphique : l'hôte doit pouvoir l'ouvrir
    {
        check (plugin->hasEditor(), S ("Le plugin annonce une interface graphique"));
        std::unique_ptr<juce::AudioProcessorEditor> ed (plugin->createEditorAndMakeActive());
        check (ed != nullptr && ed->getWidth() >= 720 && ed->getHeight() >= 480,
               S ("Interface créée par l'hôte : ") + (ed != nullptr ? juce::String (ed->getWidth()) + " × " + juce::String (ed->getHeight()) : juce::String ("aucune")));
    }

    plugin->releaseResources();
    plugin.reset();
    std::printf ("\n%s\n", failures == 0 ? "LE PLUGIN PASSE LE TEST D'HÔTE" : "ÉCHECS AU TEST D'HÔTE");
    return failures == 0 ? 0 : 1;
}
