#pragma once
// =============================================================================
// Duduck v0.11 — cœur DSP (C++17, aucune dépendance à JUCE)
//
// Trois modules pilotés par une même clé sidechain (kick ou bus rythmique) :
//   1) Comp sidechain   : coupe-bas sur la clé, RMS 5 ms, ratio ∞:1, knee 6 dB,
//                         attaque 0,01 ms, release 1 ms, mix = plafond de baisse.
//   2) Spectral (Hard)  : STFT, seuil fixe dépendant du niveau, Sharpness règle
//                         la largeur des coupes (2 octaves → 1/24 d'octave).
//   3) Shaper de finition : courbe pleine bande déclenchée sur l'attaque exacte
//                         du kick, calée grâce au lookahead.
//
// Chemin du signal (voir cahier des charges) :
//   principal → délai lookahead → × gain comp → × gain shaper → STFT spectral → sortie
// Calage dans le temps : le comp n'anticipe pas, le shaper utilise les 5 ms de lookahead,
// et la clé du spectral est retardée d'un quart de FFT pour limiter le pré-ducking.
// Les trois baisses se multiplient : l'ordre de calcul ne change quasiment pas
// le résultat. Latence constante = lookahead + taille de FFT.
//
// Règles temps réel : tout est alloué dans prepare(), rien dans process().
// =============================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>
#include "Oversampler.h"

namespace triduck {

constexpr double kPi = 3.14159265358979323846;

inline double dbToLin (double db) { return std::pow (10.0, db / 20.0); }
inline double linToDb (double g)  { return 20.0 * std::log10 (std::max (g, 1.0e-12)); }

// -----------------------------------------------------------------------------
// Paramètres exposés (valeurs « humaines » : dB, ms, 0..1)
// -----------------------------------------------------------------------------
struct Params
{
    // Global
    float scGainDb      = 0.0f;    // gain d'entrée sidechain, -24..+24 dB
    bool  compOn        = true;
    bool  spectralOn    = true;
    bool  shaperOn      = true;
    bool  delta         = false;   // écouter ce qui est retiré
    bool  bypassAll     = false;   // A/B : écouter sans traitement (latence conservée)

    // Module 1 — Comp
    float compThresholdDb = -20.0f;  // -60..0 dB
    float compScHpfHz     = 90.0f;   // 20..500 Hz
    float compMix         = 1.0f;    // 0..1

    // Module 2 — Spectral
    float specDepth     = 5.0f;    // 0..10 : seuil interne du mode Hard (plus haut = coupe plus tôt et plus fort)
    float specDetail    = 0.7f;    // 0..1 : netteté + sélectivité (0 = coupes larges, 1 = résonances nettes seules)
    float specAttackMs  = 3.0f;    // 0,1..100 ms (constante à 50 Hz, plus rapide dans l'aigu)
    float specReleaseMs = 40.0f;   // 10..1000 ms (constante à 50 Hz)
    float specMaxCutDb  = 20.0f;   // 0..40 dB : plafond doux de la coupe
    float specLowHz     = 25.0f;   // filtres : la coupe n'agit qu'entre ces deux fréquences
    float specHighHz    = 400.0f;

    // Module 3 — Shaper
    float shDepth       = 1.0f;    // 0..1 (1 = chute à -inf)
    float shHoldMs      = 3.0f;    // 0..20 ms
    float shReleaseMs   = 30.0f;   // 2..200 ms
    float shCurve       = 0.0f;    // -1..+1 (arrondi)
    float shOffsetMs    = 0.0f;    // -4..+10 ms
    float shSmooth      = 0.4f;    // 0..1 (durée de la chute = lissage × 3 ms)
    float shSensitivity = 0.5f;    // 0..1
    int   shMode        = 0;       // 0 = Audio (déclenché par le kick), 1 = Synchro (tempo de l'hôte)
    int   shRate        = 1;       // longueur de la courbe : 0 = 1/32, 1 = 1/16, 2 = 1/8, 3 = 1/4, 4 = 1/2, 5 = 1 mesure

    // Qualité
    int   mode          = 1;       // 0 = Live (sans latence), 1 = Normal (phase minimale, anticipation), 2 = Linéaire
    int   osStages      = 0;       // suréchantillonnage de l'étage de gain : 0 = x1 … 4 = x16
};

// -----------------------------------------------------------------------------
// Petits outils
// -----------------------------------------------------------------------------
// Position de lecture de l'hôte (pour le mode Synchro et l'oscilloscope)
struct HostClock
{
    bool   valid = false;        // l'hôte donne une position
    bool   playing = false;
    double bpm = 120.0;
    double ppq = 0.0;            // position (en noires) du premier échantillon du bloc
    double barStartPpq = 0.0;    // début de la mesure en cours (en noires)
    int    numerator = 4, denominator = 4;
};

class DelayLine
{
public:
    void prepare (int maxDelay)
    {
        size = std::max (1, maxDelay + 1);
        buf.assign ((size_t) size, 0.0f);
        w = 0;
    }
    void setDelay (int d)  { delay = std::clamp (d, 0, size - 1); }
    void reset()           { std::fill (buf.begin(), buf.end(), 0.0f); w = 0; }
    float process (float x)
    {
        buf[(size_t) w] = x;
        int r = w - delay;
        if (r < 0) r += size;
        const float y = buf[(size_t) r];
        if (++w >= size) w = 0;
        return y;
    }
private:
    std::vector<float> buf;
    int size = 1, w = 0, delay = 0;
};

// Rampe linéaire 0..1 (marche/arrêt des modules sans clic)
class Ramp
{
public:
    void prepare (double fs, double ms) { step = 1.0 / std::max (1.0, ms * 0.001 * fs); }
    void setTarget (double t)           { target = t; }
    void snap (double t)                { value = target = t; }
    double next()
    {
        if (value < target)      value = std::min (target, value + step);
        else if (value > target) value = std::max (target, value - step);
        return value;
    }
    double current() const { return value; }
private:
    double value = 1.0, target = 1.0, step = 0.001;
};

// Lissage de paramètre (filtre passe-bas du premier ordre)
class Smoother
{
public:
    void prepare (double fs, double ms) { coef = std::exp (-1.0 / std::max (1.0, ms * 0.001 * fs)); }
    void snap (double v)                { y = v; }
    double next (double target)         { y = target + coef * (y - target); return y; }
private:
    double y = 0.0, coef = 0.0;
};

// Biquad (forme directe II transposée), passe-haut RBJ
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    void setHighpass (double fs, double f, double q)
    {
        f = std::clamp (f, 5.0, 0.45 * fs);
        const double w0 = 2.0 * kPi * f / fs, cw = std::cos (w0), sw = std::sin (w0);
        const double alpha = sw / (2.0 * q), a0 = 1.0 + alpha;
        b0 = (1.0 + cw) * 0.5 / a0;  b1 = -(1.0 + cw) / a0;  b2 = b0;
        a1 = -2.0 * cw / a0;         a2 = (1.0 - alpha) / a0;
    }
    void setLowpass (double fs, double f, double q)
    {
        f = std::clamp (f, 5.0, 0.45 * fs);
        const double w0 = 2.0 * kPi * f / fs, cw = std::cos (w0), sw = std::sin (w0);
        const double alpha = sw / (2.0 * q), a0 = 1.0 + alpha;
        b0 = (1.0 - cw) * 0.5 / a0;  b1 = (1.0 - cw) / a0;  b2 = b0;
        a1 = -2.0 * cw / a0;         a2 = (1.0 - alpha) / a0;
    }
    double process (double x)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0.0; }
};

// FFT complexe radix-2 itérative, en double. Échanges de bit-reverse précalculés, deux premiers
// étages sans multiplication, twiddles contigus par étage (aller et retour) : ~4× plus rapide
// qu'une version naïve.
class FFT
{
public:
    void prepare (int n)
    {
        N = n;
        int bits = 0;
        while ((1 << bits) < N) ++bits;
        swaps.clear();
        for (int i = 0; i < N; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            if (i < r) swaps.push_back ({ i, r });
        }
        fw.clear(); iw.clear();
        for (int len = 8; len <= N; len <<= 1)
            for (int j = 0; j < len / 2; ++j)
            {
                const double c = std::cos (2.0 * kPi * j / len), sn = std::sin (2.0 * kPi * j / len);
                fw.push_back (c); fw.push_back (-sn);
                iw.push_back (c); iw.push_back (sn);
            }
    }

    void forward (std::complex<double>* a) const { transform (a, false); }
    void inverse (std::complex<double>* a) const
    {
        transform (a, true);
        const double s = 1.0 / N;
        for (int i = 0; i < N; ++i) a[i] *= s;
    }

private:
    void transform (std::complex<double>* a, bool inv) const
    {
        for (const auto& sw : swaps) std::swap (a[sw.first], a[sw.second]);
        double* d = reinterpret_cast<double*> (a);
        if (N >= 2)                                             // étage 2 : papillons simples
            for (int i = 0; i < 2 * N; i += 4)
            {
                const double ur = d[i], ui = d[i + 1], vr = d[i + 2], vi = d[i + 3];
                d[i] = ur + vr; d[i + 1] = ui + vi; d[i + 2] = ur - vr; d[i + 3] = ui - vi;
            }
        if (N >= 4)                                             // étage 4 : twiddles 1 et ∓i
            for (int i = 0; i < 2 * N; i += 8)
            {
                double* p = d + i;
                {
                    const double ur = p[0], ui = p[1], vr = p[4], vi = p[5];
                    p[0] = ur + vr; p[1] = ui + vi; p[4] = ur - vr; p[5] = ui - vi;
                }
                {
                    const double ur = p[2], ui = p[3], vr = p[6], vi = p[7];
                    const double tr = inv ? -vi : vi, ti = inv ? vr : -vr;
                    p[2] = ur + tr; p[3] = ui + ti; p[6] = ur - tr; p[7] = ui - ti;
                }
            }
        const double* tw = inv ? iw.data() : fw.data();
        for (int len = 8; len <= N; len <<= 1)
        {
            const int half = len >> 1;
            for (int i = 0; i < N; i += len)
            {
                double* p = d + 2 * i;
                double* q = p + 2 * half;
                for (int j = 0; j < half; ++j)
                {
                    const double cr = tw[2 * j], ci = tw[2 * j + 1];
                    const double xr = q[2 * j], xi = q[2 * j + 1];
                    const double vr = xr * cr - xi * ci, vi = xr * ci + xi * cr;
                    const double ur = p[2 * j], ui = p[2 * j + 1];
                    p[2 * j] = ur + vr; p[2 * j + 1] = ui + vi;
                    q[2 * j] = ur - vr; q[2 * j + 1] = ui - vi;
                }
            }
            tw += len;
        }
    }

    int N = 0;
    std::vector<std::pair<int, int>> swaps;
    std::vector<double> fw, iw;
};

// -----------------------------------------------------------------------------
// Module 1 — Comp sidechain (réglages extrêmes figés)
// -----------------------------------------------------------------------------
class SidechainComp
{
public:
    void prepare (double sampleRate)
    {
        fs = sampleRate;
        rmsCoef = std::exp (-1.0 / (0.005   * fs));   // fenêtre RMS 5 ms
        attCoef = std::exp (-1.0 / (0.00001 * fs));   // attaque 0,01 ms
        relCoef = std::exp (-1.0 / (0.001   * fs));   // release 1 ms
        lastHpf = -1.0;
        reset();
    }
    void reset() { hpf.reset(); ms = 0.0; env = 0.0; }

    // Renvoie la réduction de gain en dB (>= 0)
    double process (double key, double thresholdDb, double hpfHz)
    {
        if (std::abs (hpfHz - lastHpf) > 1.0e-6) { hpf.setHighpass (fs, hpfHz, 0.7071067811865476); lastHpf = hpfHz; }

        const double x = hpf.process (key);
        ms = rmsCoef * ms + (1.0 - rmsCoef) * x * x;
        const double levelDb = 10.0 * std::log10 (ms + 1.0e-20);

        // Ratio ∞:1 avec knee de 6 dB
        constexpr double knee = 6.0;
        const double over = levelDb - thresholdDb;
        double gr = 0.0;
        if (over >= knee * 0.5)       gr = over;
        else if (over > -knee * 0.5)  { const double t = over + knee * 0.5; gr = t * t / (2.0 * knee); }

        const double c = gr > env ? attCoef : relCoef;
        env = c * env + (1.0 - c) * gr;
        return env;
    }

private:
    double fs = 44100.0, rmsCoef = 0, attCoef = 0, relCoef = 0, lastHpf = -1.0;
    double ms = 0.0, env = 0.0;
    Biquad hpf;
};

// -----------------------------------------------------------------------------
// Module 3 — Shaper de finition déclenché sur l'attaque
// -----------------------------------------------------------------------------
class TransientShaper
{
public:
    void prepare (double sampleRate, int lookaheadSamples)
    {
        fs = sampleRate;
        la = lookaheadSamples;
        fastAtt = std::exp (-1.0 / (0.00005 * fs));       // enveloppe rapide : 0,05 ms
        fastRel = std::exp (-1.0 / (0.025   * fs));       // release 25 ms (peu d'ondulation dans le grave)
        riseWin = std::max (2, (int) std::ceil (0.004 * fs));   // montée mesurée sur 4 ms
        // Bandes de détection : large bande (kick qui part du silence), > 150 Hz et > 1,5 kHz
        // (Butterworth d'ordre 4). Un kick 808 clippé qui tombe sur la queue encore pleine du
        // précédent ne monte que de 2 à 8 dB en large bande, mais de plus de 20 dB au-dessus de
        // 150 Hz (départ du glissement de hauteur) et dans l'aigu (clic).
        bands[0].prepare (riseWin, fs, 0.0);
        bands[1].prepare (riseWin, fs, 150.0);
        bands[2].prepare (riseWin, fs, 1500.0);
        holdoffLen = (int) std::lround (0.040 * fs);      // anti-redéclenchement 40 ms
        blendLen = std::max (1.0, 0.001 * fs);
        reset();
    }

    void reset()
    {
        for (auto& b : bands) b.reset();
        holdoff = 0; now = 0;
        active = pending = false;
        g = 1.0; gStart = 1.0;
        triggerCount = 0;
    }

    void setLookahead (int laSamples) { la = std::max (0, laSamples); }
    void setNow (int64_t t) { now = t; }     // aligne l'horloge sur celle d'un autre détecteur

    // Valeur de la courbe dessinée (table de n points sur 0..1) à la position q
    static double tableAt (const float* table, int n, double q)
    {
        const double x = std::clamp (q, 0.0, 1.0) * (n - 1);
        const int i0 = std::min ((int) x, n - 2);
        const double fr = x - i0;
        return table[i0] + (table[i0 + 1] - table[i0]) * fr;
    }

