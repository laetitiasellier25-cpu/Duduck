// =============================================================================
// Duduck v0.11 — tests hors plugin et rendus audio avant/après
// Usage : triduck_tests [dossier_de_sortie]
// =============================================================================
#include "TriDuckDSP.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

using namespace triduck;
using Buf = std::vector<float>;

static int g_failures = 0;
static constexpr float kMixGain = 0.45f;   // -7 dB sur les mixages kick + 808 : aucun écrêtage
static constexpr float kBassGain = 0.7f;   // -3 dB sur la basse seule : un EQ sur une basse saturée peut monter ses crêtes
static void check (bool ok, const char* what)
{
    std::printf ("  [%s] %s\n", ok ? "OK " : "ECHEC", what);
    if (! ok) ++g_failures;
}

// ----------------------------------------------------------------------------- WAV 24 bits
static bool writeWav (const std::string& path, const Buf& L, const Buf& R, int fs)
{
    std::ofstream f (path, std::ios::binary);
    if (! f) return false;
    const uint32_t n = (uint32_t) L.size(), ch = 2, bps = 3;
    const uint32_t dataBytes = n * ch * bps;
    auto w32 = [&] (uint32_t v) { f.write ((const char*) &v, 4); };
    auto w16 = [&] (uint16_t v) { f.write ((const char*) &v, 2); };
    f.write ("RIFF", 4); w32 (36 + dataBytes); f.write ("WAVE", 4);
    f.write ("fmt ", 4); w32 (16); w16 (1); w16 ((uint16_t) ch); w32 ((uint32_t) fs);
    w32 ((uint32_t) fs * ch * bps); w16 ((uint16_t) (ch * bps)); w16 (24);
    f.write ("data", 4); w32 (dataBytes);
    for (uint32_t i = 0; i < n; ++i)
        for (int c = 0; c < 2; ++c)
        {
            const float s = std::clamp (c == 0 ? L[i] : R[i], -1.0f, 1.0f);
            const int32_t v = (int32_t) std::lround (s * 8388607.0);
            const unsigned char b[3] = { (unsigned char) (v & 0xff), (unsigned char) ((v >> 8) & 0xff),
                                         (unsigned char) ((v >> 16) & 0xff) };
            f.write ((const char*) b, 3);
        }
    return true;
}

// ----------------------------------------------------------------------------- Signaux de test
struct Lcg
{
    uint32_t s;
    explicit Lcg (uint32_t seed) : s (seed) {}
    double next() { s = s * 1664525u + 1013904223u; return ((s >> 8) * (1.0 / 16777216.0)) * 2.0 - 1.0; }
};

// Kick synthétique : sinus à glissement de hauteur (160 → 45 Hz) + clic bref
static void addKick (Buf& buf, int onset, double fs, double gain, uint32_t seed)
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
        const double body = std::sin (phase) * env * 0.85;
        const double nz = rng.next();
        const double click = (nz - prevNoise) * 0.5 * std::exp (-t / 0.0007) * 0.35;
        prevNoise = nz;
        buf[(size_t) (onset + n)] += (float) (gain * (body + click));
    }
}

// Basse tenue : dent de scie additive (24 harmoniques), croches liées, petit glissé de 2 ms
static Buf makeBass (int total, double fs, double bpm)
{
    const double eighth = 60.0 / bpm / 2.0;
    const double notes[8] = { 55.0, 55.0, 110.0, 55.0, 49.0, 55.0, 65.41, 82.41 };
    Buf out ((size_t) total, 0.0f);
    double phase = 0.0, fs_ = notes[0];
    const double glide = std::exp (-1.0 / (0.002 * fs));
    for (int n = 0; n < total; ++n)
    {
        const double t = n / fs;
        const int idx = (int) (t / eighth);
        const double tn = t - idx * eighth;
        fs_ = notes[idx % 8] + glide * (fs_ - notes[idx % 8]);
        phase += 2.0 * kPi * fs_ / fs;
        if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        double s = 0.0;
        for (int h = 1; h <= 24; ++h)
        {
            const double r = h * fs_ / 1500.0;
            s += std::sin (h * phase) / h / (1.0 + r * r);
        }
        const double accent = tn < 0.004 ? tn / 0.004 : std::exp (-(tn - 0.004) / 0.08);
        out[(size_t) n] = (float) (0.30 * s * (0.75 + 0.25 * accent));
    }
    return out;
}

struct Scene
{
    double fs = 44100.0, bpm = 125.0;
    int total = 0;
    Buf kick, bass;
    std::vector<int> onsets;        // kicks pleins
    int ghostOnset = -1;            // kick fantôme (-12 dB)
};

static Scene makeScene (double fs, double seconds)
{
    Scene s;
    s.fs = fs;
    s.total = (int) (seconds * fs);
    s.kick.assign ((size_t) s.total, 0.0f);
    const double beat = 60.0 / s.bpm;
    uint32_t seed = 1;
    for (int b = 0; b < 64; ++b)
    {
        const int on = (int) std::lround (b * beat * fs);
        if (on + (int) (0.3 * fs) >= s.total) break;
        addKick (s.kick, on, fs, 1.0, seed++);
        s.onsets.push_back (on);
    }
    // Un kick en contretemps (rythme cassé) et un kick fantôme plus faible
    const int off = (int) std::lround (14.5 * beat * fs);
    if (off + (int) (0.3 * fs) < s.total) { addKick (s.kick, off, fs, 1.0, 999); s.onsets.push_back (off); }
    const int ghost = (int) std::lround (7.5 * beat * fs);
    if (ghost + (int) (0.3 * fs) < s.total) { addKick (s.kick, ghost, fs, 0.25, 777); s.ghostOnset = ghost; }
    std::sort (s.onsets.begin(), s.onsets.end());
    s.bass = makeBass (s.total, fs, s.bpm);
    return s;
}

// ----------------------------------------------------------------------------- Matière trap / drill (2026)
// Kick de trap actuel : COURT (≈ 0,25 s), c'est le 808 qui tient le sub. Trois couches comme en
// prod : clic aigu (bruit dérivé, 1–2 ms), « knock » (chute de hauteur 280 → fBody Hz en ≈ 12 ms,
// le punch de 80 à 150 Hz) et un petit corps sub (τ 55 ms) ; saturé puis clippé à −0,3 dBFS.
static void addTrapKick (Buf& buf, int onset, double fs, double fBody = 55.0, double gain = 1.0, uint32_t seed = 1)
{
    double phase = 0.0, prevNoise = 0.0;
    Lcg rng (seed);
    const int len = (int) (0.26 * fs);
    for (int n = 0; n < len && onset + n < (int) buf.size(); ++n)
    {
        const double t = n / fs;
        const double f = fBody + (280.0 - fBody) * std::exp (-t / 0.012);
        phase += 2.0 * kPi * f / fs;
        const double fade = t > 0.20 ? std::max (0.0, (0.26 - t) / 0.06) : 1.0;
        const double env = std::min (1.0, t / 0.0003) * std::exp (-t / 0.055) * fade;
        double x = std::tanh (4.2 * std::sin (phase) * env) / std::tanh (4.2);
        const double nz = rng.next();
        const double click = (nz - prevNoise) * 0.5 * std::exp (-t / 0.0012) * 0.5;
        prevNoise = nz;
        x = std::clamp (0.9 * x + click, -0.966, 0.966);
        buf[(size_t) (onset + n)] += (float) (gain * x);
    }
}

