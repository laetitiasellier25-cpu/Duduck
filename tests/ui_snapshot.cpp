// =============================================================================
// Duduck — rendu de l'interface réelle en PNG (vérification visuelle).
// Fait passer un kick + une basse dans le processeur, rafraîchit l'éditeur
// comme le ferait son minuteur (60 Hz), puis photographie l'éditeur.
// Usage : triduck_ui_snapshot sortie.png [--shaper-off] [--intensity N] [--live] [--os N] [--pencil] [--edit] [--demo]
//                                        [--extra-ms N] [--trap] [--drawer] [--size LxH] [--delta] [--bypass]
//                                        [--calib MS]
//   --trap     : kick trap clippé et basse 808 à 140 BPM (sinon kick et basse « classiques » à 125 BPM)
//   --edit     : glisse un point de la courbe et en ajoute un à la souris (vérifie que l'éditeur répond)
//   --drawer   : ouvre le tiroir « basse restante »
//   --size     : taille de la fenêtre en pixels (sinon 1200 × 800, ou 1516 × 800 avec le tiroir)
//   --calib MS : test de calage allumé, une copie du kick sur la piste ; la clé arrive MS ms plus tard
// =============================================================================
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>
#include <cstdio>

namespace
{
constexpr double kPi = 3.14159265358979323846;

struct Lcg
{
    uint32_t s;
    explicit Lcg (uint32_t seed) : s (seed) {}
    double next() { s = s * 1664525u + 1013904223u; return ((s >> 8) * (1.0 / 16777216.0)) * 2.0 - 1.0; }
};

void addKick (std::vector<float>& buf, int onset, double fs, double gain, uint32_t seed)
{
    double phase = 0.0, prevNoise = 0.0;
    Lcg rng (seed);
    const int len = (int) (0.6 * fs);
    for (int n = 0; n < len && onset + n < (int) buf.size(); ++n)
    {
        const double t = n / fs;
        const double f = 45.0 + 115.0 * std::exp (-t / 0.03);
        phase += 2.0 * kPi * f / fs;
        const double env = std::min (1.0, t / 0.0005) * std::exp (-t / 0.12);
        const double nz = rng.next();
        const double click = (nz - prevNoise) * 0.5 * std::exp (-t / 0.0007) * 0.35;
        prevNoise = nz;
        buf[(size_t) (onset + n)] += (float) (gain * (std::sin (phase) * env * 0.85 + click));
    }
}

std::vector<float> makeBass (int total, double fs, double bpm)
{
    const double eighth = 60.0 / bpm / 2.0;
    const double notes[8] = { 55.0, 55.0, 110.0, 55.0, 49.0, 55.0, 65.41, 82.41 };
    std::vector<float> out ((size_t) total, 0.0f);
    double phase = 0.0, f0 = notes[0];
    const double glide = std::exp (-1.0 / (0.002 * fs));
    for (int n = 0; n < total; ++n)
    {
        const double t = n / fs;
        const int idx = (int) (t / eighth);
        const double tn = t - idx * eighth;
        f0 = notes[idx % 8] + glide * (f0 - notes[idx % 8]);
        phase += 2.0 * kPi * f0 / fs;
        if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        double s = 0.0;
        for (int h = 1; h <= 24; ++h)
        {
            const double r = h * f0 / 1500.0;
            s += std::sin (h * phase) / h / (1.0 + r * r);
        }
        const double accent = tn < 0.004 ? tn / 0.004 : std::exp (-(tn - 0.004) / 0.08);
        out[(size_t) n] = (float) (0.30 * s * (0.75 + 0.25 * accent));
    }
    return out;
}

// Matière trap (comme tests/main.cpp) : kick court et clippé (clic, knock 280 → 55 Hz, petit corps
// sub), 808 tenu avec knock de hauteur, saturation et slides
void addTrapKick (std::vector<float>& buf, int onset, double fs, uint32_t seed)
{
    double phase = 0.0, prevNoise = 0.0;
    Lcg rng (seed);
    const int len = (int) (0.26 * fs);
    for (int n = 0; n < len && onset + n < (int) buf.size(); ++n)
    {
        const double t = n / fs;
        const double f = 55.0 + (280.0 - 55.0) * std::exp (-t / 0.012);
        phase += 2.0 * kPi * f / fs;
        const double fade = t > 0.20 ? std::max (0.0, (0.26 - t) / 0.06) : 1.0;
        const double env = std::min (1.0, t / 0.0003) * std::exp (-t / 0.055) * fade;
        double x = std::tanh (4.2 * std::sin (phase) * env) / std::tanh (4.2);
        const double nz = rng.next();
        const double click = (nz - prevNoise) * 0.5 * std::exp (-t / 0.0012) * 0.5;
        prevNoise = nz;
        buf[(size_t) (onset + n)] += (float) std::clamp (0.9 * x + click, -0.966, 0.966);
    }
}

std::vector<float> make808Bass (int total, double fs, double bpm)
{
    struct Note { double beat, len, freq; bool slide; };
    static const Note notes[] = { { 0.0, 2.5, 55.00, false }, { 2.5, 1.5, 43.65, false },
                                  { 4.0, 2.5, 49.00, true },  { 6.5, 1.3, 41.20, false } };
    std::vector<float> out ((size_t) total, 0.0f);
    const double spb = 60.0 / bpm * fs;
    double phase = 0.0, fCur = notes[0].freq;
    for (int n = 0; n < total; ++n)
    {
        const double loopBeat = std::fmod (n / spb, 8.0);
        const Note* cur = nullptr;
        for (const auto& nt : notes)
            if (loopBeat >= nt.beat && loopBeat < nt.beat + nt.len) cur = &nt;
        if (cur == nullptr) continue;
        const double tn = (loopBeat - cur->beat) * 60.0 / bpm;
        const double tEnd = (cur->beat + cur->len - loopBeat) * 60.0 / bpm;
        if (cur->slide) fCur = cur->freq + std::exp (-1.0 / (0.08 * fs / 3.0)) * (fCur - cur->freq);
        else            fCur = cur->freq * (1.0 + std::exp (-tn / 0.015));
        phase += 2.0 * kPi * fCur / fs;
        if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        const double att = cur->slide ? 1.0 : std::min (1.0, tn / 0.002);
        const double rel = std::min (1.0, tEnd / 0.012);
        const double env = att * rel * (0.75 + 0.25 * std::exp (-tn / 0.12)) * std::exp (-tn / 3.0);
        const double s0 = std::sin (phase) * env;
        out[(size_t) n] = (float) (0.72 * (std::tanh (2.6 * s0 + 0.25) - std::tanh (0.25)) / std::tanh (2.6));
    }
    return out;
}

// Tête de lecture d'un hôte qui joue à 125 BPM (140 avec --trap) en 4/4
struct FakePlayHead : juce::AudioPlayHead
{
    double bpm = 125.0, ppq = 0.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setBpm (bpm);
        info.setPpqPosition (ppq);
        info.setPpqPositionOfLastBarStart (std::floor (ppq / 4.0) * 4.0);
        info.setTimeSignature (TimeSignature { 4, 4 });
        info.setIsPlaying (true);
        return info;
    }
};