    // Renvoie le gain (0..1) pour l'instant courant de la « ligne de temps des gains »,
    // appliqué au signal principal retardé du lookahead. phase : position dans la courbe (-1 hors courbe).
    double process (double key, const Params& p, const float* table, int tableSize, double lengthSamples)
    {
        // --- Détection des transitoires (3 bandes) --------------------------------
        // Sensibilité 0 % → 20 dB de montée exigés en 4 ms, 50 % → 12 dB, 100 % → 4 dB
        const double thrDb = 20.0 - 16.0 * std::clamp ((double) p.shSensitivity, 0.0, 1.0);
        int bestAge = 0;
        for (auto& b : bands)
        {
            const int age = b.step (key, now, riseWin, fastAtt, fastRel, holdoff == 0, thrDb);
            bestAge = std::max (bestAge, age);
        }
        if (holdoff > 0)
        {
            --holdoff;
        }
        else if (bestAge > 0)
        {
            // Attaque exacte = juste après le creux (la bande qui l'a vue le plus tôt), puis
            // lookahead + décalage ; le fondu anti-clic de 1 ms est centré sur l'attaque
            const int64_t onset = now - bestAge + 1;
            pendingStart = onset + la + (int64_t) std::llround (p.shOffsetMs * 0.001 * fs)
                         - (int64_t) std::llround (0.5 * blendLen);
            pending = true;
            holdoff = holdoffLen;
            recentOnsets[(size_t) (triggerCount % (int) recentOnsets.size())] = onset;
            ++triggerCount;
        }

        // --- Courbe dessinée ------------------------------------------------------
        if (pending && now >= pendingStart)
        {
            curveStart = pendingStart;
            gStart = g;           // un redéclenchement repart du gain courant (fondu de 1 ms)
            active = true;
            pending = false;
        }

        const double rest = table[tableSize - 1];
        double out = rest;
        phase = -1.0;
        if (active)
        {
            const double t = (double) (now - curveStart);
            const double q = t / std::max (1.0, lengthSamples);
            if (q >= 1.0) active = false;
            else
            {
                const double blend = std::min (1.0, t / blendLen);
                out = gStart + (tableAt (table, tableSize, q) - gStart) * blend;
                phase = q;
            }
        }

        g = out;
        ++now;
        return out;
    }

    double phase = -1.0;   // position dans la courbe au dernier échantillon (-1 : courbe terminée)

    int triggerCount = 0;
    std::array<int64_t, 256> recentOnsets {};   // attaques détectées (tests, affichage), sans allocation

    // Arrondi : c > 0 remonte vite puis s'adoucit, c < 0 reste bas puis remonte vite
    static double shape (double q, double c)
    {
        q = std::clamp (q, 0.0, 1.0);
        c = std::clamp (c, -1.0, 1.0);
        if (c >= 0.0) return 1.0 - std::pow (1.0 - q, 1.0 + 3.0 * c);
        return std::pow (q, 1.0 - 3.0 * c);
    }

    // Même courbe, exprimée en millisecondes depuis l'attaque (pour l'éditeur graphique)
    static double curveAt (double tMs, const Params& p)
    {
        const double drop  = std::clamp ((double) p.shSmooth, 0.0, 1.0) * 3.0;
        const double half  = 0.5 * drop;
        const double floor = 1.0 - std::clamp ((double) p.shDepth, 0.0, 1.0);
        const double hold  = std::max (0.0, (double) p.shHoldMs);
        const double rel   = std::max (0.02, (double) p.shReleaseMs);
        const double t     = tMs - (double) p.shOffsetMs;
        if (t < -half) return 1.0;
        if (t < half)
        {
            if (drop < 1.0e-3) return t < 0.0 ? 1.0 : floor;
            return 1.0 + (floor - 1.0) * (0.5 - 0.5 * std::cos (kPi * (t + half) / drop));
        }
        if (t < half + hold) return floor;
        if (t < half + hold + rel) return floor + (1.0 - floor) * shape ((t - half - hold) / rel, p.shCurve);
        return 1.0;
    }

private:
    static constexpr double kMinLevel = 0.0056;   // ≈ -45 dBFS

    // Une bande de détection : filtre, enveloppe rapide, plus bas niveau des 4 dernières ms
    // (minimum glissant par file monotone : coût constant par échantillon)
    struct RiseBand
    {
        Biquad h1, h2;
        bool filtered = false;
        double env = 0.0;
        std::vector<int64_t> qi;
        std::vector<float> qv;
        int qh = 0, qn = 0, cap = 1;

        void prepare (int window, double sampleRate, double hpHz)
        {
            cap = window + 2;
            qi.assign ((size_t) cap, 0);
            qv.assign ((size_t) cap, 0.0f);
            filtered = hpHz > 0.0;
            if (filtered)
            {
                h1.setHighpass (sampleRate, hpHz, 0.5412);
                h2.setHighpass (sampleRate, hpHz, 1.3066);
            }
            reset();
        }
        void reset() { env = 0.0; qh = qn = 0; h1.reset(); h2.reset(); }

        // Renvoie l'âge (en échantillons) du début d'une montée suffisante, 0 sinon. Début =
        // dernier instant où l'enveloppe était encore au plancher (≤ minimum + moitié de la montée,
        // 6 dB au plus) : sur une queue qui ondule, le minimum absolu des 4 ms peut être un creux
        // plus ancien que l'attaque.
        int step (double x, int64_t now, int win, double att, double rel, bool armed, double thrDb)
        {
            if (filtered) x = h2.process (h1.process (x));
            const double a = std::abs (x), prev = env;
            const double c = a > env ? att : rel;
            env = c * env + (1.0 - c) * a;
            while (qn > 0 && qi[(size_t) qh] < now - win) { qh = (qh + 1) % cap; --qn; }
            int age = 0;
            if (armed && qn > 0 && env > prev && env > kMinLevel)
            {
                const double mn = (double) qv[(size_t) qh];
                const double riseDb = linToDb (env) - linToDb (mn + 1.0e-9);
                if (riseDb > thrDb)
                {
                    // la file est croissante en valeur et en temps : le dernier élément sous le
                    // seuil est le dernier instant de la fenêtre au plancher
                    const double floorLvl = (mn + 1.0e-9) * dbToLin (std::min (0.5 * riseDb, 6.0));
                    int j = qn - 1;
                    while (j > 0 && (double) qv[(size_t) ((qh + j) % cap)] > floorLvl) --j;
                    age = (int) (now - qi[(size_t) ((qh + j) % cap)]);
                }
            }
            const float v = (float) env;                  // file croissante : le plus récent à égalité
            while (qn > 0 && qv[(size_t) ((qh + qn - 1) % cap)] >= v) --qn;
            const int tail = (qh + qn) % cap;
            qi[(size_t) tail] = now; qv[(size_t) tail] = v; ++qn;
            return age;
        }
    };

    double fs = 44100.0, fastAtt = 0, fastRel = 0, blendLen = 44.0;
    int la = 0, riseWin = 2, holdoff = 0, holdoffLen = 0;
    std::array<RiseBand, 3> bands;
    int64_t now = 0, pendingStart = 0, curveStart = 0;
    bool active = false, pending = false;
    double g = 1.0, gStart = 1.0;
};

// -----------------------------------------------------------------------------
// Courbe dessinée du shaper : points (x : 0..1 du cycle, y : gain 0..1,
// c : arrondi du segment qui suit, -1..+1), rendue en table de 2048 valeurs.
// -----------------------------------------------------------------------------
struct CurvePoint { float x = 0.0f, y = 1.0f, c = 0.0f; };