// 808 actuel : sinus avec « knock » de hauteur au départ de chaque note (+1 octave, τ 15 ms),
// saturation (harmoniques 2 et 3, pour passer sur les petits haut-parleurs), longue tenue, slides
// (portamento 80 ms) en legato. Motif en la mineur sur 2 mesures : A1 tenu (le kick du 3e
// double-croche pointé tombe dessus), F1, slide vers G1, E1 puis un court silence.
struct Note808 { double beat, len, freq; bool slide; };
static Buf make808Bass (int total, double fs, double bpm, double startBeat = 0.0)
{
    static const Note808 notes[] = { { 0.0, 2.5, 55.00, false }, { 2.5, 1.5, 43.65, false },
                                     { 4.0, 2.5, 49.00, true },  { 6.5, 1.3, 41.20, false } };
    Buf out ((size_t) total, 0.0f);
    const double spb = 60.0 / bpm * fs;
    double phase = 0.0, fCur = notes[0].freq;
    const double drive = 2.6, bias = 0.25;
    for (int n = 0; n < total; ++n)
    {
        const double beat = n / spb - startBeat;
        if (beat < 0.0) continue;
        const double loopBeat = std::fmod (beat, 8.0);
        const Note808* cur = nullptr;
        for (const auto& nt : notes)
            if (loopBeat >= nt.beat && loopBeat < nt.beat + nt.len) cur = &nt;
        if (cur == nullptr) continue;
        const double tn = (loopBeat - cur->beat) * 60.0 / bpm;
        const double tEnd = (cur->beat + cur->len - loopBeat) * 60.0 / bpm;
        if (cur->slide)
            fCur = cur->freq + std::exp (-1.0 / (0.08 * fs / 3.0)) * (fCur - cur->freq);   // ≈ 80 ms
        else
            fCur = cur->freq * (1.0 + std::exp (-tn / 0.015));                             // knock
        phase += 2.0 * kPi * fCur / fs;
        if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        const double att = cur->slide ? 1.0 : std::min (1.0, tn / 0.002);
        const double rel = std::min (1.0, tEnd / 0.012);                                   // anti-clic
        const double env = att * rel * (0.75 + 0.25 * std::exp (-tn / 0.12)) * std::exp (-tn / 3.0);
        const double s0 = std::sin (phase) * env;
        const double y = (std::tanh (drive * s0 + bias) - std::tanh (bias)) / std::tanh (drive);
        out[(size_t) n] = (float) (0.72 * y);
    }
    return out;
}

// Scène trap à 140 BPM. Kicks sur 0, 0,75, 2,5, 4, 4,75, 6,5 et 7,25 temps de chaque paire de
// mesures : 4 tombent avec une nouvelle note de 808, 3 sur un 808 déjà tenu. Le kick est accordé
// sur la tonique (A1, 55 Hz) ; le 808 joue A1, F1 (43,7 Hz), G1 (49 Hz) et E1 (41,2 Hz).
static Scene makeTrapScene (double fs, double seconds)
{
    Scene s;
    s.fs = fs;
    s.bpm = 140.0;
    s.total = (int) (seconds * fs);
    s.kick.assign ((size_t) s.total, 0.0f);
    const double spb = 60.0 / s.bpm * fs;
    const double startBeat = 1.0;                          // un temps de silence au début
    uint32_t seed = 1;
    for (int loop = 0; loop < 64; ++loop)
        for (double kb : { 0.0, 0.75, 2.5, 4.0, 4.75, 6.5, 7.25 })
        {
            const int on = (int) std::lround ((startBeat + loop * 8.0 + kb) * spb);
            if (on + (int) (0.5 * fs) >= s.total) continue;
            addTrapKick (s.kick, on, fs, 55.0, 1.0, seed++);
            s.onsets.push_back (on);
        }
    s.bass = make808Bass (s.total, fs, s.bpm, startBeat);
    return s;
}

// Attaques suivies d'au moins minGapMs sans autre kick (pour mesurer le retour du 808)
static std::vector<int> onsetsWithGap (const std::vector<int>& on, double fs, double minGapMs)
{
    std::vector<int> r;
    for (size_t i = 0; i < on.size(); ++i)
        if (i + 1 >= on.size() || on[i + 1] - on[i] >= (int) (minGapMs * 0.001 * fs)) r.push_back (on[i]);
    return r;
}

// ----------------------------------------------------------------------------- Traitement
// Réglages par défaut du plugin v0.11 : Linéaire, comp à mix 50 %, attaque du spectral au plus rapide, shaper en 1/8
// avec sa courbe (les autres tests gardent les réglages du cœur DSP)
static Params pluginDefaults()
{
    Params p;
    p.mode = 2;
    p.compMix = 0.5f;
    p.specAttackMs = 0.1f;
    p.shRate = 2;
    return p;
}

static Buf processMono (const Buf& main, const Buf* key, double fs, const Params& p, int& latency,
                        int blockSize = 512, int* triggers = nullptr, double* seconds = nullptr,
                        uint32_t randomBlocksSeed = 0, std::vector<int64_t>* onsetsOut = nullptr)
{
    Engine e;
    e.prepare (fs);
    if (p.shRate == 2)                    // la courbe du plugin pour 1/8 (mêmes durées que celle du cœur en 1/16)
    {
        std::vector<float> table ((size_t) CurveTable::kSize);
        renderCurve (defaultCurveEighth(), table.data(), CurveTable::kSize);
        e.curve.publish (table.data());
    }
    e.snapToParams (p);
    latency = e.getLatencySamples();
    Buf out (main.size(), 0.0f);
    Lcg rng (randomBlocksSeed ? randomBlocksSeed : 1);
    const auto t0 = std::chrono::steady_clock::now();
    size_t i = 0;
    while (i < main.size())
    {
        int bs = blockSize;
        if (randomBlocksSeed) bs = 1 + (int) ((rng.next() * 0.5 + 0.5) * 700.0);
        const int n = (int) std::min ((size_t) bs, main.size() - i);
        const float* k = key != nullptr ? key->data() + i : nullptr;
        e.process (main.data() + i, nullptr, k, nullptr, out.data() + i, nullptr, n, p);
        i += (size_t) n;
    }
    const auto t1 = std::chrono::steady_clock::now();
    if (seconds) *seconds = std::chrono::duration<double> (t1 - t0).count();
    if (triggers) *triggers = e.getShaperTriggerCount();
    if (onsetsOut)
    {
        const auto& sh = e.getShaper();
        const int n = std::min (sh.triggerCount, (int) sh.recentOnsets.size());
        onsetsOut->assign (sh.recentOnsets.begin(), sh.recentOnsets.begin() + n);
    }
    return out;
}

static Buf alignOut (const Buf& y, int latency)  // à appeler APRÈS processMono (ordre d'évaluation !)
{
    Buf a (y.size(), 0.0f);
    for (size_t i = 0; i + (size_t) latency < y.size(); ++i) a[i] = y[i + (size_t) latency];
    return a;
}

static double energy (const Buf& x, int a, int b)
{
    double e = 0.0;
    a = std::max (a, 0); b = std::min (b, (int) x.size());
    for (int i = a; i < b; ++i) e += (double) x[(size_t) i] * x[(size_t) i];
    return e;
}

// Baisse moyenne (dB) de la basse traitée vs sèche, dans une fenêtre relative aux kicks
static double meanReductionDb (const Buf& dry, const Buf& proc, const std::vector<int>& onsets,
                               double fs, double fromMs, double toMs)
{
    double sum = 0.0;
    int count = 0;
    for (int on : onsets)
    {
        const int a = on + (int) (fromMs * 0.001 * fs), b = on + (int) (toMs * 0.001 * fs);
        if (b >= (int) dry.size() - 10) continue;
        const double ed = energy (dry, a, b), ep = energy (proc, a, b);
        if (ed <= 0.0) continue;
        sum += 10.0 * std::log10 ((ep + 1e-20) / ed);
        ++count;
    }
    return count ? sum / count : 0.0;
}