bool savePng (juce::Component& c, const juce::File& file)
{
    const auto img = c.createComponentSnapshot (c.getLocalBounds(), true, 2.0f);
    file.deleteFile();
    juce::FileOutputStream out (file);
    juce::PNGImageFormat png;
    return out.openedOk() && png.writeImageToStream (img, out);
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf ("usage : triduck_ui_snapshot sortie.png [--shaper-off] [--intensity N] [--live] [--os N] [--pencil] [--edit] [--demo] [--extra-ms N] [--trap] [--drawer] [--size LxH] [--delta] [--bypass] [--calib MS]\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juceInit;
    bool shaperOff = false, live = false, pencil = false, edit = false, demo = false, use808 = false, drawer = false, delta = false, bypass = false, calib = false;
    int osIndex = 0, sizeW = 0, sizeH = 0;
    double extraMs = 0.0, intensity = -1.0, calibMs = 0.0;
    for (int i = 2; i < argc; ++i)
    {
        const juce::String a (argv[i]);
        if (a == "--shaper-off") shaperOff = true;
        if (a == "--live") live = true;
        if (a == "--pencil") pencil = true;
        if (a == "--edit") edit = true;
        if (a == "--demo") demo = true;
        if (a == "--drawer") drawer = true;
        if (a == "--delta") delta = true;
        if (a == "--bypass") bypass = true;
        if (a == "--trap" || a == "--808") use808 = true;
        if (a == "--os" && i + 1 < argc) osIndex = juce::String (argv[++i]).getIntValue();
        if (a == "--extra-ms" && i + 1 < argc) extraMs = juce::String (argv[++i]).getDoubleValue();
        if (a == "--intensity" && i + 1 < argc) intensity = juce::String (argv[++i]).getDoubleValue();
        if (a == "--calib" && i + 1 < argc) { calib = drawer = true; calibMs = juce::String (argv[++i]).getDoubleValue(); }
        if (a == "--size" && i + 1 < argc)
        {
            const juce::String v (argv[++i]);
            sizeW = v.upToFirstOccurrenceOf ("x", false, true).getIntValue();
            sizeH = v.fromFirstOccurrenceOf ("x", false, true).getIntValue();
        }
    }

    // Un projet de la v0.10 : seuil du comp, mode Live, courbe pensée pour 1/16 → intensité, Live, courbe recalée sur 1/8
    {
        TriDuckAudioProcessor old;
        juce::XmlElement xml ("TriDuckParams");
        auto param = [&xml] (const char* id, double v) { auto* e = xml.createNewChildElement ("PARAM"); e->setAttribute ("id", id); e->setAttribute ("value", v); };
        param ("compThr", -30.0); param ("procMode", 0.0); param ("shLength", 1.0); param ("specAmount", 7.0);
        xml.createNewChildElement ("Courbe")->setAttribute ("points", "0 1 0;0.0048 0 0;0.0288 0 0;0.27 1 0;1 1 0");
        juce::MemoryBlock mb;
        juce::AudioProcessor::copyXmlToBinary (xml, mb);
        old.setStateInformation (mb.getData(), (int) mb.getSize());
        const float in = old.apvts.getRawParameterValue ("compInt")->load(), lv = old.apvts.getRawParameterValue ("liveMode")->load();
        const float dp = old.apvts.getRawParameterValue ("specAmount")->load();
        const auto c = old.getCurve();
        const bool ok = std::abs (in - 60.0f) < 0.01f && lv > 0.5f && std::abs (dp - 7.0f) < 0.01f && c.size() == 5
                        && std::abs (c[1].x - 0.0024f) < 1e-4f && std::abs (c[2].x - 0.0144f) < 1e-4f && std::abs (c[3].x - 0.135f) < 1e-4f;
        std::printf ("  projet v0.10 relu : intensité %.0f %%, Live %s, courbe %.4f %.4f %.4f : %s\n", in, lv > 0.5f ? "oui" : "non",
                     c.size() > 3 ? c[1].x : 0.0f, c.size() > 3 ? c[2].x : 0.0f, c.size() > 3 ? c[3].x : 0.0f, ok ? "OK" : "ÉCHEC");
        if (! ok) return 1;
    }

    const double fs = 44100.0, bpm = use808 ? 140.0 : 125.0;
    const int block = 512;
    // s'arrête 90 ms après le kick du 9e temps : la coupe du spectral est visible sur la capture
    const int total = (int) ((8.0 * 60.0 / bpm + 0.09 + extraMs * 0.001) * fs);

    std::vector<float> kick ((size_t) total, 0.0f);
    const double beat = 60.0 / bpm;
    if (use808)
    {
        uint32_t seed = 1;
        for (int loop = 0; loop < 4; ++loop)
            for (double kb : { 0.0, 0.75, 2.5, 4.0, 4.75, 6.5, 7.25 })
            {
                const int on = (int) std::lround ((loop * 8.0 + kb) * beat * fs);
                if (on < total) addTrapKick (kick, on, fs, seed++);
            }
    }
    else
        for (int b = 0; b < 16; ++b)
        {
            const int on = (int) std::lround (b * beat * fs);
            if (on >= total) break;
            addKick (kick, on, fs, 1.0, (uint32_t) b + 1);
        }
    auto bass = use808 ? make808Bass (total, fs, bpm) : makeBass (total, fs, bpm);
    if (calib)       // une copie du kick sur la piste de la basse ; la clé arrive calibMs plus tard
    {
        const int d = (int) std::lround (std::abs (calibMs) * 0.001 * fs);
        std::vector<float> late ((size_t) total, 0.0f);
        for (int n = 0; n < total; ++n)
        {
            const int src = calibMs >= 0.0 ? n : n - d;
            if (src >= 0) bass[(size_t) n] += 0.8f * kick[(size_t) src];
            const int k = calibMs >= 0.0 ? n - d : n;
            late[(size_t) n] = k >= 0 ? kick[(size_t) k] : 0.0f;
        }
        kick = late;
    }

    TriDuckAudioProcessor proc;
    proc.setRateAndBufferSizeDetails (fs, block);
    proc.prepareToPlay (fs, block);
    auto setParam = [&proc] (const char* id, float value)
    {
        if (auto* p = proc.apvts.getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (value));
    };
    if (shaperOff) setParam ("shOn", 0.0f);
    if (intensity >= 0.0) setParam ("compInt", (float) intensity);
    if (live) setParam ("liveMode", 1.0f);
    if (delta) setParam ("delta", 1.0f);
    if (bypass) setParam ("ab", 1.0f);
    if (osIndex > 0) setParam ("os", (float) osIndex);
    if (demo)   // une courbe « réglée à la main » : chute, maintien, remontée arrondie
        proc.setCurve ({ { 0.0f, 1.0f, 0.0f }, { 0.003f, 0.0f, 0.0f }, { 0.035f, 0.0f, 0.55f },
                         { 0.21f, 0.9f, 0.0f }, { 0.31f, 1.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } });
    FakePlayHead playHead;
    playHead.bpm = bpm;
    proc.setPlayHead (&playHead);

    std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditorAndMakeActive());
    auto* editor = dynamic_cast<TriDuckEditor*> (ed.get());
    if (editor == nullptr) { std::printf ("pas d'éditeur\n"); return 1; }
    editor->setVisible (true);
    if (drawer) editor->setDrawerForTests (true);
    editor->setSize (sizeW > 0 ? sizeW : TriDuckEditor::kBaseWidth + (drawer ? TriDuckEditor::kDrawerWidth : 0),
                     sizeH > 0 ? sizeH : TriDuckEditor::kBaseHeight);
    std::printf ("  fenêtre : %d × %d\n", editor->getWidth(), editor->getHeight());

    // Trouve un bouton par son texte
    auto findButton = [&] (const char* text) -> juce::TextButton*
    {
        juce::TextButton* btn = nullptr;
        std::function<void (juce::Component&)> find = [&] (juce::Component& c)
        {
            for (auto* ch : c.getChildren())
            {
                if (auto* b = dynamic_cast<juce::TextButton*> (ch))
                    if (b->getButtonText() == juce::String::fromUTF8 (text)) btn = b;
                find (*ch);
            }
        };
        find (*editor);
        return btn;
    };
    if (calib)
    {
        auto* t = findButton ("Tester");
        if (t == nullptr) { std::printf ("bouton Tester introuvable\n"); return 1; }
        t->setToggleState (true, juce::dontSendNotification);
        if (t->onClick) t->onClick();
    }

    juce::AudioBuffer<float> io (4, block);
    juce::MidiBuffer midi;
    const int refreshEvery = (int) (fs / 60.0);
    int sinceRefresh = 0;
    for (int pos = 0; pos < total; pos += block)
    {
        const int n = std::min (block, total - pos);
        io.setSize (4, n, false, false, true);
        for (int ch = 0; ch < 2; ++ch)
        {
            io.copyFrom (ch, 0, bass.data() + pos, n);
            io.copyFrom (ch + 2, 0, kick.data() + pos, n);
        }
        playHead.ppq = pos / (60.0 * fs / bpm);
        proc.processBlock (io, midi);
        sinceRefresh += n;
        if (sinceRefresh >= refreshEvery) { editor->refreshNow(); sinceRefresh = 0; }
    }
    for (int i = 0; i < 3; ++i) editor->refreshNow();

    // Trouve un composant par le début de son info-bulle (les vues sont internes à l'éditeur)
    auto findByTooltip = [&] (const char* prefix) -> juce::Component*
    {
        juce::Component* found = nullptr;
        std::function<void (juce::Component&)> walk = [&] (juce::Component& c)
        {
            for (auto* ch : c.getChildren())
            {
                if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (ch))
                    if (found == nullptr && t->getTooltip().startsWith (juce::String::fromUTF8 (prefix))) found = ch;
                walk (*ch);
            }
        };
        walk (*editor);
        return found;
    };

    // Souris simulée sur la vue du shaper, à la même échelle qu'elle : x de 6 px à largeur − 6 ;
    // gain en dB : 0 dB à 10 px du haut, −30 dB à 20 px du bas, −∞ à 10 px du bas (linéaire en gain en dessous)
    auto* view = findByTooltip ("Glisse les points");
    if (view == nullptr) { std::printf ("vue du shaper introuvable\n"); return 1; }
    const float vw = (float) view->getWidth(), vh = (float) view->getHeight();
    const auto plot = juce::Rectangle<float> (6.0f, 10.0f, vw - 12.0f, vh - 20.0f);
    auto yOfGain = [vh] (float gn)
    {
        const double g30 = 0.031622776601683794;
        const float yTop = 10.0f, y30 = vh - 20.0f, yInf = vh - 10.0f;
        if (gn >= g30) return yTop + (float) (-20.0 * std::log10 (std::min (1.0, (double) gn)) / 30.0) * (y30 - yTop);
        return y30 + (float) (1.0 - std::max (0.0, (double) gn) / g30) * (yInf - y30);
    };
    auto at = [plot, yOfGain] (float xn, float gn) { return juce::Point<float> (plot.getX() + plot.getWidth() * xn, yOfGain (gn)); };
    auto src = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    auto ev = [&] (juce::Point<float> p, juce::Point<float> down, int clicks, bool dragged)
    {
        return juce::MouseEvent (src, p, juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 view, view, now, down, now, clicks, dragged);
    };
    auto curveText = [&proc]
    {
        juce::String s;
        for (auto& q : proc.getCurve()) s << "(" << juce::String (q.x, 3) << " " << juce::String (q.y, 2) << ") ";
        return s;
    };

    if (pencil)
    {
        juce::TextButton* btn = findButton ("Crayon");
        if (btn == nullptr) { std::printf ("bouton Crayon introuvable\n"); return 1; }
        btn->setToggleState (true, juce::dontSendNotification);
        if (btn->onClick) btn->onClick();

        // un trait de crayon tremblé : tombe à zéro, remonte en ondulant (pas de 2 px, comme une vraie souris)
        auto shape = [] (float x) { return x < 0.08f ? 0.0f : juce::jlimit (0.0f, 1.0f, 0.04f + 0.96f * (1.0f - std::exp (-(x - 0.08f) / 0.12f)) + 0.03f * std::sin (x * 61.0f)); };
        const auto p0 = at (0.0f, shape (0.0f));
        view->mouseDown (ev (p0, p0, 1, false));
        const int steps = (int) (plot.getWidth() / 2.0f);
        for (int k = 1; k <= steps; ++k)
        {
            const float x = (float) k / (float) steps;
            view->mouseDrag (ev (at (x, shape (x)), p0, 1, true));
        }
        view->mouseUp (ev (at (1.0f, shape (1.0f)), p0, 1, true));
        editor->refreshNow();
        std::printf ("  trait de crayon : %d points après simplification : %s\n", (int) proc.getCurve().size(), curveText().toRawUTF8());
        if (proc.getCurve().size() < 3 || proc.getCurve().size() > 8) return 1;
    }

    if (edit)
    {
        std::printf ("  courbe avant : %s\n", curveText().toRawUTF8());
        // 1) glisse le 3e point (fin du maintien) vers la droite et un peu vers le haut
        const auto pts0 = proc.getCurve();
        const auto p0 = at (pts0[2].x, pts0[2].y), p1 = at (pts0[2].x + 0.12f, 0.2f);
        view->mouseDown (ev (p0, p0, 1, false));
        view->mouseDrag (ev (p1, p0, 1, true));
        view->mouseUp (ev (p1, p0, 1, true));
        // 2) double-clic dans le vide : nouveau point
        const auto p2 = at (0.7f, 0.55f);
        view->mouseDoubleClick (ev (p2, p2, 2, false));
        editor->refreshNow();

        const auto pts1 = proc.getCurve();
        std::printf ("  courbe après : %s\n", curveText().toRawUTF8());
        const bool moved = std::abs (pts1[2].x - (pts0[2].x + 0.12f)) < 0.01f && std::abs (pts1[2].y - 0.2f) < 0.02f;
        const bool added = pts1.size() == pts0.size() + 1;
        std::printf ("  point glissé : %s · point ajouté : %s\n", moved ? "oui" : "NON", added ? "oui" : "NON");
        if (! moved || ! added) return 1;

        // la courbe est sauvegardée avec le projet et rechargée à l'identique
        juce::MemoryBlock mb;
        proc.getStateInformation (mb);
        TriDuckAudioProcessor other;
        other.setStateInformation (mb.getData(), (int) mb.getSize());
        const auto pts2 = other.getCurve();
        bool same = pts2.size() == pts1.size();
        for (size_t i = 0; same && i < pts1.size(); ++i)
            same = std::abs (pts2[i].x - pts1[i].x) < 1.0e-4f && std::abs (pts2[i].y - pts1[i].y) < 1.0e-4f && std::abs (pts2[i].c - pts1[i].c) < 1.0e-3f;
        std::printf ("  courbe rechargée depuis l'état du projet : %s\n", same ? "identique" : "DIFFÉRENTE");
        if (! same) return 1;
    }

    const bool ok = savePng (*editor, juce::File::getCurrentWorkingDirectory().getChildFile (juce::String (argv[1])));
    std::printf ("%s %s\n", ok ? "écrit :" : "échec :", argv[1]);
    ed.reset();
    proc.releaseResources();
    return ok ? 0 : 1;
}