// Coupe courte par défaut (pour 1/16 à 120 BPM = 125 ms) : chute en 0,6 ms,
// maintien jusqu'à 3,6 ms, remontée jusqu'à 34 ms.
inline std::vector<CurvePoint> defaultCurve()
{
    return { { 0.0f, 1.0f, 0.0f }, { 0.0048f, 0.0f, 0.0f }, { 0.0288f, 0.0f, 0.0f }, { 0.27f, 1.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
}

// La même coupe pour une courbe de 1/8 (la longueur fixe du plugin depuis la v0.11) : mêmes durées à 120 BPM
inline std::vector<CurvePoint> defaultCurveEighth()
{
    return { { 0.0f, 1.0f, 0.0f }, { 0.0024f, 0.0f, 0.0f }, { 0.0144f, 0.0f, 0.0f }, { 0.135f, 1.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
}

inline double curveShape (double q, double c)   // même arrondi que l'ancienne courbe
{
    q = std::clamp (q, 0.0, 1.0);
    c = std::clamp (c, -1.0, 1.0);
    if (c >= 0.0) return 1.0 - std::pow (1.0 - q, 1.0 + 3.0 * c);
    return std::pow (q, 1.0 - 3.0 * c);
}

inline double curveValue (const std::vector<CurvePoint>& pts, double x)
{
    if (pts.empty()) return 1.0;
    if (x <= pts.front().x) return pts.front().y;
    for (size_t i = 0; i + 1 < pts.size(); ++i)
    {
        const auto& a = pts[i];
        const auto& b = pts[i + 1];
        if (x <= b.x)
        {
            const double w = std::max (1.0e-9, (double) (b.x - a.x));
            return a.y + (b.y - a.y) * curveShape ((x - a.x) / w, a.c);
        }
    }
    return pts.back().y;
}

inline void renderCurve (const std::vector<CurvePoint>& pts, float* out, int n)
{
    for (int i = 0; i < n; ++i)
        out[i] = (float) std::clamp (curveValue (pts, (double) i / (n - 1)), 0.0, 1.0);
}

// Table partagée entre l'interface (écriture) et l'audio (lecture), sans verrou (séquence paire/impaire)
struct CurveTable
{
    static constexpr int kSize = 2048;
    std::array<std::atomic<float>, kSize> v;
    std::atomic<uint32_t> seq { 0 };

    CurveTable() { for (auto& x : v) x.store (1.0f); }

    void publish (const float* src)
    {
        seq.fetch_add (1, std::memory_order_acq_rel);              // impair : écriture en cours
        for (int i = 0; i < kSize; ++i) v[(size_t) i].store (src[i], std::memory_order_relaxed);
        seq.fetch_add (1, std::memory_order_release);              // pair : prête
    }

    // Copie une version cohérente et nouvelle dans dst ; faux sinon (on garde l'ancienne)
    bool read (float* dst, uint32_t& lastSeq) const
    {
        const uint32_t s1 = seq.load (std::memory_order_acquire);
        if ((s1 & 1u) != 0 || s1 == lastSeq) return false;
        for (int i = 0; i < kSize; ++i) dst[i] = v[(size_t) i].load (std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_acquire);
        if (seq.load (std::memory_order_relaxed) != s1) return false;
        lastSeq = s1;
        return true;
    }
};

// -----------------------------------------------------------------------------
// Télémétrie pour l'interface : écrite par le thread audio, lue par l'affichage.
// Uniquement des atomiques (aucun verrou) ; une image légèrement incohérente
// entre deux rafraîchissements est sans conséquence pour un affichage.
// -----------------------------------------------------------------------------
struct Telemetry
{
    static constexpr int kHist = 512;    // historique du comp : 2 secondes
    static constexpr int kSpec = 240;    // points du spectre affiché, 20 Hz → 20 kHz (log)
    static constexpr int kCap  = 420;    // capture autour d'un kick : -5 → +100 ms
    static constexpr double kCapPreMs = 5.0, kCapPostMs = 100.0;

    std::array<std::atomic<float>, kHist> histGrDb, histKeyDb;
    std::atomic<int> histWrite { 0 };

    std::array<std::atomic<float>, kSpec> specBeforeDb, specAfterDb, specKeyDb, specGrDb;
    std::atomic<int> specFrames { 0 };
    std::atomic<float> specMaxCutDb { 0.0f }, specMaxCutHz { 0.0f };

    std::array<std::atomic<float>, kCap> capKeyMin, capKeyMax, capResMin, capResMax;
    std::atomic<int> capCount { 0 };
    std::atomic<float> capAvgDb { 0.0f };        // baisse moyenne totale, 0 → 50 ms après l'attaque
    static constexpr int kSlices = 105;          // tranches de 1 ms, -5 → +100 ms
    std::array<std::atomic<float>, kSlices> capChainGainDb;   // gain comp + spectral (avant shaper) / signal sec
    std::atomic<bool> displayWanted { true };                  // spectre affiché : calculé seulement si une interface le lit

    std::atomic<float> keyPeak { 0.0f };         // remis à zéro par l'interface
    std::atomic<float> mainPeak { 0.0f };        // entrée principale, remis à zéro par l'interface
    std::atomic<float> compGrPeakDb { 0.0f };    // remis à zéro par l'interface
    std::atomic<float> shaperMinGain { 1.0f };   // remis à 1 par l'interface
    std::atomic<int> triggers { 0 };

    // Oscilloscope du shaper : un cycle de courbe (de l'attaque du kick à la fin de la courbe),
    // peint au fil de la lecture comme dans ShaperBox
    static constexpr int kCyc = 512;
    std::array<std::atomic<float>, kCyc> cycKeyMin, cycKeyMax, cycInMin, cycInMax, cycOutMin, cycOutMax;
    std::atomic<float> cycPhase { -1.0f };       // tête de lecture (0..1, -1 : courbe terminée)
    std::atomic<float> cycLenMs { 125.0f };
    std::atomic<float> bpm { 120.0f };
    std::atomic<int> cycCount { 0 }, hostPlaying { 0 };

    // Tiroir « basse restante » : sortie, basse sèche et clé autour de chaque kick (en temps de sortie),
    // passe-bas puis sous-échantillonnées vers ~3 kHz ; l'interface en tire un spectrogramme
    static constexpr int kTf = 1400;
    static constexpr double kTfPreMs = 90.0, kTfPostMs = 290.0;
    std::array<std::atomic<float>, kTf> tfOut, tfDry, tfKey;
    std::atomic<float> tfRate { 3000.0f };
    std::atomic<int> tfLen { 0 }, tfPre { 0 }, tfCount { 0 };

    // Test de calage : écart entre les attaques de la clé et celles de l'entrée principale
    // (une copie du kick posée sur la piste) ; > 0 : la clé arrive en retard
    std::atomic<bool> calibWanted { false };
    std::atomic<float> calibOffsetMs { 0.0f }, calibSpreadMs { 0.0f };
    std::atomic<int> calibMatches { 0 }, calibMainHits { 0 };

    // Comp : durée et profondeur de la dernière baisse (> 3 dB)
    std::atomic<float> compDuckMs { 0.0f }, compDuckDb { 0.0f };
    std::atomic<float> compDuckNowMs { 0.0f };   // baisse en cours (> 1 s : le comp ne relâche plus)
    std::atomic<int> compDucks { 0 };

    static double specFreq (int i) { return 20.0 * std::pow (1000.0, (double) i / (kSpec - 1)); }

    void clear()
    {
        for (auto& a : histGrDb) a.store (0.0f);
        for (auto& a : histKeyDb) a.store (-100.0f);
        for (int i = 0; i < kSpec; ++i)
        {
            specBeforeDb[(size_t) i].store (-100.0f); specAfterDb[(size_t) i].store (-100.0f);
            specKeyDb[(size_t) i].store (-100.0f);    specGrDb[(size_t) i].store (0.0f);
        }
        for (int i = 0; i < kCap; ++i)
        {
            capKeyMin[(size_t) i].store (0.0f); capKeyMax[(size_t) i].store (0.0f);
            capResMin[(size_t) i].store (0.0f); capResMax[(size_t) i].store (0.0f);
        }
        capAvgDb.store (0.0f);
        for (auto& a : capChainGainDb) a.store (0.0f);
        for (int i = 0; i < kCyc; ++i)
        {
            const auto c = (size_t) i;
            cycKeyMin[c].store (0.0f); cycKeyMax[c].store (0.0f); cycInMin[c].store (0.0f);
            cycInMax[c].store (0.0f); cycOutMin[c].store (0.0f); cycOutMax[c].store (0.0f);
        }
        cycPhase.store (-1.0f); cycCount.store (0);
        for (int i = 0; i < kTf; ++i)
        {
            const auto c = (size_t) i;
            tfOut[c].store (0.0f); tfDry[c].store (0.0f); tfKey[c].store (0.0f);
        }
        tfLen.store (0); tfPre.store (0);
        calibOffsetMs.store (0.0f); calibSpreadMs.store (0.0f); calibMatches.store (0); calibMainHits.store (0);
        compDuckMs.store (0.0f); compDuckDb.store (0.0f); compDucks.store (0); compDuckNowMs.store (0.0f);
    }
};

// -----------------------------------------------------------------------------
// FFT réelle de taille M (paire) calculée par une FFT complexe de taille M/2
// -----------------------------------------------------------------------------
class RealFFT
{
public:
    void prepare (int m)
    {
        M = m; H = m / 2;
        fft.prepare (H);
        buf.assign ((size_t) H, {});
        w.resize ((size_t) H + 1);
        for (int k = 0; k <= H; ++k) w[(size_t) k] = std::polar (1.0, -2.0 * kPi * k / M);
    }

    // x : M réels → X : M/2 + 1 complexes (non normalisés)
    void forward (const double* x, std::complex<double>* X)
    {
        for (int n = 0; n < H; ++n) buf[(size_t) n] = { x[2 * n], x[2 * n + 1] };
        fft.forward (buf.data());
        for (int k = 0; k <= H; ++k)
        {
            const auto zk = buf[(size_t) (k % H)];
            const auto zc = std::conj (buf[(size_t) ((H - k) % H)]);
            const auto xe = 0.5 * (zk + zc);
            const auto xo = std::complex<double> (0.0, -0.5) * (zk - zc);
            X[k] = xe + w[(size_t) k] * xo;
        }
    }

    // X : M/2 + 1 complexes (spectre d'un signal réel) → x : M réels (inverse exacte de forward)
    void inverse (const std::complex<double>* X, double* x)
    {
        for (int k = 0; k < H; ++k)
        {
            const auto a = X[k], b = std::conj (X[H - k]);
            const auto xe = 0.5 * (a + b);
            const auto xo = 0.5 * (a - b) * std::conj (w[(size_t) k]);
            buf[(size_t) k] = xe + std::complex<double> (0.0, 1.0) * xo;
        }
        fft.inverse (buf.data());
        for (int n = 0; n < H; ++n) { x[2 * n] = buf[(size_t) n].real(); x[2 * n + 1] = buf[(size_t) n].imag(); }
    }

private:
    int M = 2, H = 1;
    FFT fft;
    std::vector<std::complex<double>> buf, w;
};

// -----------------------------------------------------------------------------
// Module 2 — Ducking spectral façon soothe (mode Hard, sidechain externe)
//
//  Détection, à chaque bloc de B échantillons, sur la clé (le kick) :
//   1. spectre de la clé sur trois fenêtres : courte (Na, 93 ms) pour le sub, rapide (Na / 2,
//      46 ms) au-dessus de 120 Hz pour le knock, longue (NL, 372 ms, tous les 4 blocs) pour placer
//      au Hz près les résonances tenues sous 120 Hz. Méthode de la dérivée (FFT avec la dérivée de
//      la fenêtre) : fréquence instantanée et pente d'amplitude de chaque pic → la coupe suit le
//      niveau du kick à l'instant présent, pas la moyenne de la fenêtre ;
//   2. tendance du spectre (moyenne glissante sur ±1/2 octave) ; les résonances sont ce
//      qui dépasse de la tendance (« passe-haut » le long des fréquences) ;
//   3. mode Hard : la coupe dépend du niveau absolu au-dessus d'un seuil interne, fixé par
//      la profondeur ; la sélectivité (Détail) ne garde que les résonances les plus nettes ;
//   4. arrondi le long des fréquences (Détail bas → coupes larges, haut → étroites) ;
//      filtres bas / haut ; plafond doux (max cut) ;
//   5. attaque et release par bin, plus rapides dans l'aigu.
//  Application sur le signal principal :
//   - phase minimale : filtre FIR à phase minimale (cepstre, NL / 2 points) calculé à chaque
//     bloc et appliqué par convolution partitionnée, avec fondu entre filtres ; la clé est
//     analysée en avance (anticipation) pour que la coupe soit en place quand le kick arrive ;
//   - phase linéaire : même chose avec un FIR symétrique (plus de latence) ;
//   - analyse seule (mode Live) : la coupe pilote le banc de cloches IIR (LiveBank).
// -----------------------------------------------------------------------------
class SpectralDucker
{
public:
    enum Mode { analysisOnly = 0, minimumPhase = 1, linearPhase = 2 };

    Telemetry* tel = nullptr;                   // optionnel : affichage
    static constexpr double kPPO   = 48.0;      // points de grille par octave
    static constexpr double kF0    = 20.0;      // début de la grille (Hz)
    static constexpr double kSlope = 1.0;       // mode Hard : 1 dB de coupe par dB au-dessus du seuil
    static constexpr int kMaxPeaks = 32;
    static constexpr int kMaxLongPeaks = 64;
    static constexpr double kSplitHz = 120.0;   // sous cette fréquence, la fenêtre longue place les coupes
    static constexpr double kFastHz  = 120.0;   // au-dessus, la fenêtre rapide (Na / 2) suit le knock du kick
    static constexpr double kMuMax   = 150.0;   // pente d'amplitude max (1/s) pour le niveau à l'instant présent

    // Seuil interne (dBFS, niveau d'un pic du spectre de la clé) pour une profondeur de 0 à 10 :
    // 0 → +4,8 dBFS (rien), 5 → −22,2 dBFS (fondamental d'un 808 clippé creusé de ~19 dB), 10 → −49,2 dBFS
    static double thresholdDb (double depth) { return 4.8 - 5.4 * std::clamp (depth, 0.0, 10.0); }
    double futureFrac = 0.25;                   // part de la fenêtre courte après le bloc appliqué

    // windowShort : fenêtre courte Na (4096 à 44,1/48 kHz : réagit vite). windowLong : fenêtre longue
    // (16384 : sépare les résonances proches dans le sub), 0 = pas de fenêtre longue (mode Live).
    // blockSize : bloc / pas d'analyse B.
    void prepare (double sampleRate, int windowShort, int windowLong, int blockSize, Mode m)
    {
        fs = sampleRate;
        mode = m;
        Na = windowShort;
        dual = windowLong > windowShort;
        NL = dual ? windowLong : windowShort;
        B = blockSize;
        M = NL;                                  // grille du filtre : celle de la fenêtre longue
        nb = M / 2 + 1;
        nbS = Na / 2 + 1;
        nbL = NL / 2 + 1;
        Lh = Na / 2 - 1;                         // phase linéaire : FIR symétrique de 2·Lh + 1 = Na − 1 points
        Pmin = (M / 2) / B;                      // phase minimale : FIR de M / 2 points (186 ms à 44,1 kHz)
        Pmax = std::max (Pmin, (2 * Lh + 1 + B - 1) / B);
        // Anticipation : les fenêtres culminent sur le bloc appliqué. Elles regardent surtout le passé
        // et un peu l'avenir (fall = 1/4 de la fenêtre courte, 23 ms) : la coupe est en place à
        // l'attaque du kick sans creuser la basse longtemps avant. En mode Live (sans avance), la
        // fenêtre culmine 1/4 de fenêtre avant l'instant présent.
        fall = (int) std::lround (futureFrac * Na);
        D = mode == analysisOnly ? 0 : fall;
        Nf = Na / 2;
        nbF = Nf / 2 + 1;
        rfftS.prepare (Na);
        rfftF.prepare (Nf);
        rfftL.prepare (M);
        for (size_t i = 0; i < rfftSmall.size(); ++i)
            if ((256 << i) <= M) rfftSmall[i].prepare (256 << i);
        specD.assign ((size_t) nb, {});
        cotTab.assign ((size_t) nb, 0.0);
        for (int k = 1; k < M / 2; ++k) cotTab[(size_t) k] = 1.0 / std::tan (kPi * k / M);
        cfft.prepare (2 * B);

        // Fenêtres de Hann asymétriques (montée sur le passé, descente de « fall » sur l'avenir), leur
        // dérivée en 1/s (méthode de la dérivée : X_dh / X_h = −(μ + 2πi (f₀ − f)) donne la fréquence
        // instantanée f₀ et la pente d'amplitude μ de chaque résonance) et la correction qui ramène
        // le niveau moyen de la fenêtre au niveau à l'instant du sommet : 20 log (W(0) / W(μ)),
        // W(μ) = Σ h(t) e^{μ t}.
        auto makeWindow = [this] (std::vector<double>& w, std::vector<double>* dw, std::vector<double>* corr, int len, double& calOut)
        {
            w.assign ((size_t) len, 0.0);
            if (dw != nullptr) dw->assign ((size_t) len, 0.0);
            double sum = 0.0;
            const int nRise = len - fall;
            for (int n = 0; n < len; ++n)
            {
                const bool up = n < nRise;
                const double v = up ? 0.5 - 0.5 * std::cos (kPi * (n + 0.5) / nRise)
                                    : 0.5 + 0.5 * std::cos (kPi * (n - nRise + 0.5) / fall);
                w[(size_t) n] = v;
                sum += v;
                if (dw != nullptr)
                    (*dw)[(size_t) n] = up ?  fs * 0.5 * kPi / nRise * std::sin (kPi * (n + 0.5) / nRise)
                                           : -fs * 0.5 * kPi / fall  * std::sin (kPi * (n - nRise + 0.5) / fall);
            }
            calOut = 2.0 / sum;                  // un sinus pleine échelle ≈ 1
            if (corr != nullptr)
            {
                corr->assign ((size_t) (2 * (int) kMuMax + 1), 0.0);
                for (int mu = -(int) kMuMax; mu <= (int) kMuMax; ++mu)
                {
                    double W = 0.0;
                    for (int n = 0; n < len; ++n) W += w[(size_t) n] * std::exp (mu * (n - (nRise - 0.5)) / fs);
                    (*corr)[(size_t) (mu + (int) kMuMax)] = 20.0 * std::log10 (sum / W);
                }
            }
        };
        makeWindow (winS, &dwinS, &corrS, Na, calS);
        makeWindow (winF, &dwinF, &corrF, Nf, calF);
        makeWindow (winL, nullptr, nullptr, NL, calL);
        frame.assign ((size_t) M, 0.0);
        specS.assign ((size_t) nbS, {});
        specSd.assign ((size_t) nbS, {});
        specF.assign ((size_t) nbF, {});
        specFd.assign ((size_t) nbF, {});
        spec.assign ((size_t) nb, {});
        ampS.assign ((size_t) nbS, 0.0);
        ampF.assign ((size_t) nbF, 0.0);
        frame2.assign ((size_t) Na, 0.0);
        ampL.assign ((size_t) nbL, 0.0);
        state.assign ((size_t) nb, 0.0);
        designed.assign ((size_t) nb, 0.0);
        attC.assign ((size_t) nb, 1.0); relC.assign ((size_t) nb, 1.0);
        mainAmp.assign ((size_t) nbS, 0.0); mainAfter.assign ((size_t) nbS, 0.0);
        cep.assign ((size_t) M, 0.0);
        hTime.assign ((size_t) M, 0.0);

        // Grille log (48 points/octave) de 20 Hz à Nyquist, lue sur le spectre court
        G = (int) std::floor (kPPO * std::log2 ((0.5 * fs) / kF0)) + 1;
        gLevel.assign ((size_t) G, 0.0); gCut.assign ((size_t) G, 0.0); gPre.assign ((size_t) G + 1, 0.0);
        cellLo.assign ((size_t) G, 0); cellHi.assign ((size_t) G, -1); cellPos.assign ((size_t) G, 0.0);
        cellLoF.assign ((size_t) G, 0); cellHiF.assign ((size_t) G, -1); cellPosF.assign ((size_t) G, 0.0);
        envW.assign ((size_t) G, 24);
        const double binS = fs / Na, binD = fs / M;
        for (int gi = 0; gi < G; ++gi)
        {
            const double fc  = kF0 * std::pow (2.0, gi / kPPO);
            const double flo = kF0 * std::pow (2.0, (gi - 0.5) / kPPO);
            const double fhi = kF0 * std::pow (2.0, (gi + 0.5) / kPPO);
            cellLo[(size_t) gi] = std::clamp ((int) std::ceil (flo / binS), 0, nbS - 1);
            cellHi[(size_t) gi] = std::clamp ((int) std::floor (fhi / binS), -1, nbS - 1);
            cellPos[(size_t) gi] = fc / binS;
            const double binF = fs / Nf;
            cellLoF[(size_t) gi] = std::clamp ((int) std::ceil (flo / binF), 0, nbF - 1);
            cellHiF[(size_t) gi] = std::clamp ((int) std::floor (fhi / binF), -1, nbF - 1);
            cellPosF[(size_t) gi] = fc / binF;
            // tendance : ± 1/2 octave, mais jamais moins de ± 4 bins de résolution
            const double binUse = fc >= kFastHz ? fs / Nf : binS;
            envW[(size_t) gi] = std::max (24, (int) std::ceil (kPPO * std::log2 (1.0 + 4.0 * binUse / fc)));
        }
        binGrid.assign ((size_t) nb, 0.0);
        for (int k = 0; k < nb; ++k)
        {
            const double f = k * binD;
            binGrid[(size_t) k] = f <= kF0 ? 0.0 : std::min ((double) (G - 1), kPPO * std::log2 (f / kF0));
        }

        // Affichage : 240 points log. Coupe : max de la cellule (bins du filtre). Spectres : moyenne
        // d'énergie sur ± 1/12 d'octave (bins courts), lecture d'analyseur sans le peigne des harmoniques
        dispLo.assign (Telemetry::kSpec, 0); dispHi.assign (Telemetry::kSpec, -1); dispPos.assign (Telemetry::kSpec, 0.0);
        smLo.assign (Telemetry::kSpec, 0); smHi.assign (Telemetry::kSpec, -1); dispPosS.assign (Telemetry::kSpec, 0.0);
        for (int i = 0; i < Telemetry::kSpec; ++i)
        {
            const double f  = Telemetry::specFreq (i);
            const double fl = f * std::pow (1000.0, -0.5 / (Telemetry::kSpec - 1));
            const double fh = f * std::pow (1000.0,  0.5 / (Telemetry::kSpec - 1));
            dispLo[(size_t) i] = std::clamp ((int) std::ceil (fl / binD), 0, nb - 1);
            dispHi[(size_t) i] = std::clamp ((int) std::floor (fh / binD), -1, nb - 1);
            dispPos[(size_t) i] = std::clamp (f / binD, 0.0, (double) (nb - 1));
            smLo[(size_t) i] = std::clamp ((int) std::ceil (f * std::pow (2.0, -1.0 / 12.0) / binS), 0, nbS - 1);
            smHi[(size_t) i] = std::clamp ((int) std::floor (f * std::pow (2.0, 1.0 / 12.0) / binS), -1, nbS - 1);
            dispPosS[(size_t) i] = std::clamp (f / binS, 0.0, (double) (nbS - 1));
        }

        // Anneaux : clé (NL derniers échantillons), principal retardé, historique du principal
        keyRing.assign ((size_t) NL, 0.0f);
        keyDelay.prepare (Lh + 1);
        delayL.prepare (D + 1); delayR.prepare (D + 1);
        delayL.setDelay (D); delayR.setDelay (D);
        histLen = 1;
        while (histLen < Na + Lh + 2 * B) histLen <<= 1;
        histL.assign ((size_t) histLen, 0.0f); histR.assign ((size_t) histLen, 0.0f);

        // Convolution partitionnée (blocs de B, FFT de 2B, L et R empaquetés en un complexe)
        const size_t specLen = (size_t) (2 * B);
        fdl.assign ((size_t) Pmax * specLen, {});
        hOld.assign ((size_t) Pmax * specLen, {}); hNew.assign ((size_t) Pmax * specLen, {});
        cbuf.assign (specLen, {}); ybuf.assign (specLen, {}); ybuf2.assign (specLen, {});
        prevIn.assign ((size_t) B, {}); blockIn.assign ((size_t) B, {}); outBlock.assign ((size_t) B, {});
        xfade.assign ((size_t) B, 0.0);
        for (int j = 0; j < B; ++j) xfade[(size_t) j] = 0.5 - 0.5 * std::cos (kPi * (j + 0.5) / B);
        const int L = Pmin * B;                            // longueur du FIR à phase minimale
        taper.assign ((size_t) L, 1.0);
        for (int n = 0; n < L; ++n)                        // fin du FIR : demi-Hann sur le dernier quart
        {
            const int t0 = L - L / 4;
            if (n >= t0) taper[(size_t) n] = 0.5 + 0.5 * std::cos (kPi * (n - t0) / (L / 4));
        }
        // Phase linéaire : fenêtre de Tukey (plate au centre, bords adoucis sur 30 %)
        linWin.assign ((size_t) (2 * Lh + 1), 0.0);
        for (int i = 0; i <= 2 * Lh; ++i)
        {
            const double x = std::abs (i - Lh) / (double) (Lh + 1), a = 0.3;
            linWin[(size_t) i] = x < 1.0 - a ? 1.0 : 0.5 + 0.5 * std::cos (kPi * (x - (1.0 - a)) / a);
        }

        lastAtt = lastRel = -1.0;
        setMode (m);
    }

    // Latence la plus longue possible (mode Linéaire), pour dimensionner les retards du moteur
    int maxLatency() const { return fall + B + Lh; }

    void setMode (Mode m)
    {
        mode = m;
        P = mode == linearPhase ? Pmax : Pmin;
        keyDelay.setDelay (mode == linearPhase ? Lh : 0);
        reset();
    }

    void reset()
    {
        std::fill (keyRing.begin(), keyRing.end(), 0.0f);
        keyDelay.reset(); delayL.reset(); delayR.reset();
        std::fill (histL.begin(), histL.end(), 0.0f); std::fill (histR.begin(), histR.end(), 0.0f);
        std::fill (state.begin(), state.end(), 0.0);
        std::fill (designed.begin(), designed.end(), 0.0);
        std::fill (fdl.begin(), fdl.end(), std::complex<double> {});
        std::fill (prevIn.begin(), prevIn.end(), std::complex<double> {});
        std::fill (outBlock.begin(), outBlock.end(), std::complex<double> {});
        kpos = bpos = hpos = fdlPos = 0;
        blockCount = 0; numLong = 0;
        oldActive = false;
        maxCut = 0.0; bassGrDb = 0.0;
        dispCount = 0;
    }

    // Latence du chemin principal (échantillons)
    int getLatency() const
    {
        if (mode == analysisOnly) return 0;
        return D + B + (mode == linearPhase ? Lh : 0);
    }

    // Modes à phase minimale ou linéaire : un échantillon du principal (L, R) et de la clé
    void processSample (float xl, float xr, float key, float& yl, float& yr, const Params& p, double enable)
    {
        keyRing[(size_t) kpos] = keyDelay.process (key);
        if (++kpos >= NL) kpos = 0;
        const float dl = delayL.process (xl), dr = delayR.process (xr);
        histL[(size_t) hpos] = dl; histR[(size_t) hpos] = dr;
        hpos = (hpos + 1) & (histLen - 1);
        blockIn[(size_t) bpos] = { dl, dr };
        yl = (float) outBlock[(size_t) bpos].real();
        yr = (float) outBlock[(size_t) bpos].imag();
        if (++bpos >= B)
        {
            bpos = 0;
            analyze (p, enable);
            convolveBlock();
        }
    }

    // Mode Live : analyse seule, sans toucher au signal. Vrai à chaque nouveau bloc analysé.
    bool analyzeSample (float xl, float xr, float key, const Params& p, double enable)
    {
        keyRing[(size_t) kpos] = key;
        if (++kpos >= NL) kpos = 0;
        histL[(size_t) hpos] = xl; histR[(size_t) hpos] = xr;
        hpos = (hpos + 1) & (histLen - 1);
        if (++bpos >= B)
        {
            bpos = 0;
            analyze (p, enable);
            return true;
        }
        return false;
    }

    // Coupe courante (dB, positive) à une fréquence donnée, après attaque / release
    double cutAtHz (double f) const
    {
        const double k = f * M / fs;
        const int k0 = std::clamp ((int) k, 0, nb - 1), k1 = std::min (k0 + 1, nb - 1);
        const double fr = std::clamp (k - k0, 0.0, 1.0);
        return state[(size_t) k0] * (1.0 - fr) + state[(size_t) k1] * fr;
    }

    double bassGrDb = 0.0;      // tests et mètres : coupe max entre 30 et 300 Hz
    int getBlockSize() const { return B; }

private:
    // ------------------------------------------------------------------ détection
    void analyze (const Params& p, double enable)
    {
        // 1. Spectres de la clé : court (Na, 93 ms) et rapide (Na / 2, 46 ms) à chaque bloc, chacun avec
        //    sa fenêtre dérivée (fréquence instantanée et pente d'amplitude) ; long un bloc sur quatre
        auto keyFrame = [this] (int len, const std::vector<double>& w, const std::vector<double>* dw)
        {
            int idx = kpos - len;
            if (idx < 0) idx += NL;
            for (int n = 0; n < len; ++n)
            {
                const double x = keyRing[(size_t) idx];
                frame[(size_t) n] = x * w[(size_t) n];
                if (dw != nullptr) frame2[(size_t) n] = x * (*dw)[(size_t) n];
                if (++idx >= NL) idx = 0;
            }
        };
        keyFrame (Na, winS, &dwinS);
        rfftS.forward (frame.data(), specS.data());
        rfftS.forward (frame2.data(), specSd.data());
        for (int k = 0; k < nbS; ++k) ampS[(size_t) k] = std::abs (specS[(size_t) k]) * calS;
        keyFrame (Nf, winF, &dwinF);
        rfftF.forward (frame.data(), specF.data());
        rfftF.forward (frame2.data(), specFd.data());
        for (int k = 0; k < nbF; ++k) ampF[(size_t) k] = std::abs (specF[(size_t) k]) * calF;
        if (dual && (blockCount++ % 4) == 0)                // toutes les 46 ms
        {
            keyFrame (NL, winL, nullptr);
            rfftL.forward (frame.data(), spec.data());
            for (int k = 0; k < nbL; ++k) ampL[(size_t) k] = std::abs (spec[(size_t) k]) * calL;
            findLongPeaks();
        }

        // 2. Niveau sur la grille log (max des bins de la cellule, sinon interpolation) : spectre court
        //    sous kFastHz, rapide au-dessus, fondu sur ± 1/6 d'octave
        auto cellLevel = [] (const std::vector<double>& amp, int lo, int hi, double c, int nbins)
        {
            if (hi >= lo)
            {
                double a = 0.0;
                for (int k = lo; k <= hi; ++k) a = std::max (a, amp[(size_t) k]);
                return a;
            }
            const int k0 = std::clamp ((int) std::floor (c), 0, nbins - 1), k1 = std::min (k0 + 1, nbins - 1);
            const double fr = std::clamp (c - k0, 0.0, 1.0);
            return amp[(size_t) k0] * (1.0 - fr) + amp[(size_t) k1] * fr;
        };
        const double gFast = kPPO * std::log2 (kFastHz / kF0), gFade = kPPO / 6.0;
        for (int gi = 0; gi < G; ++gi)
        {
            const double xf = std::clamp ((gi - gFast) / (2.0 * gFade) + 0.5, 0.0, 1.0);
            double lv = 0.0;
            if (xf < 1.0)
                lv += (1.0 - xf) * linToDb (cellLevel (ampS, cellLo[(size_t) gi], cellHi[(size_t) gi], cellPos[(size_t) gi], nbS));
            if (xf > 0.0)
                lv += xf * linToDb (cellLevel (ampF, cellLoF[(size_t) gi], cellHiF[(size_t) gi], cellPosF[(size_t) gi], nbF));
            gLevel[(size_t) gi] = lv;
        }

        // 3. Tendance du spectre (moyenne glissante en dB, ± 1/2 octave) : une résonance est ce qui
        //    en dépasse
        gPre[0] = 0.0;
        for (int gi = 0; gi < G; ++gi) gPre[(size_t) gi + 1] = gPre[(size_t) gi] + gLevel[(size_t) gi];
        auto trendAt = [this] (int gi)
        {
            const int w = envW[(size_t) gi];
            const int j0 = std::max (0, gi - w), j1 = std::min (G - 1, gi + w);
            return (gPre[(size_t) j1 + 1] - gPre[(size_t) j0]) / (j1 - j0 + 1);
        };

        // 4. Résonances de la clé (mode Hard), sur le spectre court (il réagit vite) : maxima locaux
        //    au-dessus du seuil fixé par la profondeur, gardés s'ils dépassent nettement la tendance ou
        //    s'ils sont proches de la résonance principale (sélectivité, montée avec Détail).
        //    Dans le sub, la fenêtre longue les remplace par ses propres pics, au Hz près, et sépare
        //    deux résonances que la fenêtre courte confond.
        const double detail = std::clamp ((double) p.specDetail, 0.0, 1.0);
        const double thr = thresholdDb (p.specDepth);
        const double cap = std::clamp ((double) p.specMaxCutDb, 0.0, 40.0);
        const double promMin = 1.0 + 2.0 * detail, promRange = 5.0;          // dB au-dessus de la tendance
        const double domZero = 24.0 - 15.0 * detail;                          // dB sous la résonance principale
        const double fLo = std::clamp ((double) p.specLowHz, kF0, 0.45 * fs);
        const double fHi = std::clamp ((double) p.specHighHz, fLo * 1.06, 0.49 * fs);
        fHiEff = fHi * std::pow (2.0, 1.0 / 6.0);              // bord adouci compris
        const double binS = fs / Na, binL = fs / NL, binF = fs / Nf;
        const double fScanLo = fLo / 1.19, fScanHi = fHi * 1.19;
        const int kLoS = std::max (2, (int) std::floor (fScanLo / binS));
        const int kHiS = std::min (nbS - 3, (int) std::ceil (std::min (fScanHi, kFastHz) / binS));
        const int kLoF = std::max (2, (int) std::floor (std::max (fScanLo, kFastHz) / binF));
        const int kHiF = std::min (nbF - 3, (int) std::ceil (fScanHi / binF));
        double lmax = 0.0;
        for (int k = kLoS; k <= kHiS; ++k) lmax = std::max (lmax, ampS[(size_t) k]);
        for (int k = kLoF; k <= kHiF; ++k) lmax = std::max (lmax, ampF[(size_t) k]);
        lmax = linToDb (lmax);
        numPeaks = 0;
        std::fill (longUsed.begin(), longUsed.end(), (char) 0);
        auto addPeak = [this] (double f, double cut, double sigHz)
        {
            if (f <= kF0 || cut <= 0.0) return;
            int slot = numPeaks;
            if (numPeaks == kMaxPeaks)
            {
                slot = 0;
                for (int j = 1; j < kMaxPeaks; ++j) if (peakCut[(size_t) j] < peakCut[(size_t) slot]) slot = j;
                if (peakCut[(size_t) slot] >= cut) return;
            }
            else ++numPeaks;
            peakPos[(size_t) slot] = kPPO * std::log2 (f / kF0);
            peakCut[(size_t) slot] = cut;
            peakSig[(size_t) slot] = kPPO * std::log2 (1.0 + sigHz / f);    // largeur minimale (grille)
        };
        // Plafond doux (« smooth min ») : la coupe suit le niveau dB pour dB jusqu'à 1,5 dB du max cut
        auto softCap = [cap] (double x)
        {
            if (cap <= 1.0e-6 || x <= 0.0) return 0.0;
            const double k = 1.5;
            return std::max (0.0, -k * std::log (std::exp (-x / k) + std::exp (-cap / k)));
        };

        // Une passe de détection sur un spectre (court : sub, avec la fenêtre longue ; rapide : knock).
        // Forme (saillance, dominance) jugée sur le niveau moyen de la fenêtre ; coupe calculée sur le
        // niveau à l'instant présent (pente d'amplitude μ de la résonance) : elle suit la montée et la
        // chute du kick au lieu de la moyenne des 93 ms.
        auto scan = [&] (const std::vector<double>& amp, const std::vector<std::complex<double>>& X,
                         const std::vector<std::complex<double>>& Xd, const std::vector<double>& corr,
                         double bin, int kA, int kB, bool withLong)
        {
            for (int k = kA; k <= kB; ++k)
            {
                const double a = amp[(size_t) k];
                if (! (a > amp[(size_t) k - 1] && a >= amp[(size_t) k + 1])) continue;
                const double L = linToDb (a);
                if (L <= thr - 6.0) continue;
                const double Lm = linToDb (amp[(size_t) k - 1]), Lp = linToDb (amp[(size_t) k + 1]);
                const double den = Lm - 2.0 * L + Lp;
                const double d = std::abs (den) > 1.0e-12 ? std::clamp (0.5 * (Lm - Lp) / den, -0.5, 0.5) : 0.0;
                const double level = L - 0.25 * (Lm - Lp) * d;
                // Méthode de la dérivée : fréquence instantanée (au centième de bin pour un sinus) et
                // pente d'amplitude μ (1/s) de la résonance
                const std::complex<double> R = Xd[(size_t) k] / X[(size_t) k];
                double f = (k + d) * bin;
                const double fInst = k * bin - R.imag() / (2.0 * kPi);
                if (std::abs (fInst - f) < 0.6 * bin) f = fInst;
                if (f <= kF0) continue;
                const double mu = std::clamp (-R.real(), -kMuMax + 1.0e-6, kMuMax - 1.0e-6);
                const double mi = mu + kMuMax;
                const int m0 = (int) mi;
                const double corrDb = corr[(size_t) m0] + (mi - m0) * (corr[(size_t) m0 + 1] - corr[(size_t) m0]);
                const double levelNow = level + std::clamp (corrDb, -24.0, 6.0);
                if (levelNow <= thr) continue;
                const int gi = std::clamp ((int) std::lround (kPPO * std::log2 (f / kF0)), 0, G - 1);
                const double weight = std::max (smoothstep ((level - trendAt (gi) - promMin) / promRange),
                                                smoothstep ((level - (lmax - domZero)) / (domZero - 3.0)));
                if (weight <= 0.0) continue;

                // Dans le sub : les pics de la fenêtre longue à ± 1/2 bin court de ce pic, s'ils sont
                // aussi forts que lui (résonance tenue : la fenêtre longue la voit entière), le
                // remplacent : niveau à l'instant présent du spectre court, équilibre entre eux du long,
                // au Hz près. Sinon la résonance est brève ou bouge (la chute de hauteur du kick) : la
                // fenêtre rapide, centrée sur l'instant présent, donne sa fréquence et son niveau actuels.
                int group[8];
                int ng = 0;
                double gmax = -300.0, gpow = 0.0;
                if (withLong && dual && f < kSplitHz)
                    for (int j = 0; j < numLong && ng < 8; ++j)
                        if (! longUsed[(size_t) j] && std::abs (longF[(size_t) j] - f) <= bin)
                        {
                            group[ng++] = j;
                            gmax = std::max (gmax, longL[(size_t) j]);
                            gpow += std::pow (10.0, 0.1 * longL[(size_t) j]);
                        }
                // tenue = la fenêtre longue y voit autant d'énergie que la courte (somme du groupe :
                // deux résonances proches qui battent dans la fenêtre courte comptent ensemble)
                const double gLong = 10.0 * std::log10 (gpow + 1.0e-30);
                const bool sustained = ng > 0 && gLong >= level - 6.0;
                if (withLong && ! sustained)
                {
                    const int kc = std::clamp ((int) std::lround (f / binF), 2, nbF - 3);
                    int kq = kc;
                    for (int j = kc - 1; j <= kc + 1; ++j) if (ampF[(size_t) j] > ampF[(size_t) kq]) kq = j;
                    const std::complex<double> RF = specFd[(size_t) kq] / specF[(size_t) kq];
                    const double fF = kq * binF - RF.imag() / (2.0 * kPi);
                    if (std::abs (fF - f) < 1.5 * bin && fF > kF0)
                    {
                        const double muF = std::clamp (-RF.real(), -kMuMax + 1.0e-6, kMuMax - 1.0e-6);
                        const double mF = muF + kMuMax;
                        const int mF0 = (int) mF;
                        const double cF = corrF[(size_t) mF0] + (mF - mF0) * (corrF[(size_t) mF0 + 1] - corrF[(size_t) mF0]);
                        const double lvF = linToDb (ampF[(size_t) kq]) + std::clamp (cF, -24.0, 6.0);
                        const double lvMove = std::max (levelNow, lvF);
                        if (lvMove > thr) addPeak (fF, softCap (kSlope * (lvMove - thr) * weight), 0.75 * bin);
                        continue;
                    }
                }
                int kept = 0;
                if (sustained)
                {
                    const double lvSus = levelNow;
                    for (int q = 0; q < ng; ++q)
                    {
                        const int j = group[q];
                        const double rel = longL[(size_t) j] - gmax;
                        if (rel < -12.0) continue;               // lobes secondaires, traînées du passé
                        longUsed[(size_t) j] = 1;
                        addPeak (longF[(size_t) j], softCap (kSlope * (lvSus + rel - thr) * weight), 0.75 * binL);
                        ++kept;
                    }
                }
                if (kept == 0)
                    addPeak (f, softCap (kSlope * (levelNow - thr) * weight), (withLong ? 0.75 : 0.5) * bin);
            }
        };
        scan (ampS, specS, specSd, corrS, binS, kLoS, kHiS, true);
        scan (ampF, specF, specFd, corrF, binF, kLoF, kHiF, false);

        // 5. Une cloche gaussienne par résonance (jamais de plateau) : Détail 0 → σ = 0,6 octave
        //    (large), 60 % → 0,13 octave, 100 % → 0,05 octave, jamais plus étroite que ce que
        //    l'analyse sait séparer. Filtres bas / haut adoucis sur 1/6 d'octave.
        const double sigma = 0.6 * std::pow (0.08, detail) * kPPO;
        std::array<double, kMaxPeaks> inv2s2 {};
        for (int j = 0; j < numPeaks; ++j)
        {
            const double sg = std::max (sigma, peakSig[(size_t) j]);
            inv2s2[(size_t) j] = 1.0 / (2.0 * sg * sg);
        }
        const double gFLo = kPPO * std::log2 (fLo / kF0), gFHi = kPPO * std::log2 (fHi / kF0);
        const double edge = kPPO / 6.0;
        for (int gi = 0; gi < G; ++gi)
        {
            double v = 0.0;
            for (int j = 0; j < numPeaks; ++j)
            {
                const double dd = gi - peakPos[(size_t) j];
                v = std::max (v, peakCut[(size_t) j] * std::exp (-dd * dd * inv2s2[(size_t) j]));
            }
            const double band = smoothstep ((gi - gFLo) / edge + 0.5) * smoothstep ((gFHi - gi) / edge + 0.5);
            gCut[(size_t) gi] = v * band;
        }

        // 7. Retour aux bins, puis attaque / release par bin (plus rapides dans l'aigu)
        updateTimeConstants (p);
        double mx = 0.0, bassMax = 0.0;
        drift = 0.0; rise = 0.0;
        const double binHz = fs / M;
        for (int k = 0; k < nb; ++k)
        {
            const double gp = binGrid[(size_t) k];
            const int i0 = (int) std::floor (gp), i1 = std::min (i0 + 1, G - 1);
            const double fr = gp - i0;
            const double t = (gCut[(size_t) i0] * (1.0 - fr) + gCut[(size_t) i1] * fr) * enable;
            double& s = state[(size_t) k];
            s += (t - s) * (t > s ? attC[(size_t) k] : relC[(size_t) k]);
            if (s < 1.0e-4) s = 0.0;
            mx = std::max (mx, s);
            drift = std::max (drift, std::abs (s - designed[(size_t) k]));
            rise = std::max (rise, s - designed[(size_t) k]);
            const double f = k * binHz;
            if (f >= 30.0 && f <= 300.0) bassMax = std::max (bassMax, s);
        }
        maxCut = mx;
        bassGrDb = bassMax;

        if (tel != nullptr && tel->displayWanted.load (std::memory_order_relaxed) && ++dispCount >= dispEvery())
        {
            dispCount = 0;
            publishDisplay();
        }
    }

    // Attaque / release : constantes de temps données à 50 Hz (le corps d'un kick), × √(50 / f)
    // (bornées) : plus rapides dans l'aigu, comme dans soothe
    void updateTimeConstants (const Params& p)
    {
        const double att = std::clamp ((double) p.specAttackMs, 0.1, 100.0);
        const double rel = std::clamp ((double) p.specReleaseMs, 10.0, 1000.0);
        if (std::abs (att - lastAtt) < 1.0e-9 && std::abs (rel - lastRel) < 1.0e-9) return;
        lastAtt = att; lastRel = rel;
        const double binHz = fs / M;
        for (int k = 0; k < nb; ++k)
        {
            const double f = std::max (20.0, k * binHz);
            const double scale = std::clamp (std::sqrt (50.0 / f), 0.2, 1.5);
            attC[(size_t) k] = 1.0 - std::exp (-(double) B / (att * scale * 0.001 * fs));
            relC[(size_t) k] = 1.0 - std::exp (-(double) B / (rel * scale * 0.001 * fs));
        }
    }

    // ------------------------------------------------------------------ application
    // Filtre du bloc : phase minimale (cepstre réel) ou linéaire (FIR symétrique fenêtré)
    void design()
    {
        const double ln10_20 = std::log (10.0) / 20.0;
        if (mode == minimumPhase)
        {
            // Cepstre calculé sur la seule bande où la coupe existe (même pas en fréquence, grille
            // Md plus courte : 2 grandes FFT de moins). La grille courte replie la queue en 1/f de
            // la phase minimale ; on la retire puis on la prolonge au-delà de la bande, par le
            // développement de la transformée de Hilbert discrète (moments de la coupe par
            // parité, exact au 2e ordre). Écart avec la conception pleine grille < 0,01 dB.
            const double fCut = 1.5 * fHiEff + 300.0;
            int Md = 256;
            while (Md < M && 0.5 * Md * fs / M < fCut) Md <<= 1;
            const int nd = Md / 2 + 1, R = M / Md;
            auto& rf = rfftSmall[(size_t) designIndex (Md)];
            double mom0[2] = { 0.0, 0.0 }, mom2[2] = { 0.0, 0.0 };   // moments de la coupe, par parité
            for (int k = 0; k < nd; ++k)
            {
                const double L = -state[(size_t) k] * ln10_20;
                specD[(size_t) k] = { L, 0.0 };
                const double w = k == 0 ? 1.0 : 2.0;              // spectre pair : ±k
                mom0[k & 1] += w * L;
                mom2[k & 1] += w * L * (double) k * (double) k;
            }
            rf.inverse (specD.data(), cep.data());                       // cepstre réel (pair)
            for (int n = 1; n < Md / 2; ++n) cep[(size_t) n] *= 2.0;     // repliement causal
            for (int n = Md / 2 + 1; n < Md; ++n) cep[(size_t) n] = 0.0;
            rf.forward (cep.data(), specD.data());
            auto tail = [&] (int k, int r, int n)                        // queue de phase, grille n = M / r
            {
                const int c = (k & 1) ^ 1;
                const double ct = cotTab[(size_t) (k * r)], a = kPi / n;
                return -(2.0 / n) * (mom0[c] * ct + a * a * mom2[c] * ct * (1.0 + ct * ct));
            };
            for (int k = 0; k < nd; ++k)                                 // exponentielle complexe
            {
                double ph = specD[(size_t) k].imag();
                if (k > 0 && R > 1) ph += tail (k, 1, M) - tail (k, R, Md);
                const double mag = std::exp (specD[(size_t) k].real());
                spec[(size_t) k] = { mag * std::cos (ph), mag * std::sin (ph) };
            }
            for (int k = nd; k < nb; ++k)                                // gain 1, phase de queue (petite)
            {
                const double ph = tail (k, 1, M), p2 = ph * ph;
                if (std::abs (ph) < 0.1)
                    spec[(size_t) k] = { 1.0 - p2 * (0.5 - p2 / 24.0), ph * (1.0 - p2 * (1.0 / 6.0 - p2 / 120.0)) };
                else
                    spec[(size_t) k] = { std::cos (ph), std::sin (ph) };
            }
            rfftL.inverse (spec.data(), hTime.data());                   // réponse à phase minimale
            for (int n = 0; n < Pmin * B; ++n) hTime[(size_t) n] *= taper[(size_t) n];
        }
        else
        {
            for (int k = 0; k < nb; ++k) spec[(size_t) k] = { dbToLin (-state[(size_t) k]), 0.0 };
            rfftL.inverse (spec.data(), cep.data());                     // réponse à phase nulle (paire)
            std::fill (hTime.begin(), hTime.end(), 0.0);
            for (int m = 0; m <= 2 * Lh; ++m)
            {
                const int n = m - Lh;
                hTime[(size_t) m] = cep[(size_t) ((n + M) % M)] * linWin[(size_t) m];
            }
        }
        // Spectres des partitions (deux partitions réelles par FFT complexe)
        const int L2 = 2 * B;
        for (int pp = 0; pp < P; pp += 2)
        {
            for (int n = 0; n < L2; ++n)
            {
                const double a = n < B ? hTime[(size_t) (pp * B + n)] : 0.0;
                const double b = (n < B && pp + 1 < P) ? hTime[(size_t) ((pp + 1) * B + n)] : 0.0;
                cbuf[(size_t) n] = { a, b };
            }
            cfft.forward (cbuf.data());
            auto* ha = &hNew[(size_t) pp * (size_t) L2];
            auto* hb = pp + 1 < P ? &hNew[(size_t) (pp + 1) * (size_t) L2] : nullptr;
            for (int k = 0; k < L2; ++k)
            {
                const auto z = cbuf[(size_t) k], zc = std::conj (cbuf[(size_t) ((L2 - k) % L2)]);
                ha[k] = 0.5 * (z + zc);
                if (hb != nullptr) hb[k] = std::complex<double> (0.0, -0.5) * (z - zc);
            }
        }
    }

    // Sortie du bloc avec un jeu de partitions (overlap-save)
    void convolveWith (const std::vector<std::complex<double>>& h, std::vector<std::complex<double>>& out)
    {
        const int L2 = 2 * B;
        std::fill (out.begin(), out.end(), std::complex<double> {});
        for (int pp = 0; pp < P; ++pp)
        {
            int slot = fdlPos - pp;
            if (slot < 0) slot += P;
            const auto* x = &fdl[(size_t) slot * (size_t) L2];
            const auto* hp = &h[(size_t) pp * (size_t) L2];
            for (int k = 0; k < L2; ++k) out[(size_t) k] += x[k] * hp[k];
        }
        cfft.inverse (out.data());
    }

    // Entrée retardée (sans filtre) : en phase linéaire, le filtre neutre est un retard de Lh
    std::complex<double> dryAt (int j) const
    {
        if (mode != linearPhase) return blockIn[(size_t) j];
        const int idx = (hpos - B + j - Lh + 4 * histLen) & (histLen - 1);
        return { histL[(size_t) idx], histR[(size_t) idx] };
    }

    void convolveBlock()
    {
        const int L2 = 2 * B;
        // FDL : spectre de [bloc précédent, bloc courant]
        fdlPos = (fdlPos + 1) % P;
        auto* slot = &fdl[(size_t) fdlPos * (size_t) L2];
        for (int n = 0; n < B; ++n) { slot[n] = prevIn[(size_t) n]; slot[n + B] = blockIn[(size_t) n]; }
        cfft.forward (slot);
        std::copy (blockIn.begin(), blockIn.end(), prevIn.begin());

        const bool active = maxCut > 1.0e-3;
        if (! active && ! oldActive)
        {
            for (int j = 0; j < B; ++j) outBlock[(size_t) j] = dryAt (j);
            return;
        }
        // Nouveau filtre : tout de suite si la coupe se creuse (attaque), sinon au plus un bloc sur
        // deux et seulement si elle a bougé de plus de 0,05 dB quelque part
        ++sinceDesign;
        const bool redesign = ! active || ! oldActive || rise > 0.5 || drift > 1.0 || (drift > 0.05 && sinceDesign >= 2);
        if (! redesign)
        {
            convolveWith (hOld, ybuf);
            for (int j = 0; j < B; ++j) outBlock[(size_t) j] = ybuf[(size_t) (B + j)];
            return;
        }
        sinceDesign = 0;
        if (active)
        {
            design();
            std::copy (state.begin(), state.end(), designed.begin());
        }
        else std::fill (designed.begin(), designed.end(), 0.0);
        if (oldActive) convolveWith (hOld, ybuf);
        if (active)    convolveWith (hNew, ybuf2);
        for (int j = 0; j < B; ++j)
        {
            const auto a = oldActive ? ybuf[(size_t) (B + j)] : dryAt (j);
            const auto b = active ? ybuf2[(size_t) (B + j)] : dryAt (j);
            const double w = xfade[(size_t) j];
            outBlock[(size_t) j] = a * (1.0 - w) + b * w;
        }
        if (active) std::swap (hOld, hNew);
        oldActive = active;
    }

    // ------------------------------------------------------------------ affichage
    int dispEvery() const { return std::max (1, (int) std::lround (0.02 * fs / B)); }   // ≈ 50 images/s

    void publishDisplay()
    {
        // Spectre du principal : les Na derniers échantillons retardés (mono), fenêtre courte
        for (int n = 0; n < Na; ++n)
        {
            const int idx = (hpos - Na + n + 4 * histLen) & (histLen - 1);
            frame[(size_t) n] = 0.5 * ((double) histL[(size_t) idx] + histR[(size_t) idx]) * winS[(size_t) n];
        }
        rfftS.forward (frame.data(), specS.data());
        for (int k = 0; k < nbS; ++k) mainAmp[(size_t) k] = std::abs (specS[(size_t) k]) * calS;
        const int ratio = M / Na;
        for (int k = 0; k < nbS; ++k)
        {
            const double st = state[(size_t) std::min (nb - 1, k * ratio)];
            mainAfter[(size_t) k] = mainAmp[(size_t) k] * (st > 0.0 ? dbToLin (-st) : 1.0);
        }
        auto interpD = [this] (const std::vector<double>& v, int i)                   // bins du filtre
        {
            const double dp = dispPos[(size_t) i];
            const int k0 = std::min ((int) dp, nb - 1), k1 = std::min (k0 + 1, nb - 1);
            const double fr = dp - k0;
            return v[(size_t) k0] * (1.0 - fr) + v[(size_t) k1] * fr;
        };
        auto interpS = [this] (const std::vector<double>& v, int i)                   // bins courts
        {
            const double dp = dispPosS[(size_t) i];
            const int k0 = std::min ((int) dp, nbS - 1), k1 = std::min (k0 + 1, nbS - 1);
            const double fr = dp - k0;
            return v[(size_t) k0] * (1.0 - fr) + v[(size_t) k1] * fr;
        };
        auto cellMax = [this, &interpD] (const std::vector<double>& v, int i)         // coupe
        {
            const int lo = dispLo[(size_t) i], hi = dispHi[(size_t) i];
            if (hi < lo) return interpD (v, i);
            double r = 0.0;
            for (int k = lo; k <= hi; ++k) r = std::max (r, v[(size_t) k]);
            return r;
        };
        auto smooth = [this, &interpS] (const std::vector<double>& v, int i)          // spectres
        {
            const int lo = smLo[(size_t) i], hi = smHi[(size_t) i];
            if (hi <= lo) return interpS (v, i);
            double e = 0.0;
            for (int k = lo; k <= hi; ++k) e += v[(size_t) k] * v[(size_t) k];
            return std::sqrt (e / (hi - lo + 1));
        };
        for (int i = 0; i < Telemetry::kSpec; ++i)
        {
            tel->specBeforeDb[(size_t) i].store ((float) linToDb (smooth (mainAmp, i)), std::memory_order_relaxed);
            tel->specAfterDb[(size_t) i].store ((float) linToDb (smooth (mainAfter, i)), std::memory_order_relaxed);
            tel->specKeyDb[(size_t) i].store ((float) linToDb (smooth (ampS, i)), std::memory_order_relaxed);
            tel->specGrDb[(size_t) i].store ((float) cellMax (state, i), std::memory_order_relaxed);
        }
        double mc = 0.0, mHz = 0.0;
        for (int k = 1; k < nb; ++k)
            if (state[(size_t) k] > mc) { mc = state[(size_t) k]; mHz = k * fs / M; }
        tel->specMaxCutDb.store ((float) mc, std::memory_order_relaxed);
        tel->specMaxCutHz.store ((float) mHz, std::memory_order_relaxed);
        tel->specFrames.fetch_add (1, std::memory_order_relaxed);
    }

    // Pics du spectre long (sub) : fréquence et niveau par interpolation parabolique des dB
    void findLongPeaks()
    {
        numLong = 0;
        const double binL = fs / NL;
        const int kHi = std::min (nbL - 2, (int) std::ceil (1.3 * kSplitHz / binL));
        for (int k = 2; k <= kHi && numLong < kMaxLongPeaks; ++k)
        {
            const double a = ampL[(size_t) k];
            if (! (a > ampL[(size_t) k - 1] && a >= ampL[(size_t) k + 1]) || a < 1.0e-6) continue;
            const double L = linToDb (a), Lm = linToDb (ampL[(size_t) k - 1]), Lp = linToDb (ampL[(size_t) k + 1]);
            const double den = Lm - 2.0 * L + Lp;
            const double d = std::abs (den) > 1.0e-12 ? std::clamp (0.5 * (Lm - Lp) / den, -0.5, 0.5) : 0.0;
            longF[(size_t) numLong] = (k + d) * binL;
            longL[(size_t) numLong] = L - 0.25 * (Lm - Lp) * d;
            ++numLong;
        }
    }

    static int designIndex (int md)
    {
        int i = 0;
        while ((256 << i) < md) ++i;
        return i;
    }

    static double smoothstep (double x)
    {
        x = std::clamp (x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    }

    Mode mode = minimumPhase;
    double fs = 44100.0, calS = 1.0, calF = 1.0, calL = 1.0, maxCut = 0.0, drift = 0.0, rise = 0.0, lastAtt = -1.0, lastRel = -1.0, fHiEff = 500.0;
    int Na = 4096, Nf = 2048, NL = 16384, B = 512, M = 16384, nb = 8193, nbS = 2049, nbF = 1025, nbL = 8193;
    int P = 16, Pmin = 16, Pmax = 16, D = 1024, fall = 1024, Lh = 2047, G = 1;
    int kpos = 0, bpos = 0, hpos = 0, histLen = 1, fdlPos = 0, dispCount = 0, numPeaks = 0, numLong = 0, sinceDesign = 0;
    unsigned blockCount = 0;
    bool oldActive = false, dual = true;
    std::array<double, kMaxPeaks> peakPos {}, peakCut {}, peakSig {};
    std::array<double, kMaxLongPeaks> longF {}, longL {};
    std::array<char, kMaxLongPeaks> longUsed {};
    RealFFT rfftS, rfftF, rfftL;
    std::array<RealFFT, 9> rfftSmall;           // 256 … 65536 : conception du filtre sur la bande utile
    FFT cfft;
    DelayLine keyDelay, delayL, delayR;
    std::vector<double> cotTab;                 // cot (π k / M) : queue de phase de la conception réduite
    std::vector<double> winF, dwinS, dwinF, corrS, corrF, ampF, frame2;   // fenêtre rapide, dérivées, niveau à l'instant présent
    std::vector<double> cellPosF;
    std::vector<int> cellLoF, cellHiF;
    std::vector<std::complex<double>> specSd, specF, specFd;
    std::vector<double> winS, winL, frame, ampS, ampL, state, designed, attC, relC, mainAmp, mainAfter, cep, hTime, taper, linWin, xfade;
    std::vector<double> gLevel, gCut, gPre, cellPos, binGrid, dispPos, dispPosS;
    std::vector<int> cellLo, cellHi, envW, dispLo, dispHi, smLo, smHi;
    std::vector<float> keyRing, histL, histR;
    std::vector<std::complex<double>> specS, spec, specD, fdl, hOld, hNew, cbuf, ybuf, ybuf2, prevIn, blockIn, outBlock;
};

// -----------------------------------------------------------------------------
// Mode Live : banc de cloches IIR (1/6 d'octave, phase minimale, latence nulle)
// piloté par l'analyse de la clé. Les gains sont corrigés par la matrice
// d'interaction des cloches pour que leur somme suive la coupe visée.
// -----------------------------------------------------------------------------
class LiveBank
{
public:
    static constexpr int kBands = 40;                 // 20 Hz → ≈ 2,1 kHz

    void prepare (double sampleRate)
    {
        fs = sampleRate;
        const double bw = 1.0 / 6.0, r = std::pow (2.0, bw);
        q = std::sqrt (r) / (r - 1.0);
        for (int b = 0; b < kBands; ++b) freq[(size_t) b] = 20.0 * std::pow (2.0, b * bw);

        // Matrice d'interaction : dB au centre de la bande i pour 1 dB demandé à la bande j
        std::vector<double> A ((size_t) (kBands * kBands)), inv ((size_t) (kBands * kBands), 0.0);
        for (int j = 0; j < kBands; ++j)
        {
            Coefs c = design (freq[(size_t) j], -6.0);
            for (int i = 0; i < kBands; ++i)
                A[(size_t) (i * kBands + j)] = responseDb (c, freq[(size_t) i]) / -6.0;
        }
        for (int i = 0; i < kBands; ++i) inv[(size_t) (i * kBands + i)] = 1.0;
        // Gauss-Jordan avec pivot partiel
        for (int col = 0; col < kBands; ++col)
        {
            int piv = col;
            for (int r2 = col + 1; r2 < kBands; ++r2)
                if (std::abs (A[(size_t) (r2 * kBands + col)]) > std::abs (A[(size_t) (piv * kBands + col)])) piv = r2;
            for (int k = 0; k < kBands; ++k)
            {
                std::swap (A[(size_t) (col * kBands + k)], A[(size_t) (piv * kBands + k)]);
                std::swap (inv[(size_t) (col * kBands + k)], inv[(size_t) (piv * kBands + k)]);
            }
            const double d = A[(size_t) (col * kBands + col)];
            for (int k = 0; k < kBands; ++k) { A[(size_t) (col * kBands + k)] /= d; inv[(size_t) (col * kBands + k)] /= d; }
            for (int r2 = 0; r2 < kBands; ++r2)
            {
                if (r2 == col) continue;
                const double f = A[(size_t) (r2 * kBands + col)];
                if (std::abs (f) < 1.0e-300) continue;
                for (int k = 0; k < kBands; ++k)
                {
                    A[(size_t) (r2 * kBands + k)] -= f * A[(size_t) (col * kBands + k)];
                    inv[(size_t) (r2 * kBands + k)] -= f * inv[(size_t) (col * kBands + k)];
                }
            }
        }
        for (size_t k = 0; k < inv.size(); ++k) invM[k] = inv[k];
        smooth = 1.0 - std::exp (-(double) kUpdate / (0.003 * fs));
        reset();
    }

    void reset()
    {
        for (auto& b : st) b = {};
        for (int b = 0; b < kBands; ++b) { gainDb[(size_t) b] = target[(size_t) b] = 0.0; coef[(size_t) b] = design (freq[(size_t) b], 0.0); }
        countdown = 0;
    }

    // Coupe visée (dB ≥ 0) lue sur l'analyse de la clé, au centre de chaque bande
    void setTarget (const SpectralDucker& sd)
    {
        std::array<double, kBands> cut {};
        for (int b = 0; b < kBands; ++b) cut[(size_t) b] = sd.cutAtHz (freq[(size_t) b]);
        for (int i = 0; i < kBands; ++i)
        {
            double g = 0.0;
            for (int j = 0; j < kBands; ++j) g -= invM[(size_t) (i * kBands + j)] * cut[(size_t) j];
            target[(size_t) i] = std::clamp (g, -36.0, 6.0);
        }
    }

    void process (float& l, float& r)
    {
        if (--countdown <= 0)
        {
            countdown = kUpdate;
            for (int b = 0; b < kBands; ++b)
            {
                const double before = gainDb[(size_t) b];
                gainDb[(size_t) b] += (target[(size_t) b] - before) * smooth;
                if (std::abs (gainDb[(size_t) b] - before) > 1.0e-4)
                    coef[(size_t) b] = design (freq[(size_t) b], gainDb[(size_t) b]);
            }
        }
        double xl = l, xr = r;
        for (int b = 0; b < kBands; ++b)
        {
            const auto& c = coef[(size_t) b];
            auto& z = st[(size_t) b];
            const double yl = c.b0 * xl + z.l1;
            z.l1 = c.b1 * xl - c.a1 * yl + z.l2;
            z.l2 = c.b2 * xl - c.a2 * yl;
            const double yr = c.b0 * xr + z.r1;
            z.r1 = c.b1 * xr - c.a1 * yr + z.r2;
            z.r2 = c.b2 * xr - c.a2 * yr;
            xl = yl; xr = yr;
        }
        l = (float) xl; r = (float) xr;
    }

private:
    struct Coefs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State { double l1 = 0, l2 = 0, r1 = 0, r2 = 0; };
    static constexpr int kUpdate = 16;

    Coefs design (double f0, double gainDbv) const   // cloche (RBJ)
    {
        const double A = std::pow (10.0, gainDbv / 40.0);
        const double w0 = 2.0 * kPi * f0 / fs, alpha = std::sin (w0) / (2.0 * q), cw = std::cos (w0);
        const double a0 = 1.0 + alpha / A;
        return { (1.0 + alpha * A) / a0, -2.0 * cw / a0, (1.0 - alpha * A) / a0, -2.0 * cw / a0, (1.0 - alpha / A) / a0 };
    }
    double responseDb (const Coefs& c, double f) const
    {
        const auto z1 = std::polar (1.0, -2.0 * kPi * f / fs), z2 = z1 * z1;
        const auto h = (c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2);
        return 20.0 * std::log10 (std::abs (h));
    }

    double fs = 44100.0, q = 8.65, smooth = 0.1;
    std::array<double, kBands> freq {}, gainDb {}, target {};
    std::array<Coefs, kBands> coef {};
    std::array<State, kBands> st {};
    std::array<double, (size_t) (kBands * kBands)> invM {};
    int countdown = 0;
};

// -----------------------------------------------------------------------------
// Moteur complet
//   Normal   : comp et shaper anticipent de 5 ms ; spectral à phase minimale avec analyse
//              anticipée (latence 2304 éch. à 44,1/48 kHz) ; suréchantillonnage IIR.
//   Linéaire : idem, spectral à phase linéaire (latence 3456 éch.) ; suréchantillonnage FIR.
//   Live     : sans anticipation ni latence ; spectral par cloches IIR ; suréchantillonnage IIR.
//   Chemin : principal → spectral → × gain du comp × gain du shaper (à la cadence
//   suréchantillonnée) → sortie. Les gains sont appliqués après le spectral pour
//   garder des attaques nettes.
// -----------------------------------------------------------------------------
class Engine
{
public:
    void prepare (double sampleRate, int maxBlockSize = 2048)
    {
        fs = sampleRate;
        maxBlock = std::max (16, maxBlockSize);
        laMax = (int) std::lround (0.005 * fs);                                   // lookahead 5 ms
        // Fenêtre d'analyse de 4096 points à 44,1/48 kHz (93 ms : sépare 50, 60 et 100 Hz),
        // blocs de 512 (11,6 ms) ; tout est proportionnel au-delà
        const int r = fs <= 50000.0 ? 1 : (fs <= 100000.0 ? 2 : 4);
        fftSize = 4096 * r;                                    // fenêtre courte : 93 ms
        const int longSize = std::min (16384 * r, 32768);      // fenêtre longue : 372 ms (170 ms à 192 kHz)
        const int specBlock = 512 * r;                         // un filtre toutes les 11,6 ms
        spec.prepare (fs, fftSize, longSize, specBlock, SpectralDucker::minimumPhase);
        specLive.prepare (fs, 2048 * r, 0, 256 * r, SpectralDucker::analysisOnly);   // Live : 46 ms, sans avance
        const int maxBase = laMax + spec.maxLatency();
        bank.prepare (fs);
        os.prepare (maxBlock, 2);
        comp.prepare (fs);
        shaper.prepare (fs, laMax);
        calDet.prepare (fs, 0);

        compDelay.prepare (maxBase);
        shaperDelay.prepare (maxBase); phaseDelay.prepare (maxBase);
        dispDryL.prepare (maxBase); dispDryR.prepare (maxBase);
        dryL.prepare (maxBase + 128); dryR.prepare (maxBase + 128);
        keyOutDelay.prepare (maxBase);

        bufL.assign ((size_t) maxBlock, 0.0f); bufR.assign ((size_t) maxBlock, 0.0f);
        bufG.assign ((size_t) maxBlock, 1.0f);
        bufDL.assign ((size_t) maxBlock, 0.0f); bufDR.assign ((size_t) maxBlock, 0.0f);
        gHigh.assign ((size_t) (maxBlock << Oversampler::kMaxStages), 1.0f);
        gRing.assign (2048, 1.0f);

        rampComp.prepare (fs, 10.0); rampSpec.prepare (fs, 10.0); rampShaper.prepare (fs, 10.0);
        modeRamp.prepare (fs, 10.0); modeRamp.snap (0.0);
        deltaRamp.prepare (fs, 10.0); deltaRamp.snap (0.0);
        scGainSm.prepare (fs, 20.0); compMixSm.prepare (fs, 20.0);

        // Tiroir : passe-bas 800 Hz (Butterworth d'ordre 4) puis un échantillon sur tfD (~3 kHz)
        tfD = std::max (1, (int) std::lround (fs / 3000.0));
        const double fd = fs / tfD;
        tfPreD  = (int) std::lround (Telemetry::kTfPreMs * 0.001 * fd);
        tfPostD = std::min ((int) std::lround (Telemetry::kTfPostMs * 0.001 * fd), Telemetry::kTf - tfPreD);
        tfRingLen = (int) std::ceil ((maxBase + 0.5 * fs) / tfD) + 64;
        tfRingOut.assign ((size_t) tfRingLen, 0.0f); tfRingDry.assign ((size_t) tfRingLen, 0.0f);
        tfRingKey.assign ((size_t) tfRingLen, 0.0f);
        for (int k = 0; k < 3; ++k)
        {
            tfLp[(size_t) (2 * k)].setLowpass (fs, 800.0, 0.5411961001461970);
            tfLp[(size_t) (2 * k + 1)].setLowpass (fs, 800.0, 1.3065629648763766);
        }

        // Télémétrie
        histSpp = std::max (1, (int) std::lround (2.0 * fs / Telemetry::kHist));
        capPre  = (int) std::lround (Telemetry::kCapPreMs * 0.001 * fs);
        capPost = (int) std::lround (Telemetry::kCapPostMs * 0.001 * fs);
        ringLen = maxBase + capPre + capPost + 64;
        keyRing.assign ((size_t) ringLen, 0.0f); resRing.assign ((size_t) ringLen, 0.0f);
        dryRing.assign ((size_t) ringLen, 0.0f); outRing.assign ((size_t) ringLen, 0.0f);
        duckQuietLen = std::max<int64_t> (1, (int64_t) std::lround (0.005 * fs));

        // Courbe par défaut
        table.assign ((size_t) CurveTable::kSize, 1.0f);
        tablePending.assign ((size_t) CurveTable::kSize, 1.0f);
        const auto pts = defaultCurve();
        renderCurve (pts, table.data(), CurveTable::kSize);
        tableSeq = 0;                       // relit la courbe publiée par l'interface, s'il y en a une

        configured = false;
        configure (1, 0);
        reset();
    }

    // Mode (0 = Live, 1 = Normal, 2 = Linéaire) et suréchantillonnage (0 = x1 … 4 = x16) : sans allocation
    void configure (int mode, int osStages)
    {
        mode = std::clamp (mode, 0, 2);
        osStages = std::clamp (osStages, 0, Oversampler::kMaxStages);
        if (configured && mode == curMode && osStages == curOs) return;
        configured = true;
        curMode = mode; curOs = osStages;
        const bool live = mode == 0;
        la = live ? 0 : laMax;
        if (! live) spec.setMode (mode == 2 ? SpectralDucker::linearPhase : SpectralDucker::minimumPhase);
        baseLatency = live ? 0 : spec.getLatency();
        gainDelay = baseLatency - la;                    // le shaper a déjà ses 5 ms d'avance
        compDelay.setDelay (baseLatency);
        shaperDelay.setDelay (gainDelay); phaseDelay.setDelay (gainDelay);
        shaper.setLookahead (la);
        os.configure (osStages, mode == 2);              // filtres FIR à phase linéaire en mode Linéaire seulement
        osLatency = (int) std::lround (os.latencyBase());
        dispDryL.setDelay (baseLatency); dispDryR.setDelay (baseLatency);
        dryL.setDelay (baseLatency + osLatency); dryR.setDelay (baseLatency + osLatency);
        keyOutDelay.setDelay (baseLatency);
        const int F = os.getFactor();
        gDelay = std::max (0, (int) std::lround (os.upDelayHigh()) - (F - 1));
        spec.tel = live ? nullptr : &tel;
        specLive.tel = live ? &tel : nullptr;
        softReset();
    }

    void reset()
    {
        softReset();
        comp.reset(); shaper.reset();
        now = 0; ringPos = 0; histCount = 0; histGrMax = 0.0; histKeyMax = 0.0;
        lastTrigSeen = 0; pendingCount = 0;
        freePpq = 0.0; cycCol = -1; resetCycAcc();
        inDuck = false; duckLen = 0; duckQuiet = 0; duckMax = 0.0;
        tfPendingCount = 0;
        calOn = false; resetCalib();
        tel.clear();
    }

    // Aligne les rampes et lissages sur les paramètres (évite un fondu au démarrage)
    void snapToParams (const Params& p)
    {
        configure (p.mode, p.osStages);
        rampComp.snap (p.compOn && ! p.bypassAll ? 1.0 : 0.0);
        rampSpec.snap (p.spectralOn && ! p.bypassAll ? 1.0 : 0.0);
        rampShaper.snap (p.shaperOn && ! p.bypassAll ? 1.0 : 0.0);
        scGainSm.snap (dbToLin (p.scGainDb));
        compMixSm.snap (p.compMix);
        modeRamp.snap (p.shMode == 1 ? 1.0 : 0.0);
        deltaRamp.snap (p.delta ? 1.0 : 0.0);
    }

    int getLatencySamples() const { return baseLatency + osLatency; }
    int getLookaheadSamples() const { return la; }
    int getFftSize() const { return fftSize; }
    int getShaperTriggerCount() const { return shaper.triggerCount; }
    const TransientShaper& getShaper() const { return shaper; }
    const Telemetry& getTelemetry() const { return tel; }
    Telemetry& getTelemetry() { return tel; }

    // Courbe dessinée : écrite par l'interface, lue ici au début de chaque bloc
    CurveTable curve;

    // Traitement : in/out peuvent être les mêmes tampons. inR/outR peuvent être nuls (mono),
    // scL/scR peuvent être nuls (pas de sidechain → le comp et le spectral ne baissent rien).
    void process (const float* inL, const float* inR, const float* scL, const float* scR,
                  float* outL, float* outR, int numSamples, const Params& p, const HostClock* clock = nullptr)
    {
        configure (p.mode, p.osStages);
        if (curve.read (tablePending.data(), tableSeq)) std::swap (table, tablePending);
        for (int done = 0; done < numSamples;)
        {
            const int n = std::min (maxBlock, numSamples - done);
            processChunk (inL + done, inR != nullptr ? inR + done : nullptr,
                          scL != nullptr ? scL + done : nullptr, scR != nullptr ? scR + done : nullptr,
                          outL + done, outR != nullptr ? outR + done : nullptr, n, p, clock);
            done += n;
        }
    }

private:
    static constexpr double kRateQn[5] = { 0.125, 0.25, 0.5, 1.0, 2.0 };   // 1/32 … 1/2 (5 = 1 mesure)

    void softReset()
    {
        compDelay.reset();
        shaperDelay.reset(); phaseDelay.reset(); dispDryL.reset(); dispDryR.reset();
        dryL.reset(); dryR.reset(); keyOutDelay.reset();
        spec.reset(); specLive.reset(); bank.reset(); os.reset();
        std::fill (gRing.begin(), gRing.end(), 1.0f);
        gRingPos = 0; prevG = 1.0f;
        std::fill (keyRing.begin(), keyRing.end(), 0.0f); std::fill (resRing.begin(), resRing.end(), 0.0f);
        std::fill (dryRing.begin(), dryRing.end(), 0.0f); std::fill (outRing.begin(), outRing.end(), 0.0f);
        std::fill (tfRingOut.begin(), tfRingOut.end(), 0.0f); std::fill (tfRingDry.begin(), tfRingDry.end(), 0.0f);
        std::fill (tfRingKey.begin(), tfRingKey.end(), 0.0f);
        for (auto& b : tfLp) b.reset();
        tfPhase = 0; tfPos = 0; tfLastT = 0; tfPendingCount = 0;
    }

    void processChunk (const float* inL, const float* inR, const float* scL, const float* scR,
                       float* outL, float* outR, int numSamples, const Params& p, const HostClock* clock)
    {
        rampComp.setTarget (p.compOn && ! p.bypassAll ? 1.0 : 0.0);
        rampSpec.setTarget (p.spectralOn && ! p.bypassAll ? 1.0 : 0.0);
        rampShaper.setTarget (p.shaperOn && ! p.bypassAll ? 1.0 : 0.0);
        modeRamp.setTarget (p.shMode == 1 ? 1.0 : 0.0);
        deltaRamp.setTarget (p.delta ? 1.0 : 0.0);
        const bool disp = tel.displayWanted.load (std::memory_order_relaxed);
        const bool calWanted = tel.calibWanted.load (std::memory_order_relaxed);
        if (calWanted != calOn)
        {
            calOn = calWanted;
            resetCalib();
            calDet.reset();
            calDet.setNow (now);          // même horloge que le détecteur de la clé
        }
        const double scTarget = dbToLin (std::clamp ((double) p.scGainDb, -24.0, 24.0));
        const double mixTarget = std::clamp ((double) p.compMix, 0.0, 1.0);
        const double thr = std::clamp ((double) p.compThresholdDb, -60.0, 0.0);
        const double hpfHz = std::clamp ((double) p.compScHpfHz, 20.0, 500.0);
        const double depth = std::clamp ((double) p.shDepth, 0.0, 1.0);

        // Horloge : transport de l'hôte en lecture, sinon horloge interne au dernier tempo connu
        HostClock clk;
        if (clock != nullptr) clk = *clock;
        if (clk.bpm > 20.0 && clk.bpm < 999.0) lastBpm = clk.bpm;
        const double bpmNow = lastBpm;
        const double spb = 60.0 * fs / bpmNow;
        const double qnPerBar = std::max (1.0, clk.numerator * 4.0 / std::max (1, clk.denominator));
        const bool hostRunning = clk.valid && clk.playing;
        const double ppq0 = hostRunning ? clk.ppq : freePpq;
        freePpq = ppq0 + numSamples / spb;
        const int rate = std::clamp (p.shRate, 0, 5);
        const double cycleQn = rate == 5 ? qnPerBar : kRateQn[rate];
        const double lengthSamples = cycleQn * spb;
        const double offQn = (double) p.shOffsetMs * 0.001 * fs / spb;
        const float* tbl = table.data();
        const int tn = (int) table.size();

        double blockKeyPeak = 0.0, blockMainPeak = 0.0, blockCompGr = 0.0, blockShMin = 1.0;

        for (int i = 0; i < numSamples; ++i)
        {
            const float xl = inL[i];
            const float xr = inR != nullptr ? inR[i] : xl;
            double key = 0.0;
            if (scL != nullptr)
                key = scR != nullptr ? 0.5 * ((double) scL[i] + (double) scR[i]) : (double) scL[i];
            key *= scGainSm.next (scTarget);

            // Module 1 — comp : gain aligné sur la sortie du spectral (pas d'anticipation)
            const double grDb = comp.process (key, thr, hpfHz);
            const double mix  = compMixSm.next (mixTarget);
            const double gc   = 1.0 - mix + mix * dbToLin (-grDb);
            const double gcD  = compDelay.process ((float) gc);
            const double ec   = rampComp.next();
            const double gComp = 1.0 - ec * (1.0 - gcD);

            // Module 3 — shaper : Audio (déclenché par le kick) ou Synchro (tempo)
            const double gsAudio = shaper.process (key, p, tbl, tn, lengthSamples);
            double ph = shaper.phase;
            const double m = modeRamp.next();
            double gs = gsAudio;
            if (m > 0.0 || p.shMode == 1)
            {
                // ce gain s'appliquera au signal d'entrée de l'instant i - la
                const double cyc = (ppq0 + (i - la) / spb - offQn) / cycleQn;
                const double q = cyc - std::floor (cyc);
                const double gsSync = TransientShaper::tableAt (tbl, tn, q);
                gs = gsAudio + m * (gsSync - gsAudio);
                if (p.shMode == 1) ph = q;
            }
            gs = 1.0 - depth * (1.0 - gs);
            const double gsD = shaperDelay.process ((float) gs);
            const double phD = phaseDelay.process ((float) ph);
            const double gSh = 1.0 - rampShaper.next() * (1.0 - gsD);

            // Module 2 — spectral
            float yl = 0.0f, yr = 0.0f;
            const double es = rampSpec.next();
            if (curMode > 0)
                spec.processSample (xl, xr, (float) key, yl, yr, p, es);
            else
            {
                if (specLive.analyzeSample (xl, xr, (float) key, p, es))
                    bank.setTarget (specLive);
                yl = xl; yr = xr;
                bank.process (yl, yr);
            }
            bufL[(size_t) i] = yl;
            bufR[(size_t) i] = yr;
            bufG[(size_t) i] = (float) (gComp * gSh);
            bufDL[(size_t) i] = dryL.process (xl);       // lu ici : l'entrée peut être écrasée par la sortie
            bufDR[(size_t) i] = dryR.process (xr);

            // --- Affichage (cadence de base, aligné sur la sortie avant suréchantillonnage)
            const float res = (float) (0.5 * (yl + yr) * gComp);          // entrée du shaper
            const float outDisp = (float) (res * gSh);
            const float keyOut = keyOutDelay.process ((float) key);
            const float dd = 0.5f * (dispDryL.process (xl) + dispDryR.process (xr));
            keyRing[(size_t) ringPos] = (float) key;
            resRing[(size_t) ringPos] = res;
            dryRing[(size_t) ringPos] = dd;
            outRing[(size_t) ringPos] = outDisp;
            if (++ringPos >= ringLen) ringPos = 0;

            if (disp)
            {
                const double tfo = tfLp[1].process (tfLp[0].process (outDisp));
                const double tfd = tfLp[3].process (tfLp[2].process (dd));
                const double tfk = tfLp[5].process (tfLp[4].process (keyOut));
                if (++tfPhase >= tfD)
                {
                    tfPhase = 0;
                    const auto q = (size_t) tfPos;
                    tfRingOut[q] = (float) tfo; tfRingDry[q] = (float) tfd; tfRingKey[q] = (float) tfk;
                    tfLastT = now;
                    if (++tfPos >= tfRingLen) tfPos = 0;
                }
            }

            // Test de calage : les attaques de l'entrée principale (une copie du kick sur la piste)
            if (calOn)
            {
                calDet.process (0.5 * ((double) xl + (double) xr), p, tbl, tn, lengthSamples);
                if (calDet.triggerCount != calMainSeen)
                {
                    calMainSeen = calDet.triggerCount;
                    calibAdd (false, calDet.recentOnsets[(size_t) ((calMainSeen - 1) % (int) calDet.recentOnsets.size())]);
                    tel.calibMainHits.fetch_add (1, std::memory_order_relaxed);
                }
            }

            // Oscilloscope du cycle de la courbe
            if (phD >= 0.0 && phD < 1.0)
            {
                const int col = std::clamp ((int) (phD * Telemetry::kCyc), 0, Telemetry::kCyc - 1);
                if (col != cycCol)
                {
                    if (cycCol >= 0) publishCycColumn();
                    if (col < cycCol || cycCol < 0) tel.cycCount.fetch_add (1, std::memory_order_relaxed);
                    cycCol = col;
                    resetCycAcc();
                }
                aKeyMin = std::min (aKeyMin, keyOut); aKeyMax = std::max (aKeyMax, keyOut);
                aInMin = std::min (aInMin, res);      aInMax = std::max (aInMax, res);
                aOutMin = std::min (aOutMin, outDisp); aOutMax = std::max (aOutMax, outDisp);
                cycPhaseNow = (float) phD;
            }
            else if (cycCol >= 0)
            {
                publishCycColumn();
                cycCol = -1;
                cycPhaseNow = -1.0f;
            }

            // Historique du comp
            const double grDisp = -linToDb (1.0 - ec * (1.0 - gc));
            histGrMax  = std::max (histGrMax, grDisp);
            histKeyMax = std::max (histKeyMax, std::abs (key));
            if (++histCount >= histSpp)
            {
                const int w = tel.histWrite.load (std::memory_order_relaxed);
                tel.histGrDb[(size_t) w].store ((float) histGrMax, std::memory_order_relaxed);
                tel.histKeyDb[(size_t) w].store ((float) linToDb (histKeyMax), std::memory_order_relaxed);
                tel.histWrite.store ((w + 1) % Telemetry::kHist, std::memory_order_release);
                histCount = 0; histGrMax = 0.0; histKeyMax = 0.0;
            }
            trackDuck (grDisp);
            blockKeyPeak = std::max (blockKeyPeak, std::abs (key));
            blockMainPeak = std::max (blockMainPeak, (double) std::max (std::abs (xl), std::abs (xr)));
            blockCompGr  = std::max (blockCompGr, grDisp);
            blockShMin   = std::min (blockShMin, gSh);

            if (shaper.triggerCount != lastTrigSeen)
            {
                lastTrigSeen = shaper.triggerCount;
                const int64_t onset = shaper.recentOnsets[(size_t) ((lastTrigSeen - 1) % (int) shaper.recentOnsets.size())];
                if (pendingCount < kMaxPending) pendingOnsets[(size_t) pendingCount++] = onset;
                if (disp && tfPendingCount < kMaxPending) tfPendingOnsets[(size_t) tfPendingCount++] = onset;
                if (calOn) calibAdd (true, onset);
                tel.triggers.store (lastTrigSeen, std::memory_order_relaxed);
            }
            if (tfPendingCount > 0 && now >= tfPendingOnsets[0] + baseLatency + (int64_t) (tfPostD + 1) * tfD)
            {
                captureTf (tfPendingOnsets[0]);
                for (int k = 1; k < tfPendingCount; ++k) tfPendingOnsets[(size_t) (k - 1)] = tfPendingOnsets[(size_t) k];
                --tfPendingCount;
            }
            if (pendingCount > 0 && now >= pendingOnsets[0] + baseLatency + capPost)
            {
                capture (pendingOnsets[0]);
                for (int k = 1; k < pendingCount; ++k) pendingOnsets[(size_t) (k - 1)] = pendingOnsets[(size_t) k];
                --pendingCount;
            }
            ++now;
        }

        // --- Étage de gain (comp × shaper), suréchantillonné si demandé
        const int F = os.getFactor();
        const int numCh = outR != nullptr ? 2 : 1;
        if (F == 1)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                const float g = bufG[(size_t) i];
                outL[i] = bufL[(size_t) i] * g;
                if (outR != nullptr) outR[i] = bufR[(size_t) i] * g;
            }
        }
        else
        {
            os.up (0, bufL.data(), numSamples);
            if (numCh > 1) os.up (1, bufR.data(), numSamples);
            // gain interpolé à la cadence haute, retardé comme le signal monté
            const int ringN = (int) gRing.size();
            for (int i = 0; i < numSamples; ++i)
            {
                const float g1 = bufG[(size_t) i];
                for (int j = 0; j < F; ++j)
                {
                    const float gi = prevG + (g1 - prevG) * (float) (j + 1) / (float) F;
                    gRing[(size_t) gRingPos] = gi;
                    int rd = gRingPos - gDelay;
                    if (rd < 0) rd += ringN;
                    gHigh[(size_t) (i * F + j)] = gRing[(size_t) rd];
                    if (++gRingPos >= ringN) gRingPos = 0;
                }
                prevG = g1;
            }
            for (int ch = 0; ch < numCh; ++ch)
            {
                float* h = os.high (ch);
                for (int k = 0; k < numSamples * F; ++k) h[k] *= gHigh[(size_t) k];
            }
            os.down (0, outL, numSamples);
            if (numCh > 1) os.down (1, outR, numSamples);
        }

        // Delta : sec aligné sur la sortie − sortie = ce qui est retiré (fondu de 10 ms à l'allumage)
        if (p.delta || deltaRamp.current() > 0.0)
            for (int i = 0; i < numSamples; ++i)
            {
                const float dm = (float) deltaRamp.next();
                outL[i] += dm * (bufDL[(size_t) i] - 2.0f * outL[i]);
                if (outR != nullptr) outR[i] += dm * (bufDR[(size_t) i] - 2.0f * outR[i]);
            }

        if (blockKeyPeak > tel.keyPeak.load (std::memory_order_relaxed))
            tel.keyPeak.store ((float) blockKeyPeak, std::memory_order_relaxed);
        if (blockMainPeak > tel.mainPeak.load (std::memory_order_relaxed))
            tel.mainPeak.store ((float) blockMainPeak, std::memory_order_relaxed);
        if (blockCompGr > tel.compGrPeakDb.load (std::memory_order_relaxed))
            tel.compGrPeakDb.store ((float) blockCompGr, std::memory_order_relaxed);
        if (blockShMin < tel.shaperMinGain.load (std::memory_order_relaxed))
            tel.shaperMinGain.store ((float) blockShMin, std::memory_order_relaxed);
        tel.compDuckNowMs.store (inDuck ? (float) (1000.0 * duckLen / fs) : 0.0f, std::memory_order_relaxed);
        tel.cycPhase.store (cycPhaseNow, std::memory_order_relaxed);
        tel.cycLenMs.store ((float) (1000.0 * lengthSamples / fs), std::memory_order_relaxed);
        tel.bpm.store ((float) bpmNow, std::memory_order_relaxed);
        tel.hostPlaying.store (hostRunning ? 1 : 0, std::memory_order_relaxed);
    }

    // Durée de chaque baisse du comp : commence au-delà de 3 dB, finit quand la basse
    // est revenue (moins de 1 dB pendant 5 ms)
    void trackDuck (double grDisp)
    {
        if (grDisp >= 3.0)
        {
            if (! inDuck) { inDuck = true; duckLen = 0; duckMax = 0.0; }
            duckQuiet = 0;
        }
        if (! inDuck) return;
        ++duckLen;
        duckMax = std::max (duckMax, grDisp);
        if (grDisp < 1.0)
        {
            if (++duckQuiet >= duckQuietLen)
            {
                inDuck = false;
                tel.compDuckMs.store ((float) (1000.0 * (duckLen - duckQuiet) / fs), std::memory_order_relaxed);
                tel.compDuckDb.store ((float) duckMax, std::memory_order_relaxed);
                tel.compDucks.fetch_add (1, std::memory_order_relaxed);
            }
        }
        else duckQuiet = 0;
    }

    void resetCycAcc()
    {
        aKeyMin = aKeyMax = aInMin = aInMax = aOutMin = aOutMax = 0.0f;
    }

    void publishCycColumn()
    {
        const auto c = (size_t) cycCol;
        tel.cycKeyMin[c].store (aKeyMin, std::memory_order_relaxed); tel.cycKeyMax[c].store (aKeyMax, std::memory_order_relaxed);
        tel.cycInMin[c].store (aInMin, std::memory_order_relaxed);   tel.cycInMax[c].store (aInMax, std::memory_order_relaxed);
        tel.cycOutMin[c].store (aOutMin, std::memory_order_relaxed); tel.cycOutMax[c].store (aOutMax, std::memory_order_relaxed);
    }

    // Copie la clé et le reste de basse de -5 à +100 ms autour d'une attaque (en temps de sortie)
    void capture (int64_t onset)
    {
        const int len = capPre + capPost;
        auto at = [this] (const std::vector<float>& ring, int64_t t)
        {
            const int64_t age = now - t;
            if (age < 0 || age >= ringLen) return 0.0f;
            int idx = ringPos - 1 - (int) age;
            while (idx < 0) idx += ringLen;
            return ring[(size_t) idx];
        };
        const int64_t keyStart = onset - capPre;
        const int64_t resStart = onset + baseLatency - capPre;
        for (int b = 0; b < Telemetry::kCap; ++b)
        {
            const int s0 = (int) ((int64_t) b * len / Telemetry::kCap);
            const int s1 = std::max (s0 + 1, (int) ((int64_t) (b + 1) * len / Telemetry::kCap));
            float kmin = 0.0f, kmax = 0.0f, rmin = 0.0f, rmax = 0.0f;
            for (int s = s0; s < s1; ++s)
            {
                const float k = at (keyRing, keyStart + s);
                kmin = std::min (kmin, k); kmax = std::max (kmax, k);
                const float r = at (resRing, resStart + s);
                rmin = std::min (rmin, r); rmax = std::max (rmax, r);
            }
            tel.capKeyMin[(size_t) b].store (kmin, std::memory_order_relaxed);
            tel.capKeyMax[(size_t) b].store (kmax, std::memory_order_relaxed);
            tel.capResMin[(size_t) b].store (rmin, std::memory_order_relaxed);
            tel.capResMax[(size_t) b].store (rmax, std::memory_order_relaxed);
        }

        // Baisse moyenne totale sur 0 → 50 ms après l'attaque (sortie / signal sec aligné)
        const int n50 = std::min (capPost, (int) std::lround (0.050 * fs));
        double sumDry = 0.0, sumOut = 0.0;
        for (int s = 0; s < n50; ++s)
        {
            const double d = at (dryRing, resStart + capPre + s);
            const double o = at (outRing, resStart + capPre + s);
            sumDry += d * d;
            sumOut += o * o;
        }
        const double avg = sumDry > 1.0e-12 ? 10.0 * std::log10 (std::max (sumOut, 1.0e-20) / sumDry) : 0.0;
        tel.capAvgDb.store ((float) std::max (-60.0, avg), std::memory_order_relaxed);

        // Gain de comp + spectral tranche par tranche (1 ms) : montre où la basse passe encore.
        // Énergies sur ± 3 ms autour de chaque tranche : le filtre spectral (phase minimale) décale
        // un peu la phase des graves, une tranche de 1 ms seule donnerait un rapport trompeur.
        for (int j = 0; j < Telemetry::kSlices; ++j)
        {
            const int s0 = std::max (0, (int) std::lround ((j - 3) * 0.001 * fs));
            const int s1 = std::min (len, (int) std::lround ((j + 4) * 0.001 * fs));
            double ed = 0.0, er = 0.0;
            for (int s = s0; s < s1; ++s)
            {
                const double d = at (dryRing, resStart + s);
                const double r = at (resRing, resStart + s);
                ed += d * d;
                er += r * r;
            }
            const double g = ed > 1.0e-10 ? 10.0 * std::log10 (std::max (er, 1.0e-20) / ed) : 0.0;
            tel.capChainGainDb[(size_t) j].store ((float) std::clamp (g, -60.0, 12.0), std::memory_order_relaxed);
        }
        tel.capCount.fetch_add (1, std::memory_order_release);
    }

    // Tiroir : copie la sortie, la basse sèche et la clé de -90 à +290 ms autour d'une attaque (temps de sortie)
    void captureTf (int64_t onset)
    {
        const int64_t t0 = onset + baseLatency;
        const int n = tfPreD + tfPostD;
        for (int j = 0; j < n; ++j)
        {
            const int64_t back = tfLastT - (t0 + (int64_t) (j - tfPreD) * tfD);
            float o = 0.0f, d = 0.0f, k = 0.0f;
            if (back >= 0)
            {
                const int64_t kk = (back + tfD / 2) / tfD;
                if (kk < tfRingLen)
                {
                    int idx = tfPos - 1 - (int) kk;
                    while (idx < 0) idx += tfRingLen;
                    o = tfRingOut[(size_t) idx]; d = tfRingDry[(size_t) idx]; k = tfRingKey[(size_t) idx];
                }
            }
            tel.tfOut[(size_t) j].store (o, std::memory_order_relaxed);
            tel.tfDry[(size_t) j].store (d, std::memory_order_relaxed);
            tel.tfKey[(size_t) j].store (k, std::memory_order_relaxed);
        }
        tel.tfLen.store (n, std::memory_order_relaxed);
        tel.tfPre.store (tfPreD, std::memory_order_relaxed);
        tel.tfRate.store ((float) (fs / tfD), std::memory_order_relaxed);
        tel.tfCount.fetch_add (1, std::memory_order_release);
    }

    // Test de calage : apparie chaque attaque de la clé avec celle de l'entrée principale la plus proche
    // (± 30 ms), puis publie l'écart médian des 16 dernières paires
    struct CalOnsets { std::array<int64_t, 8> t {}; std::array<char, 8> used {}; int n = 0, pos = 0; };

    void resetCalib()
    {
        calKey = {}; calMain = {};
        calOffN = 0; calOffPos = 0; calMatched = 0;
        calMainSeen = calDet.triggerCount;
        tel.calibOffsetMs.store (0.0f, std::memory_order_relaxed);
        tel.calibSpreadMs.store (0.0f, std::memory_order_relaxed);
        tel.calibMatches.store (0, std::memory_order_relaxed);
        tel.calibMainHits.store (0, std::memory_order_relaxed);
    }

    void calibAdd (bool isKey, int64_t t)
    {
        auto& mine  = isKey ? calKey : calMain;
        auto& other = isKey ? calMain : calKey;
        const int64_t win = (int64_t) std::lround (0.030 * fs);
        int best = -1;
        int64_t bestD = win + 1;
        for (int j = 0; j < other.n; ++j)
            if (! other.used[(size_t) j])
            {
                const int64_t d = std::abs (t - other.t[(size_t) j]);
                if (d < bestD) { bestD = d; best = j; }
            }
        if (best < 0)
        {
            mine.t[(size_t) mine.pos] = t; mine.used[(size_t) mine.pos] = 0;
            mine.pos = (mine.pos + 1) % (int) mine.t.size();
            mine.n = std::min (mine.n + 1, (int) mine.t.size());
            return;
        }
        other.used[(size_t) best] = 1;
        const int64_t keyT  = isKey ? t : other.t[(size_t) best];
        const int64_t mainT = isKey ? other.t[(size_t) best] : t;
        calOff[(size_t) calOffPos] = (float) (1000.0 * (double) (keyT - mainT) / fs);
        calOffPos = (calOffPos + 1) % (int) calOff.size();
        calOffN = std::min (calOffN + 1, (int) calOff.size());
        ++calMatched;

        std::array<float, 16> v {};
        for (int j = 0; j < calOffN; ++j) v[(size_t) j] = calOff[(size_t) j];
        std::sort (v.begin(), v.begin() + calOffN);
        const float med = (calOffN % 2 == 1) ? v[(size_t) (calOffN / 2)]
                                             : 0.5f * (v[(size_t) (calOffN / 2 - 1)] + v[(size_t) (calOffN / 2)]);
        std::array<float, 16> dev {};
        for (int j = 0; j < calOffN; ++j) dev[(size_t) j] = std::abs (v[(size_t) j] - med);
        std::sort (dev.begin(), dev.begin() + calOffN);
        tel.calibOffsetMs.store (med, std::memory_order_relaxed);
        tel.calibSpreadMs.store (dev[(size_t) (calOffN / 2)], std::memory_order_relaxed);
        tel.calibMatches.store (calMatched, std::memory_order_relaxed);
    }

    static constexpr int kMaxPending = 8;

    double fs = 44100.0;
    int maxBlock = 2048, laMax = 0, la = 0, fftSize = 4096, gainDelay = 0, baseLatency = 0, osLatency = 0;
    int curMode = 1, curOs = 0, gDelay = 0, gRingPos = 0;
    bool configured = false;
    float prevG = 1.0f;
    DelayLine compDelay, shaperDelay, phaseDelay,
              dispDryL, dispDryR, dryL, dryR, keyOutDelay;
    SidechainComp comp;
    TransientShaper shaper, calDet;
    SpectralDucker spec, specLive;
    LiveBank bank;
    Oversampler os;
    Ramp rampComp, rampSpec, rampShaper, modeRamp, deltaRamp;
    Smoother scGainSm, compMixSm;
    std::vector<float> bufL, bufR, bufG, bufDL, bufDR, gHigh, gRing, table, tablePending;
    uint32_t tableSeq = 0;

    Telemetry tel;
    std::vector<float> keyRing, resRing, dryRing, outRing;
    int ringLen = 1, ringPos = 0, histSpp = 1, histCount = 0, capPre = 0, capPost = 0;
    double histGrMax = 0.0, histKeyMax = 0.0;
    int64_t now = 0;
    int lastTrigSeen = 0, pendingCount = 0;
    std::array<int64_t, kMaxPending> pendingOnsets {};

    // Tiroir (spectrogramme autour du kick)
    std::array<Biquad, 6> tfLp {};
    std::vector<float> tfRingOut, tfRingDry, tfRingKey;
    int tfD = 15, tfPreD = 0, tfPostD = 0, tfRingLen = 1, tfPhase = 0, tfPos = 0, tfPendingCount = 0;
    int64_t tfLastT = 0;
    std::array<int64_t, kMaxPending> tfPendingOnsets {};

    // Test de calage
    bool calOn = false;
    CalOnsets calKey, calMain;
    std::array<float, 16> calOff {};
    int calOffN = 0, calOffPos = 0, calMatched = 0, calMainSeen = 0;

    double freePpq = 0.0, lastBpm = 120.0;
    int cycCol = -1;
    float cycPhaseNow = -1.0f;
    float aKeyMin = 0, aKeyMax = 0, aInMin = 0, aInMax = 0, aOutMin = 0, aOutMax = 0;
    bool inDuck = false;
    int64_t duckLen = 0, duckQuiet = 0, duckQuietLen = 220;
    double duckMax = 0.0;
};

} // namespace triduck