static Buf highpass8k (const Buf& x, double fs)
{
    Biquad a, b;
    a.setHighpass (fs, 8000.0, 0.7071);
    b.setHighpass (fs, 8000.0, 0.7071);
    Buf y (x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = (float) b.process (a.process (x[i]));
    return y;
}

static double hfLevelDb (const Buf& x, const std::vector<int>& onsets, double fs)
{
    const Buf h = highpass8k (x, fs);
    double e = 0.0;
    long n = 0;
    for (int on : onsets)
    {
        const int a = on - (int) (0.005 * fs), b = on + (int) (0.060 * fs);
        e += energy (h, a, b);
        n += b - a;
    }
    return 10.0 * std::log10 (e / std::max (1L, n) + 1e-20);
}

// ----------------------------------------------------------------------------- Tests
// Latences attendues du spectral (4096 points d'analyse à 44,1/48 kHz, proportionnel au-delà)
static int analysisSize (double fs) { return fs <= 50000.0 ? 4096 : (fs <= 100000.0 ? 8192 : 16384); }
static int normalLatency (double fs) { const int na = analysisSize (fs); return na / 4 + na / 8; }
static int linearLatency (double fs) { const int na = analysisSize (fs); return normalLatency (fs) + na / 2 - 1; }

static void testLatency (double fs, int mode = 1)
{
    Params p;
    p.mode = mode;
    const int total = (int) (0.5 * fs);
    Buf x ((size_t) total, 0.0f);
    x[1000] = 1.0f;
    Buf key ((size_t) total, 0.0f);
    int lat = 0;
    const Buf y = processMono (x, &key, fs, p, lat);
    int arg = 0;
    float mx = 0.0f;
    for (int i = 0; i < total; ++i)
        if (std::abs (y[(size_t) i]) > mx) { mx = std::abs (y[(size_t) i]); arg = i; }
    char msg[200];
    const int expected = mode == 2 ? linearLatency (fs) : normalLatency (fs);
    std::snprintf (msg, sizeof msg, "Latence %s à %.0f Hz : annoncée %d éch. (%.1f ms), mesurée %d éch., amplitude %.6f",
                   mode == 2 ? "Linéaire" : "Normal", fs, lat, 1000.0 * lat / fs, arg - 1000, mx);
    check (arg - 1000 == lat && lat == expected && std::abs (mx - 1.0f) < 1.0e-4f, msg);
}

static void testNull (double fs, int mode = 1)
{
    const int total = (int) (2.0 * fs);
    Buf x ((size_t) total), key ((size_t) total);
    Lcg r1 (11), r2 (22);
    for (int i = 0; i < total; ++i) { x[(size_t) i] = (float) (0.5 * r1.next()); key[(size_t) i] = (float) (0.8 * r2.next()); }

    auto nullError = [&] (const Params& p, const Buf* k)
    {
        int lat = 0;
        const Buf y = processMono (x, k, fs, p, lat);
        double maxErr = 0.0;
        for (int i = lat; i < total; ++i)
            maxErr = std::max (maxErr, (double) std::abs (y[(size_t) i] - x[(size_t) (i - lat)]));
        return 20.0 * std::log10 (maxErr / 0.5 + 1e-30);
    };

    Params off;
    off.mode = mode;
    off.compOn = off.spectralOn = off.shaperOn = false;
    const double e1 = nullError (off, &key);
    Params on;
    on.mode = mode;
    Buf silent ((size_t) total, 0.0f);
    const double e2 = nullError (on, &silent);
    const double e3 = nullError (on, nullptr);
    char msg[200];
    std::snprintf (msg, sizeof msg, "Null test (%s, %.0f Hz), modules coupés + clé active : erreur %.1f dB", mode == 2 ? "Linéaire" : "Normal", fs, e1);
    check (e1 < -120.0, msg);
    std::snprintf (msg, sizeof msg, "Null test (%s), modules actifs + clé muette : erreur %.1f dB", mode == 2 ? "Linéaire" : "Normal", e2);
    check (e2 < -120.0, msg);
    std::snprintf (msg, sizeof msg, "Null test (%s), sans sidechain branché : erreur %.1f dB", mode == 2 ? "Linéaire" : "Normal", e3);
    check (e3 < -120.0, msg);
}

static void testBlockIndependence (const Scene& s)
{
    Params p;
    int lat = 0;
    const Buf a = processMono (s.bass, &s.kick, s.fs, p, lat, 4096);
    const Buf b = processMono (s.bass, &s.kick, s.fs, p, lat, 1);
    const Buf c = processMono (s.bass, &s.kick, s.fs, p, lat, 0, nullptr, nullptr, 4242);
    double d1 = 0.0, d2 = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
    {
        d1 = std::max (d1, (double) std::abs (a[i] - b[i]));
        d2 = std::max (d2, (double) std::abs (a[i] - c[i]));
    }
    char msg[200];
    std::snprintf (msg, sizeof msg, "Indépendance à la taille de buffer (1, 4096, aléatoire) : écart max %.3g", std::max (d1, d2));
    check (d1 == 0.0 && d2 == 0.0, msg);
}

int main (int argc, char** argv)
{
    const std::string outDir = argc > 1 ? argv[1] : "renders";
    std::printf ("Duduck v0.11 — tests du cœur DSP\n\n1. Latence\n");
    for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 }) { testLatency (fs, 1); testLatency (fs, 2); }

    std::printf ("\n2. Null tests\n");
    testNull (44100.0);
    testNull (96000.0);
    testNull (44100.0, 2);

    const Scene s = makeScene (44100.0, 8.4);
    std::printf ("\n3. Robustesse\n");
    testBlockIndependence (s);

    // ------------------------------------------------------------------ rendus (kick trap + 808)
    const Scene s8 = makeTrapScene (44100.0, 10.4);
    const std::vector<int> s8free = onsetsWithGap (s8.onsets, s8.fs, 600.0);   // kicks suivis de 600 ms libres
    std::printf ("\n4. Rendus et mesures (kick trap court et clippé → 808 tenu, 140 BPM, %zu kicks, réglages du plugin)\n", s8.onsets.size());
    {
        std::ofstream k (outDir + "/kicks.txt");
        for (int o : s8.onsets) k << o << "\n";
    }
    struct Config { const char* name; bool comp, spec, shaper; };
    const Config configs[] = { { "2_comp_seul", true, false, false },
                               { "3_spectral_seul", false, true, false },
                               { "4_shaper_seul", false, false, true },
                               { "5_chaine_complete", true, true, true } };

    // Sec
    {
        Buf mix (s8.kick.size());
        for (size_t i = 0; i < mix.size(); ++i) mix[i] = kMixGain * (s8.kick[i] + s8.bass[i]);
        writeWav (outDir + "/1_sec_kick_basse.wav", mix, mix, (int) s8.fs);
        Buf bassOut (s8.bass.size());
        for (size_t i = 0; i < bassOut.size(); ++i) bassOut[i] = kBassGain * s8.bass[i];
        writeWav (outDir + "/basse_sec.wav", bassOut, bassOut, (int) s8.fs);
        writeWav (outDir + "/kick.wav", s8.kick, s8.kick, (int) s8.fs);
    }

    std::printf ("\n  %-20s %10s %10s %10s %10s %10s %12s\n", "Configuration", "-10..0", "0..50", "50..150",
                 "150..250", "300..450", "HF >8k (dBFS)");
    std::printf ("  %-20s %10s %10s %10s %10s %10s %12.1f\n", "sec", "-", "-", "-", "-", "-", hfLevelDb (s8.bass, s8.onsets, s8.fs));

    double chainSeconds = 0.0;
    for (const auto& c : configs)
    {
        Params p = pluginDefaults();
        p.compOn = c.comp; p.spectralOn = c.spec; p.shaperOn = c.shaper;
        int lat = 0, trig = 0;
        double secs = 0.0;
        const Buf raw = processMono (s8.bass, &s8.kick, s8.fs, p, lat, 512, &trig, &secs);
        const Buf y = alignOut (raw, lat);
        if (c.comp && c.spec && c.shaper) chainSeconds = secs;
        (void) trig;

        bool finite = true;
        for (float v : y) if (! std::isfinite (v)) { finite = false; break; }
        if (! finite) { std::printf ("  %s : valeurs non finies !\n", c.name); ++g_failures; }

        std::printf ("  %-20s %10.1f %10.1f %10.1f %10.1f %10.1f %12.1f\n", c.name,
                     meanReductionDb (s8.bass, y, s8.onsets, s8.fs, -10, 0),
                     meanReductionDb (s8.bass, y, s8.onsets, s8.fs, 0, 50),
                     meanReductionDb (s8.bass, y, s8.onsets, s8.fs, 50, 150),
                     meanReductionDb (s8.bass, y, s8.onsets, s8.fs, 150, 250),
                     meanReductionDb (s8.bass, y, s8free, s8.fs, 300, 450),
                     hfLevelDb (y, s8.onsets, s8.fs));

        Buf mix (y.size());
        for (size_t i = 0; i < mix.size(); ++i) mix[i] = kMixGain * (s8.kick[i] + y[i]);
        writeWav (outDir + "/" + c.name + ".wav", mix, mix, (int) s8.fs);
        Buf yOut (y.size());
        double pk = 0.0;
        for (size_t i = 0; i < yOut.size(); ++i) { yOut[i] = kBassGain * y[i]; pk = std::max (pk, (double) std::abs (y[i])); }
        writeWav (outDir + "/basse_" + std::string (c.name) + ".wav", yOut, yOut, (int) s8.fs);
        if (kBassGain * pk >= 1.0) { std::printf ("  %s : la basse seule écrête dans le WAV !\n", c.name); ++g_failures; }
    }

    // Delta de la chaîne complète : ce qui est retiré de la basse
    {
        Params p = pluginDefaults();
        p.delta = true;
        int lat = 0;
        const Buf raw = processMono (s8.bass, &s8.kick, s8.fs, p, lat);
        Buf d = alignOut (raw, lat);
        for (auto& v : d) v *= kBassGain;
        writeWav (outDir + "/6_delta_ce_qui_est_retire.wav", d, d, (int) s8.fs);
    }

    // Précision : une basse faite de sinus purs, la clé = le kick. Le spectral seul doit couper
    // le grave du kick (≈ 45-60 Hz) et laisser passer le reste.
    std::printf ("\n4b. Précision du spectral (sinus seuls, clé = kick, spectral seul, 0 → 150 ms après le kick)\n");
    {
        const double freqs[] = { 50.0, 100.0, 150.0, 200.0, 400.0 };
        double red[5] = {};
        for (int f = 0; f < 5; ++f)
        {
            Buf sine (s.bass.size());
            for (size_t i = 0; i < sine.size(); ++i)
                sine[i] = (float) (0.25 * std::sin (2.0 * kPi * freqs[f] * (double) i / s.fs));
            Params p;
            p.compOn = false; p.shaperOn = false; p.spectralOn = true;
            int lat = 0;
            const Buf raw = processMono (sine, &s.kick, s.fs, p, lat);
            const Buf y = alignOut (raw, lat);
            red[f] = meanReductionDb (sine, y, s.onsets, s.fs, 0, 150);
            std::printf ("  %5.0f Hz : %6.1f dB   (dans le temps : -60..-20 %5.1f | -20..0 %5.1f | 0..40 %5.1f | 40..80 %5.1f | 80..150 %5.1f | 150..250 %5.1f | 250..400 %5.1f)\n",
                         freqs[f], red[f],
                         meanReductionDb (sine, y, s.onsets, s.fs, -60, -20), meanReductionDb (sine, y, s.onsets, s.fs, -20, 0),
                         meanReductionDb (sine, y, s.onsets, s.fs, 0, 40), meanReductionDb (sine, y, s.onsets, s.fs, 40, 80),
                         meanReductionDb (sine, y, s.onsets, s.fs, 80, 150), meanReductionDb (sine, y, s.onsets, s.fs, 150, 250),
                         meanReductionDb (sine, y, s.onsets, s.fs, 250, 400));
        }
        // Le kick (balayage 160 → 45 Hz) résonne vers 100 Hz au début puis vers 50 Hz : la coupe suit.
        Buf s50 (s.bass.size()), s100 (s.bass.size());
        for (size_t i = 0; i < s50.size(); ++i)
        {
            s50[i]  = (float) (0.25 * std::sin (2.0 * kPi * 50.0 * (double) i / s.fs));
            s100[i] = (float) (0.25 * std::sin (2.0 * kPi * 100.0 * (double) i / s.fs));
        }
        Params p;
        p.compOn = false; p.shaperOn = false;
        int lat = 0;
        const Buf r50 = processMono (s50, &s.kick, s.fs, p, lat);
        const Buf y50 = alignOut (r50, lat);
        const Buf r100 = processMono (s100, &s.kick, s.fs, p, lat);
        const Buf y100 = alignOut (r100, lat);
        const double body50 = meanReductionDb (s50, y50, s.onsets, s.fs, 60, 150);
        const double early100 = meanReductionDb (s100, y100, s.onsets, s.fs, 0, 80);
        const double pre50 = meanReductionDb (s50, y50, s.onsets, s.fs, -20, 0);
        char msg[256];
        std::snprintf (msg, sizeof msg, "Spectral précis : 50 Hz %.1f dB (corps du kick), 100 Hz %.1f dB (début), 200 Hz %.1f dB, 400 Hz %.1f dB, avant le kick %.1f dB",
                       body50, early100, red[3], red[4], pre50);
        check (body50 < -5.0 && early100 < -4.0 && red[3] > -1.0 && red[4] > -0.5 && pre50 > -1.5, msg);
    }

    // Forme de la coupe : une cloche centrée sur la résonance du kick, pas un plateau (réglage
    // proche du preset « Bass ducker » de soothe : coupe plafonnée à 10 dB)
    {
        Engine e;
        e.prepare (s.fs);
        Params p;
        p.compOn = false; p.shaperOn = false; p.specMaxCutDb = 10.0f;
        e.snapToParams (p);
        std::array<float, Telemetry::kSpec> best {};
        float bestPeak = 0.0f;
        Buf y (s.bass.size());
        for (size_t i = 0; i < y.size(); i += 64)
        {
            const int n = (int) std::min ((size_t) 64, y.size() - i);
            e.process (s.bass.data() + i, nullptr, s.kick.data() + i, nullptr, y.data() + i, nullptr, n, p);
            const auto& t = e.getTelemetry();
            float pk = 0.0f;
            for (int k = 0; k < Telemetry::kSpec; ++k) pk = std::max (pk, t.specGrDb[(size_t) k].load());
            if (pk > bestPeak)
            {
                bestPeak = pk;
                for (int k = 0; k < Telemetry::kSpec; ++k) best[(size_t) k] = t.specGrDb[(size_t) k].load();
            }
        }
        int ip = 0;
        for (int k = 1; k < Telemetry::kSpec; ++k) if (best[(size_t) k] > best[(size_t) ip]) ip = k;
        auto width = [&] (float frac)
        {
            int a = ip, b = ip;
            while (a > 0 && best[(size_t) (a - 1)] >= frac * bestPeak) --a;
            while (b < Telemetry::kSpec - 1 && best[(size_t) (b + 1)] >= frac * bestPeak) ++b;
            return std::log2 (Telemetry::specFreq (b) / Telemetry::specFreq (a));
        };
        auto at = [&] (double f)
        {
            const double pos = std::log10 (f / 20.0) / 3.0 * (Telemetry::kSpec - 1);
            return best[(size_t) std::clamp ((int) std::lround (pos), 0, Telemetry::kSpec - 1)];
        };
        std::printf ("  forme de la coupe au plus fort (dB) :");
        for (double f : { 25.0, 35.0, 50.0, 60.0, 70.0, 85.0, 100.0, 125.0, 150.0, 200.0, 300.0, 500.0 })
            std::printf (" %g:%.1f", f, at (f));
        std::printf ("\n");
        const double w90 = width (0.9f), w50 = width (0.5f);
        char msg[256];
        std::snprintf (msg, sizeof msg, "Coupe en cloche : sommet %.1f dB à %.0f Hz, largeur %.2f oct. à -10 %% et %.2f oct. à mi-hauteur (rapport %.2f), 200 Hz à %.0f %% du sommet",
                       bestPeak, Telemetry::specFreq (ip), w90, w50, w90 / std::max (1.0e-9, w50), 100.0 * at (200.0) / bestPeak);
        check (Telemetry::specFreq (ip) > 38.0 && Telemetry::specFreq (ip) < 200.0 && w90 / w50 < 0.6
               && at (200.0) < 0.35f * bestPeak && bestPeak > 6.0f && bestPeak <= 10.01f, msg);
    }

    // ------------------------------------------------------------------ kick trap + 808 : le cas réel
    std::printf ("\n4c. Spectral, kick trap → 808 : précision dans le sub et dans le temps, résonances proches, profondeur\n");
    {
        char msg[400];
        auto sineCut = [&] (double freq, const Params& p, const std::vector<int>& ons, double fromMs, double toMs)
        {
            Buf sine (s8.bass.size());
            for (size_t i = 0; i < sine.size(); ++i) sine[i] = (float) (0.3 * std::sin (2.0 * kPi * freq * (double) i / s8.fs));
            int lat = 0;
            const Buf raw = processMono (sine, &s8.kick, s8.fs, p, lat);
            const Buf y = alignOut (raw, lat);
            return meanReductionDb (sine, y, ons, s8.fs, fromMs, toMs);
        };
        Params ps;
        ps.compOn = false; ps.shaperOn = false;

        // a) Basse en sinus purs, clé = kicks trap : creux sur le corps du kick (55 Hz) une fois sa
        //    hauteur posée (60 → 130 ms ; avant, le kick glisse de 280 à 60 Hz : c'est le knock)
        const double freqs[] = { 36.0, 41.0, 46.0, 50.0, 55.0, 60.0, 65.0, 75.0, 100.0, 150.0, 200.0 };
        double cut[11] = {};
        std::printf ("  coupe pendant le corps du kick (60 → 130 ms) :");
        for (int f = 0; f < 11; ++f)
        {
            cut[f] = sineCut (freqs[f], ps, s8.onsets, 60, 130);
            std::printf (" %g:%.1f", freqs[f], cut[f]);
        }
        std::printf (" dB\n");
        std::snprintf (msg, sizeof msg, "Creux sur le fondamental du kick : %.1f dB à 55 Hz, %.1f dB à 41 Hz, %.1f dB à 46 Hz, %.1f dB à 65 Hz, %.1f dB à 75 Hz, %.1f dB à 200 Hz",
                       cut[4], cut[1], cut[2], cut[6], cut[7], cut[10]);
        check (cut[4] < -14.0 && cut[1] > cut[4] + 10.0 && cut[7] > cut[4] + 8.0 && cut[10] > -1.0, msg);

        // a2) Dans le temps : la coupe suit le kick (court) et lâche le 808 dès qu'il est fini
        {
            const double t0[] = { -40, -15, 0, 10, 60, 120, 200, 300 }, t1[] = { -15, 0, 10, 60, 120, 200, 300, 450 };
            double prof55[8], prof150[8];
            for (int w = 0; w < 8; ++w)
            {
                const auto& ons = t0[w] >= 200 ? s8free : s8.onsets;
                prof55[w] = sineCut (55.0, ps, ons, t0[w], t1[w]);
                prof150[w] = sineCut (150.0, ps, ons, t0[w], t1[w]);
            }
            std::printf ("  dans le temps (ms)  :");
            for (int w = 0; w < 8; ++w) std::printf (" %+5.0f..%-4.0f", t0[w], t1[w]);
            std::printf ("\n  55 Hz (corps)       :");
            for (int w = 0; w < 8; ++w) std::printf ("  %8.1f  ", prof55[w]);
            std::printf ("\n  150 Hz (knock)      :");
            for (int w = 0; w < 8; ++w) std::printf ("  %8.1f  ", prof150[w]);
            std::printf ("\n");
            std::snprintf (msg, sizeof msg, "Coupe calée sur le kick : 55 Hz %.1f dB avant (-40..-15 ms), %.1f dB sur le corps (60..120), %.1f dB à 200..300, %.1f dB après ; 150 Hz %.1f dB sur le knock (0..10), %.1f dB à 60..120",
                           prof55[0], prof55[4], prof55[6], prof55[7], prof150[2], prof150[4]);
            check (prof55[0] > -2.0 && prof55[4] < -14.0 && prof55[6] > -3.0 && prof55[7] > -0.5
                   && prof150[2] < -3.0 && prof150[4] > -1.5, msg);
        }

        // b) Deux résonances proches dans la clé (46 + 58 Hz, puis 46 + 52 Hz) : deux creux séparés
        auto twoNotches = [&] (double f2, double& c1, double& cMid, double& c2)
        {
            const double fs = 44100.0;
            const int total = (int) (2.0 * fs), onset = (int) (0.5 * fs);
            Buf key ((size_t) total, 0.0f), main ((size_t) total), out ((size_t) total);
            for (int i = 0; i < total; ++i)
            {
                const double t = (i - onset) / fs;
                const double env = t < 0.0 ? 0.0 : std::exp (-t / 0.5);
                key[(size_t) i] = (float) (env * (0.5 * std::sin (2.0 * kPi * 46.0 * i / fs) + 0.45 * std::sin (2.0 * kPi * f2 * i / fs)));
                main[(size_t) i] = (float) (0.3 * std::sin (2.0 * kPi * 55.0 * i / fs));
            }
            Engine e;
            e.prepare (fs);
            Params p;
            p.compOn = false; p.shaperOn = false;
            e.snapToParams (p);
            // coupe moyenne de 250 à 550 ms après l'attaque (deux résonances proches battent : on
            // juge la séparation sur la durée, pas sur un instant)
            const int a0 = onset + (int) (0.25 * fs), a1 = onset + (int) (0.55 * fs);
            std::array<double, Telemetry::kSpec> acc {};
            int nAcc = 0;
            for (int i = 0; i < a1; i += 64)
            {
                const int n = std::min (64, total - i);
                e.process (main.data() + i, nullptr, key.data() + i, nullptr, out.data() + i, nullptr, n, p);
                if (i >= a0)
                {
                    const auto& t = e.getTelemetry();
                    for (int k = 0; k < Telemetry::kSpec; ++k) acc[(size_t) k] += t.specGrDb[(size_t) k].load();
                    ++nAcc;
                }
            }
            auto gr = [&acc, nAcc] (double f)
            {
                const double pos = std::log10 (f / 20.0) / 3.0 * (Telemetry::kSpec - 1);
                return acc[(size_t) std::clamp ((int) std::lround (pos), 0, Telemetry::kSpec - 1)] / std::max (1, nAcc);
            };
            c1 = gr (46.0); c2 = gr (f2);
            cMid = 1.0e9;
            for (double f = 47.0; f < f2 - 1.0; f += 0.5) cMid = std::min (cMid, gr (f));
        };
        double a1, am, a2, b1, bm, b2;
        twoNotches (58.0, a1, am, a2);
        twoNotches (52.0, b1, bm, b2);
        std::snprintf (msg, sizeof msg, "Résonances à 12 Hz d'écart (46 et 58 Hz) : creux de %.1f et %.1f dB, %.1f dB entre les deux",
                       a1, a2, am);
        check (a1 > 6.0 && a2 > 6.0 && am < std::min (a1, a2) - 3.0, msg);
        std::snprintf (msg, sizeof msg, "Résonances à 6 Hz d'écart (46 et 52 Hz) : creux de %.1f et %.1f dB, %.1f dB entre les deux",
                       b1, b2, bm);
        check (b1 > 6.0 && b2 > 6.0 && bm < std::min (b1, b2) - 0.5, msg);

        // c) Profondeur : la coupe réglée est vraiment obtenue sur le signal
        {
            Params p = ps;
            p.specDepth = 7.0f; p.specMaxCutDb = 30.0f;
            const double deep = sineCut (55.0, p, s8.onsets, 60, 130);
            std::snprintf (msg, sizeof msg, "Profondeur réelle (profondeur 7, max cut 30 dB) : %.1f dB à 55 Hz sur le signal, corps du kick", deep);
            check (deep < -25.0, msg);
        }
    }

    std::printf ("\n5. Shaper\n");
    {
        char msg[200];
        Params pc;
        int latc = 0, trig = 0;
        std::vector<int64_t> det;
        processMono (s.bass, &s.kick, s.fs, pc, latc, 512, &trig, nullptr, 0, &det);
        auto found = [&] (int on, double& errMs)
        {
            // Tolérance : jusqu'à 2 ms d'avance (kick posé sur la queue du précédent), 1 ms de retard
            for (int64_t d : det)
                if (d - on >= -(int64_t) (0.002 * s.fs) && d - on <= (int64_t) (0.001 * s.fs))
                { errMs = (double) (d - on) * 1000.0 / s.fs; return true; }
            return false;
        };
        int matched = 0;
        double errSum = 0.0, errMax = 0.0;
        for (int on : s.onsets)
        {
            double e = 0.0;
            if (found (on, e)) { ++matched; errSum += e; errMax = std::max (errMax, std::abs (e)); }
        }
        double eg = 0.0;
        const bool ghostHit = found (s.ghostOnset, eg);
        std::snprintf (msg, sizeof msg, "Déclenchements : %d/%zu kicks pleins détectés (-2/+1 ms ; écart moyen %.2f ms, max %.2f ms), %d au total",
                       matched, s.onsets.size(), matched ? errSum / matched : 0.0, errMax, trig);
        check (matched == (int) s.onsets.size(), msg);
        std::printf ("  [info] Kick fantôme (-12 dB sur la queue du précédent) : %s\n",
                     ghostHit ? "déclenche le shaper" : "ne déclenche pas le shaper (montée trop faible à 50 %)");
        check (trig == matched + (ghostHit ? 1 : 0), "Aucun déclenchement parasite (basse, queue du kick)");

        // Kicks trap : clé = kick seul, puis clé = bus kick + 808 (le kick tombe souvent sur un 808
        // déjà tenu : la montée large bande est faible, la détection multibande doit tous les voir)
        for (int bus = 0; bus < 2; ++bus)
        {
            Buf key8 = s8.kick;
            if (bus) for (size_t i = 0; i < key8.size(); ++i) key8[i] = std::clamp (key8[i] + s8.bass[i], -0.98f, 0.98f);
            int lat8 = 0, trig8 = 0;
            std::vector<int64_t> det8;
            processMono (s8.bass, &key8, s8.fs, pc, lat8, 512, &trig8, nullptr, 0, &det8);
            int m8 = 0;
            double e8max = 0.0;
            for (int on : s8.onsets)
                for (int64_t d : det8)
                    if (d - on >= -(int64_t) (0.002 * s8.fs) && d - on <= (int64_t) (0.001 * s8.fs))
                    {
                        ++m8;
                        e8max = std::max (e8max, std::abs ((double) (d - on)) * 1000.0 / s8.fs);
                        break;
                    }
            // (la scène s'arrête de mettre des kicks 0,5 s avant la fin, pas le 808 : on ne compte que
            // jusqu'au dernier kick)
            int inRange = 0;
            for (int64_t d : det8) if (d < s8.onsets.back() + (int64_t) (0.4 * s8.fs)) ++inRange;
            std::snprintf (msg, sizeof msg, "Kicks trap, clé = %s : %d/%zu détectés (écart max %.2f ms), %d déclenchements en tout",
                           bus ? "bus kick + 808" : "kick seul", m8, s8.onsets.size(), e8max, inRange);
            check (m8 == (int) s8.onsets.size() && inRange == m8, msg);
        }

        // Calage : le creux de la basse (shaper seul) doit tomber pile sur l'attaque du kick
        Params p;
        p.compOn = p.spectralOn = false;
        int lat = 0;
        const Buf raw = processMono (s.bass, &s.kick, s.fs, p, lat);
        const Buf y = alignOut (raw, lat);
        double meanOffset = 0.0;
        int n = 0;
        for (int on : s.onsets)
        {
            // premier échantillon où la basse traitée tombe sous 10 % de la sèche (fenêtre de 0,25 ms)
            const int w = (int) (0.00025 * s.fs);
            for (int i = on - (int) (0.004 * s.fs); i < on + (int) (0.004 * s.fs); i += w)
            {
                const double ed = energy (s.bass, i, i + w), ep = energy (y, i, i + w);
                if (ed > 0 && ep / ed < 0.01) { meanOffset += (i - on) * 1000.0 / s.fs; ++n; break; }
            }
        }
        meanOffset = n ? meanOffset / n : 99.0;
        std::snprintf (msg, sizeof msg, "Calage du creux sur l'attaque : %.2f ms en moyenne (fondu de 1 ms centré sur l'attaque)", meanOffset);
        check (n == (int) s.onsets.size() && std::abs (meanOffset) < 1.0, msg);
    }

    // Mode Synchro : sans sidechain, la courbe dessinée (par défaut) se répète toutes les 1/16 à 120 BPM
    std::printf ("\n5b. Shaper en mode Synchro et oscilloscope du cycle\n");
    {
        const double fs = 44100.0, bpm = 120.0, spb = 60.0 * fs / bpm;
        const int total = (int) (4.5 * fs);
        Buf sine ((size_t) total), y ((size_t) total);
        for (int i = 0; i < total; ++i) sine[(size_t) i] = (float) (0.25 * std::sin (2.0 * kPi * 200.0 * i / fs));
        Engine e;
        e.prepare (fs);
        Params p;
        p.compOn = false; p.spectralOn = false; p.shaperOn = true;
        p.shMode = 1; p.shRate = 1;
        e.snapToParams (p);
        for (int i = 0; i < total; i += 512)
        {
            const int n = std::min (512, total - i);
            HostClock clk;
            clk.valid = clk.playing = true;
            clk.bpm = bpm;
            clk.ppq = i / spb;
            clk.barStartPpq = std::floor (clk.ppq / 4.0) * 4.0;
            e.process (sine.data() + i, nullptr, nullptr, nullptr, y.data() + i, nullptr, n, p, &clk);
        }
        const Buf ya = alignOut (y, e.getLatencySamples());
        std::vector<int> beats;
        for (int b = 1; b * spb + 0.3 * fs < total; ++b) beats.push_back ((int) std::lround (b * spb));
        const double onBeat  = meanReductionDb (sine, ya, beats, fs, 1, 3);
        const double midBeat = meanReductionDb (sine, ya, beats, fs, 70, 110);
        char msg[220];
        std::snprintf (msg, sizeof msg, "Synchro 1/16 à 120 BPM sans sidechain : %.1f dB juste après le temps, %.1f dB au milieu de la double-croche (%zu temps)",
                       onBeat, midBeat, beats.size());
        check (onBeat < -20.0 && midBeat > -0.5, msg);

        const auto& t = e.getTelemetry();
        auto col = [] (double ph) { return (size_t) std::clamp ((int) (ph * Telemetry::kCyc), 0, Telemetry::kCyc - 1); };
        const float inEarly = t.cycInMax[col (0.012)].load(), outEarly = t.cycOutMax[col (0.012)].load();
        const float inLate = t.cycInMax[col (0.6)].load(), outLate = t.cycOutMax[col (0.6)].load();
        std::snprintf (msg, sizeof msg, "Oscilloscope du cycle : %d cycles, longueur %.0f ms ; à 1,5 ms : entrée %.2f → sortie %.2f ; à 75 ms : %.2f → %.2f",
                       t.cycCount.load(), t.cycLenMs.load(), inEarly, outEarly, inLate, outLate);
        check (t.cycCount.load() > 20 && std::abs (t.cycLenMs.load() - 125.0f) < 1.0f && inEarly > 0.15f && outEarly < 0.02f
               && std::abs (outLate - inLate) < 0.01f, msg);
    }

    // Durée des baisses du comp : un seuil plus bas → baisse plus longue (queue du kick)
    {
        double durs[2] = {};
        const float thr[2] = { -20.0f, -60.0f };
        for (int k = 0; k < 2; ++k)
        {
            Engine e;
            e.prepare (s.fs);
            Params p;
            p.spectralOn = false; p.shaperOn = false;
            p.compThresholdDb = thr[k];
            p.compScHpfHz = 52.0f;
            e.snapToParams (p);
            Buf y (s.bass.size());
            for (size_t i = 0; i < y.size(); i += 512)
            {
                const int n = (int) std::min ((size_t) 512, y.size() - i);
                e.process (s.bass.data() + i, nullptr, s.kick.data() + i, nullptr, y.data() + i, nullptr, n, p);
            }
            const auto& t = e.getTelemetry();
            durs[k] = t.compDuckNowMs.load() > 1000.0f ? t.compDuckNowMs.load() : t.compDuckMs.load();
        }
        char msg[200];
        std::snprintf (msg, sizeof msg, "Durée d'une baisse du comp (coupe-bas 52 Hz) : %.0f ms à -20 dB ; à -60 dB %.0f ms (ne relâche plus entre les kicks)",
                       durs[0], durs[1]);
        check (durs[0] > 20.0 && durs[0] < 400.0 && durs[1] > 1000.0, msg);
    }

    std::printf ("\n6. Autres fréquences d'échantillonnage\n");
    for (double fs : { 48000.0, 96000.0, 192000.0 })
    {
        const Scene t = makeScene (fs, 2.5);
        Params p;
        int lat = 0, trig = 0;
        const Buf raw = processMono (t.bass, &t.kick, fs, p, lat, 512, &trig);
        const Buf y = alignOut (raw, lat);
        bool finite = true;
        for (float v : y) if (! std::isfinite (v)) { finite = false; break; }
        char msg[200];
        std::snprintf (msg, sizeof msg, "%.0f Hz : baisse 0..50 ms = %.1f dB, %d déclenchements / %zu kicks, sortie finie",
                       fs, meanReductionDb (t.bass, y, t.onsets, fs, 0, 50), trig, t.onsets.size());
        check (finite && trig == (int) t.onsets.size(), msg);
    }

    std::printf ("\n7. Données d'affichage (télémétrie)\n");
    {
        auto run = [&s] (bool on, Engine& e)
        {
            e.prepare (s.fs);
            Params p;
            p.compOn = p.spectralOn = p.shaperOn = on;
            e.snapToParams (p);
            Buf y (s.bass.size());
            for (size_t i = 0; i < y.size(); i += 512)
            {
                const int n = (int) std::min ((size_t) 512, y.size() - i);
                e.process (s.bass.data() + i, nullptr, s.kick.data() + i, nullptr, y.data() + i, nullptr, n, p);
            }
            return y;
        };
        Engine eOn, eOff;
        const Buf yOn = run (true, eOn);
        const Buf yOffRaw = run (false, eOff);
        (void) yOffRaw;
        const auto& t = eOn.getTelemetry();
        const auto& u = eOff.getTelemetry();
        const int caps = t.capCount.load();
        auto bucket = [] (double ms) { return (int) (Telemetry::kCap * (ms + Telemetry::kCapPreMs) / (Telemetry::kCapPreMs + Telemetry::kCapPostMs)); };
        float keyPk = 0.0f, resOn = 0.0f, resOff = 0.0f;
        for (int b = bucket (0); b < bucket (5); ++b) keyPk = std::max (keyPk, t.capKeyMax[(size_t) b].load());
        for (int b = bucket (2); b < bucket (30); ++b)
        {
            resOn  = std::max (resOn,  t.capResMax[(size_t) b].load() - t.capResMin[(size_t) b].load());
            resOff = std::max (resOff, u.capResMax[(size_t) b].load() - u.capResMin[(size_t) b].load());
        }
        char msg[240];
        std::snprintf (msg, sizeof msg, "Captures autour des kicks : %d ; kick vu juste après 0 ms (crête %.2f) ; reste de basse entre 2 et 30 ms : %.1f dB par rapport au sec",
                       caps, keyPk, 20.0 * std::log10 ((resOn + 1e-9) / (resOff + 1e-9)));
        check (caps >= (int) s.onsets.size() - 2 && keyPk > 0.5f && resOn < 0.5f * resOff, msg);
        std::snprintf (msg, sizeof msg, "Spectre affiché : %d trames calculées", t.specFrames.load());
        check (t.specFrames.load() > 100, msg);

        // Baisse moyenne 0 → 50 ms du dernier kick capturé, comparée à la mesure directe
        const int lat = eOn.getLatencySamples();
        const Buf yAligned = alignOut (yOn, lat);
        const int capPostSamples = (int) std::lround (Telemetry::kCapPostMs * 0.001 * s.fs);
        int lastCaptured = -1;
        for (int o : s.onsets)
            if (o + lat + capPostSamples + 600 < (int) s.bass.size()) lastCaptured = o;
        const double ref = meanReductionDb (s.bass, yAligned, { lastCaptured }, s.fs, 0, 50);
        const double shown = t.capAvgDb.load(), shownOff = u.capAvgDb.load();
        std::snprintf (msg, sizeof msg, "Moyenne 0 à 50 ms affichée : %.1f dB (mesure directe %.1f dB) ; modules coupés : %.2f dB",
                       shown, ref, shownOff);
        check (std::abs (shown - ref) < 1.5 && std::abs (shownOff) < 0.3, msg);

        // Trajectoire du gain comp + spectral : ouverte juste avant l'attaque, fermée ensuite
        auto slice = [&t] (double ms) { return t.capChainGainDb[(size_t) std::clamp ((int) (ms + Telemetry::kCapPreMs), 0, Telemetry::kSlices - 1)].load(); };
        std::printf ("  [info] gain comp + spectral par ms autour de l'attaque :");
        for (int ms = -5; ms <= 12; ++ms) std::printf (" %d:%.1f", ms, slice (ms));
        std::printf ("\n");
        double offMax = 0.0;
        for (int j = 0; j < Telemetry::kSlices; ++j) offMax = std::max (offMax, std::abs ((double) u.capChainGainDb[(size_t) j].load()));
        // (le spectral anticipe l'attaque de quelques ms, comme soothe avec son lookahead)
        std::snprintf (msg, sizeof msg, "Gain comp + spectral : %.1f dB à -5 ms, %.1f dB à -2 ms, %.1f dB à 20 ms ; modules coupés : écart max %.2f dB",
                       slice (-5), slice (-2), slice (20), offMax);
        check (slice (-5) > -2.0 && slice (-2) > -4.5 && slice (20) < -8.0 && offMax < 0.3, msg);
    }

    // Mode Live (sans latence) et suréchantillonnage
    std::printf ("\n9. Mode Live et suréchantillonnage\n");
    {
        // a) Live : latence nulle, null test exact quand rien ne baisse
        Params pl;
        pl.mode = 0;
        pl.compOn = pl.spectralOn = pl.shaperOn = false;
        int lat = 0;
        const Buf yl = processMono (s.bass, &s.kick, s.fs, pl, lat);
        double err = 0.0;
        for (size_t i = 0; i < yl.size(); ++i) err = std::max (err, (double) std::abs (yl[i] - s.bass[i]));
        char msg[256];
        std::snprintf (msg, sizeof msg, "Live : latence %d éch., null test %.1f dB", lat, 20.0 * std::log10 (err + 1.0e-12));
        check (lat == 0 && err < 1.0e-6, msg);

        // b) Live : le spectral (cloches IIR) coupe le fondamental du kick et laisse 400 Hz
        auto liveCut = [&] (double f, int from, int to)
        {
            Buf sine (s.bass.size());
            for (size_t i = 0; i < sine.size(); ++i) sine[i] = (float) (0.25 * std::sin (2.0 * kPi * f * (double) i / s.fs));
            Params p;
            p.mode = 0; p.compOn = false; p.shaperOn = false;
            int l = 0;
            const Buf y = processMono (sine, &s.kick, s.fs, p, l);
            return meanReductionDb (sine, y, s.onsets, s.fs, from, to);
        };
        const double l50 = liveCut (50.0, 60, 150), l200 = liveCut (200.0, 0, 150), l400 = liveCut (400.0, 0, 150);
        std::snprintf (msg, sizeof msg, "Live : spectral par cloches IIR : 50 Hz %.1f dB (corps du kick), 200 Hz %.1f dB, 400 Hz %.1f dB", l50, l200, l400);
        check (l50 < -3.0 && l200 > -1.5 && l400 > -0.5, msg);

        // c) Live + chaîne complète : la basse baisse bien sur les kicks
        Params pc;
        pc.mode = 0;
        const Buf yc = processMono (s.bass, &s.kick, s.fs, pc, lat);
        const double live050 = meanReductionDb (s.bass, yc, s.onsets, s.fs, 0, 50);
        std::snprintf (msg, sizeof msg, "Live, chaîne complète : %.1f dB de 0 à 50 ms, latence %d éch.", live050, lat);
        check (live050 < -10.0 && lat == 0, msg);

        // d) Suréchantillonnage : latence annoncée exacte et sortie fidèle (mode Linéaire : FIR à
        //    phase linéaire ; mode Normal et Live : IIR à phase minimale, quelques échantillons)
        for (int st = 1; st <= 4; ++st)
        {
            Params po;
            po.mode = 2;
            po.osStages = st;
            po.compOn = po.spectralOn = po.shaperOn = false;
            const Buf raw = processMono (s.bass, &s.kick, s.fs, po, lat);
            const Buf ya = alignOut (raw, lat);
            double e2 = 0.0, x2 = 0.0;
            for (size_t i = (size_t) s.fs; i + (size_t) lat + 8 < ya.size(); ++i) { const double d = ya[i] - s.bass[i]; e2 += d * d; x2 += (double) s.bass[i] * s.bass[i]; }
            const double rel = 10.0 * std::log10 (e2 / x2 + 1.0e-30);
            std::snprintf (msg, sizeof msg, "Suréchantillonnage x%d (phase linéaire) : latence %d éch., écart avec l'entrée %.1f dB", 1 << st, lat, rel);
            check (rel < -80.0, msg);

            po.mode = 0;
            const Buf rawI = processMono (s.bass, &s.kick, s.fs, po, lat);
            bool finite = true;
            for (float v : rawI) if (! std::isfinite (v)) finite = false;
            po.mode = 1;
            int latN = 0;
            const Buf rawN = processMono (s.bass, &s.kick, s.fs, po, latN);
            for (float v : rawN) if (! std::isfinite (v)) finite = false;
            std::snprintf (msg, sizeof msg, "Suréchantillonnage x%d (phase minimale) : latence %d éch. en Live, %d en Normal", 1 << st, lat, latN);
            check (lat <= 8 && latN - normalLatency (s.fs) >= 0 && latN - normalLatency (s.fs) <= 8 && finite, msg);
        }

        // e) Chaîne complète suréchantillonnée x8 : même baisse qu'en x1
        Params p8;
        p8.osStages = 3;
        const Buf r8 = processMono (s.bass, &s.kick, s.fs, p8, lat);
        const Buf y8 = alignOut (r8, lat);
        const double os050 = meanReductionDb (s.bass, y8, s.onsets, s.fs, 0, 50);
        std::snprintf (msg, sizeof msg, "Chaîne complète en x8 : %.1f dB de 0 à 50 ms (latence %d éch.)", os050, lat);
        check (os050 < -12.0, msg);
    }

    std::printf ("\n10. Delta, test de calage, tiroir (v0.11)\n");
    {
        char msg[240];
        // Delta : sortie normale + sortie delta = basse sèche retardée de la latence
        Params pn, pd;
        pd.delta = true;
        int latN = 0, latD = 0;
        const Buf yn = processMono (s.bass, &s.kick, s.fs, pn, latN);
        const Buf yd = processMono (s.bass, &s.kick, s.fs, pd, latD);
        double err = 0.0, ref = 0.0, removed = 0.0;
        for (size_t i = (size_t) latN; i < s.bass.size(); ++i)
        {
            const double dry = s.bass[i - (size_t) latN];
            const double e = (double) yn[i] + (double) yd[i] - dry;
            err += e * e; ref += dry * dry; removed += (double) yd[i] * yd[i];
        }
        std::snprintf (msg, sizeof msg, "Delta : normal + delta = sec à %.0f dB près ; le delta contient %.1f dB de la basse",
                       10.0 * std::log10 (err / ref + 1e-30), 10.0 * std::log10 (removed / ref + 1e-30));
        check (latN == latD && err / ref < 1e-10 && removed / ref > 0.01, msg);

        // Test de calage : une copie du kick sur la piste principale, clé décalée de -3, 0 ou +5 ms
        auto calib = [&s] (double keyLateMs, bool withBass, float& offMs, int& matches)
        {
            const int d = (int) std::lround (std::abs (keyLateMs) * 0.001 * s.fs);
            Buf key ((size_t) s.total, 0.0f), main ((size_t) s.total, 0.0f);
            for (int i = 0; i < s.total; ++i)
            {
                const int ik = keyLateMs >= 0.0 ? i - d : i;
                const int im = keyLateMs >= 0.0 ? i : i - d;
                key[(size_t) i]  = ik >= 0 ? s.kick[(size_t) ik] : 0.0f;
                main[(size_t) i] = (im >= 0 ? 0.8f * s.kick[(size_t) im] : 0.0f) + (withBass ? s.bass[(size_t) i] : 0.0f);
            }
            Engine e;
            e.prepare (s.fs);
            Params p;
            p.mode = 2;
            e.snapToParams (p);
            e.getTelemetry().calibWanted.store (true);
            Buf y ((size_t) s.total);
            for (int i = 0; i < s.total; i += 512)
            {
                const int n = std::min (512, s.total - i);
                e.process (main.data() + i, nullptr, key.data() + i, nullptr, y.data() + i, nullptr, n, p);
            }
            offMs = e.getTelemetry().calibOffsetMs.load();
            matches = e.getTelemetry().calibMatches.load();
        };
        float o0 = 0, o5 = 0, om3 = 0;
        int m0 = 0, m5 = 0, mm3 = 0;
        calib (0.0, true, o0, m0);
        calib (5.0, true, o5, m5);
        calib (-3.0, false, om3, mm3);
        std::snprintf (msg, sizeof msg, "Test de calage : %.2f ms (calé, %d paires), %.2f ms (clé en retard de 5 ms), %.2f ms (clé en avance de 3 ms)",
                       o0, m0, o5, om3);
        check (std::abs (o0) < 0.15 && std::abs (o5 - 5.0) < 0.3 && std::abs (om3 + 3.0) < 0.3
               && m0 >= (int) s.onsets.size() - 3 && m5 >= (int) s.onsets.size() - 3, msg);

        // Tiroir : captures sous-échantillonnées autour des kicks ; la basse de sortie baisse pendant le kick
        Engine e;
        e.prepare (s.fs);
        Params p;
        e.snapToParams (p);
        Buf y ((size_t) s.total);
        for (int i = 0; i < s.total; i += 512)
        {
            const int n = std::min (512, s.total - i);
            e.process (s.bass.data() + i, nullptr, s.kick.data() + i, nullptr, y.data() + i, nullptr, n, p);
        }
        const auto& t = e.getTelemetry();
        const int len = t.tfLen.load(), pre = t.tfPre.load();
        const double fd = t.tfRate.load();
        auto en = [&t] (const std::array<std::atomic<float>, Telemetry::kTf>& a, int j0, int j1)
        {
            double v = 0.0;
            for (int j = std::max (0, j0); j < std::min (j1, Telemetry::kTf); ++j) v += (double) a[(size_t) j].load() * a[(size_t) j].load();
            return v;
        };
        const int j0 = pre, j50 = pre + (int) std::lround (0.050 * fd);
        const double keyBefore = en (t.tfKey, pre - (int) std::lround (0.030 * fd), pre - 2), keyAfter = en (t.tfKey, j0, j0 + (int) std::lround (0.030 * fd));
        const double duck = 10.0 * std::log10 ((en (t.tfOut, j0, j50) + 1e-20) / (en (t.tfDry, j0, j50) + 1e-20));
        std::snprintf (msg, sizeof msg, "Tiroir : %d captures de %d éch. à %.0f Hz ; kick vu après 0 ms (%.0f dB au-dessus d'avant) ; basse de sortie %.1f dB pendant 0 → 50 ms",
                       t.tfCount.load(), len, fd, 10.0 * std::log10 ((keyAfter + 1e-20) / (keyBefore + 1e-20)), duck);
        check (t.tfCount.load() >= (int) s.onsets.size() - 3 && len > 1000 && keyAfter > 100.0 * keyBefore && duck < -8.0, msg);
    }

    std::printf ("\n8. CPU (chaîne complète, mono, 44,1 kHz)\n");
    {
        const double audioSecs = s.total / s.fs;
        std::printf ("  %.3f s de calcul pour %.1f s d'audio → %.1f %% d'un cœur (x%.0f temps réel)\n",
                     chainSeconds, audioSecs, 100.0 * chainSeconds / audioSecs, audioSecs / chainSeconds);
    }

    std::printf ("\n%s (%d échec%s)\n", g_failures == 0 ? "TOUS LES TESTS PASSENT" : "DES TESTS ÉCHOUENT",
                 g_failures, g_failures > 1 ? "s" : "");
    return g_failures == 0 ? 0 : 1;
}
