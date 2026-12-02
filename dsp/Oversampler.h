#pragma once
// =============================================================================
// Duduck — suréchantillonnage x1 à x16 par étages demi-bande (sans JUCE).
//   Phase linéaire : FIR demi-bande à fenêtre de Kaiser (≥ 90 dB de réjection).
//   Phase minimale : IIR demi-bande polyphase à passe-tout, conception elliptique
//                    (≥ 100 dB de réjection, latence de quelques échantillons).
// Toute la mémoire est allouée dans prepare() ; configure() ne fait qu'aiguiller.
// =============================================================================
#include <vector>
#include <array>
#include <cmath>
#include <complex>
#include <algorithm>

namespace triduck
{

class Oversampler
{
public:
    static constexpr int kMaxStages = 4;      // x16
    static constexpr double kPi = 3.14159265358979323846;

    void prepare (int maxBlockSize, int numChannels = 2)
    {
        maxBlock = std::max (1, maxBlockSize);
        channels = std::max (1, numChannels);
        // FIR : nombre de coefficients (4m+3) et beta de Kaiser par étage
        static constexpr int    firTaps[kMaxStages] = { 127, 35, 19, 19 };
        static constexpr double firBeta[kMaxStages] = { 9.0, 9.0, 8.5, 8.5 };
        // IIR : nombre de coefficients et bande de transition normalisée par étage
        static constexpr int    iirCoefs[kMaxStages] = { 10, 4, 3, 2 };
        static constexpr double iirTrans[kMaxStages] = { 0.035, 0.2, 0.32, 0.4 };

        for (int s = 0; s < kMaxStages; ++s)
        {
            fir[(size_t) s].design (firTaps[s], firBeta[s], channels);
            iir[(size_t) s].design (iirCoefs[s], iirTrans[s], channels);
        }
        for (int s = 0; s <= kMaxStages; ++s)
            buf[(size_t) s].assign ((size_t) channels, std::vector<float> ((size_t) (maxBlock << s), 0.0f));
        fracHist.assign ((size_t) channels, std::vector<float> (64, 0.0f));
        configure (0, true);
        reset();
    }

    void configure (int numStages, bool linear)
    {
        stages = std::clamp (numStages, 0, kMaxStages);
        linearPhase = linear;
        // Phase linéaire : la latence totale a une partie fractionnaire (1/2, 1/4, 1/8 d'échantillon)
        // qui vaut un nombre entier d'échantillons à la cadence haute : on la complète pour tomber juste.
        fracHigh = 0;
        if (linearPhase && stages > 0)
        {
            const double L = rawLatencyBase();
            fracHigh = (int) std::lround ((std::ceil (L - 1.0e-9) - L) * (double) (1 << stages));
        }
    }

    void reset()
    {
        for (auto& f : fir) f.reset();
        for (auto& f : iir) f.reset();
        for (auto& h : fracHist) std::fill (h.begin(), h.end(), 0.0f);
        fracPos = { 0, 0 };
    }

    int getStages() const   { return stages; }
    int getFactor() const   { return 1 << stages; }
    bool isLinear() const   { return linearPhase; }

    // Retard de la montée seule, en échantillons à la cadence haute
    double upDelayHigh() const
    {
        double d = 0.0;
        for (int s = 0; s < stages; ++s)
            d += stageDelay (s) * (double) (1 << (stages - 1 - s));
        return d;
    }

    // Latence totale montée + descente, en échantillons de base (entière en phase linéaire)
    double latencyBase() const { return rawLatencyBase() + (double) fracHigh / (double) (1 << stages); }

    // Monte n échantillons du canal ch ; le résultat est dans high (ch), n × facteur échantillons
    void up (int ch, const float* in, int n)
    {
        std::copy (in, in + n, buf[0][(size_t) ch].begin());
        int len = n;
        for (int s = 0; s < stages; ++s)
        {
            const float* src = buf[(size_t) s][(size_t) ch].data();
            float* dst = buf[(size_t) s + 1][(size_t) ch].data();
            if (linearPhase) fir[(size_t) s].up (ch, src, dst, len);
            else             iir[(size_t) s].up (ch, src, dst, len);
            len *= 2;
        }
    }

    float* high (int ch) { return buf[(size_t) stages][(size_t) ch].data(); }

    // Redescend la cadence haute du canal ch vers n échantillons de base
    void down (int ch, float* out, int n)
    {
        int len = n << stages;
        if (fracHigh > 0)   // complément de latence (quelques échantillons à la cadence haute)
        {
            auto& hist = fracHist[(size_t) ch];
            float* h = buf[(size_t) stages][(size_t) ch].data();
            for (int k = 0; k < len; ++k)
            {
                const float v = h[k];
                h[k] = hist[(size_t) (fracPos[(size_t) ch] + 64 - fracHigh) % 64];
                hist[(size_t) fracPos[(size_t) ch]] = v;
                fracPos[(size_t) ch] = (fracPos[(size_t) ch] + 1) % 64;
            }
        }
        for (int s = stages - 1; s >= 0; --s)
        {
            const float* src = buf[(size_t) s + 1][(size_t) ch].data();
            float* dst = buf[(size_t) s][(size_t) ch].data();
            if (linearPhase) fir[(size_t) s].down (ch, src, dst, len / 2);
            else             iir[(size_t) s].down (ch, src, dst, len / 2);
            len /= 2;
        }
        std::copy (buf[0][(size_t) ch].begin(), buf[0][(size_t) ch].begin() + n, out);
    }

private:
    double rawLatencyBase() const
    {
        double d = 0.0;
        for (int s = 0; s < stages; ++s)
            d += 2.0 * stageDelay (s) / (double) (2 << s);
        return d;
    }

    // Retard (temps de groupe dans le grave) d'un filtre de l'étage s, à la cadence haute de l'étage
    double stageDelay (int s) const { return linearPhase ? (double) fir[(size_t) s].c : iir[(size_t) s].groupDelay; }

    // ------------------------------------------------------------------ FIR demi-bande
    struct Fir
    {
        std::vector<double> h, evenTaps;
        int N = 0, c = 0, m = 0;
        std::vector<std::vector<double>> upHist, downHist;   // par canal
        std::vector<int> upPos, downPos;

        static double besselI0 (double x)
        {
            double sum = 1.0, term = 1.0;
            for (int k = 1; k < 64; ++k)
            {
                term *= (x / (2.0 * k)) * (x / (2.0 * k));
                sum += term;
                if (term < 1.0e-14 * sum) break;
            }
            return sum;
        }

        void design (int taps, double beta, int chans)
        {
            N = taps; c = (N - 1) / 2; m = (c - 1) / 2;
            h.assign ((size_t) N, 0.0);
            const double i0b = besselI0 (beta);
            double sum = 0.0;
            for (int n = 0; n < N; ++n)
            {
                const double k = n - c;
                const double sinc = n == c ? 1.0 : std::sin (kPi * 0.5 * k) / (kPi * 0.5 * k);
                const double r = (double) k / c;
                const double w = besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / i0b;
                h[(size_t) n] = 0.5 * sinc * w;
                sum += h[(size_t) n];
            }
            for (auto& v : h) v /= sum;
            h[(size_t) c] = 0.5;                       // demi-bande exacte
            evenTaps.clear();
            for (int n = 0; n < N; n += 2) evenTaps.push_back (h[(size_t) n]);
            upHist.assign ((size_t) chans, std::vector<double> (evenTaps.size(), 0.0));
            downHist.assign ((size_t) chans, std::vector<double> ((size_t) N, 0.0));
            upPos.assign ((size_t) chans, 0);
            downPos.assign ((size_t) chans, 0);
        }

        void reset()
        {
            for (auto& v : upHist) std::fill (v.begin(), v.end(), 0.0);
            for (auto& v : downHist) std::fill (v.begin(), v.end(), 0.0);
            std::fill (upPos.begin(), upPos.end(), 0);
            std::fill (downPos.begin(), downPos.end(), 0);
        }

        // y[2k] = 2 Σ h[2i] x[k-i] ; y[2k+1] = x[k-m]
        void up (int ch, const float* in, float* out, int n)
        {
            auto& hist = upHist[(size_t) ch];
            int& pos = upPos[(size_t) ch];
            const int L = (int) hist.size();
            for (int k = 0; k < n; ++k)
            {
                hist[(size_t) pos] = in[k];
                double acc = 0.0;
                int idx = pos;
                for (int i = 0; i < L; ++i)
                {
                    acc += evenTaps[(size_t) i] * hist[(size_t) idx];
                    if (--idx < 0) idx += L;
                }
                int mi = pos - m;
                if (mi < 0) mi += L;
                out[2 * k]     = (float) (2.0 * acc);
                out[2 * k + 1] = (float) hist[(size_t) mi];
                if (++pos >= L) pos = 0;
            }
        }

        // y[k] = Σ h[j] v[2k - j] (taps pairs + centre), calculé après chaque échantillon pair
        void down (int ch, const float* in, float* out, int n)
        {
            auto& hist = downHist[(size_t) ch];
            int& pos = downPos[(size_t) ch];
            for (int k = 0; k < n; ++k)
            {
                for (int p = 0; p < 2; ++p)
                {
                    hist[(size_t) pos] = in[2 * k + p];
                    if (p == 0)
                    {
                        double acc = 0.0;
                        int idx = pos;
                        for (int j = 0; j < N; j += 2)          // j pair : idx recule de 2
                        {
                            acc += h[(size_t) j] * hist[(size_t) idx];
                            idx -= 2;
                            if (idx < 0) idx += N;
                        }
                        int ci = pos - c;
                        if (ci < 0) ci += N;
                        out[k] = (float) (acc + 0.5 * hist[(size_t) ci]);
                    }
                    if (++pos >= N) pos = 0;
                }
            }
        }
    };

    // ------------------------------------------------------------------ IIR demi-bande polyphase
    struct Iir
    {
        std::vector<double> a;                        // coefficients des passe-tout
        std::vector<std::vector<double>> ux, uy, dx, dy;   // états par canal (montée, descente)
        double groupDelay = 0.0;                     // en échantillons à la cadence haute

        static void transitionParam (double& k, double& q, double transition)
        {
            k = std::tan ((1.0 - transition * 2.0) * kPi / 4.0);
            k *= k;
            const double kksqrt = std::pow (1.0 - k * k, 0.25);
            const double e = 0.5 * (1.0 - kksqrt) / (1.0 + kksqrt);
            const double e2 = e * e, e4 = e2 * e2;
            q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
        }
        static double accNum (double q, int order, int c)
        {
            double res = 0.0, acc;
            int i = 0, j = 1;
            do { acc = std::pow (q, i * (i + 1)) * std::sin ((i * 2 + 1) * c * kPi / order) * j; res += acc; j = -j; ++i; }
            while (std::abs (acc) > 1.0e-100 && i < 200);
            return res;
        }
        static double accDen (double q, int order, int c)
        {
            double res = 0.0, acc;
            int i = 1, j = -1;
            do { acc = std::pow (q, i * i) * std::cos (i * 2 * c * kPi / order) * j; res += acc; j = -j; ++i; }
            while (std::abs (acc) > 1.0e-100 && i < 200);
            return res;
        }

        std::complex<double> response (double w) const   // H(e^jw) à la cadence haute
        {
            const auto z2 = std::polar (1.0, -2.0 * w);
            std::complex<double> A0 (1.0, 0.0), A1 (1.0, 0.0);
            for (size_t i = 0; i < a.size(); ++i)
            {
                const auto sec = (a[i] + z2) / (1.0 + a[i] * z2);
                if (i % 2 == 0) A0 *= sec; else A1 *= sec;
            }
            return 0.5 * (A0 + std::polar (1.0, -w) * A1);
        }

        void design (int nbrCoefs, double transition, int chans)
        {
            double k, q;
            transitionParam (k, q, transition);
            const int order = nbrCoefs * 2 + 1;
            a.assign ((size_t) nbrCoefs, 0.0);
            for (int index = 0; index < nbrCoefs; ++index)
            {
                const int c = index + 1;
                const double num = accNum (q, order, c) * std::pow (q, 0.25);
                const double den = accDen (q, order, c) + 0.5;
                const double ww = num / den, wwsq = ww * ww;
                const double x = std::sqrt ((1.0 - wwsq * k) * (1.0 - wwsq / k)) / (1.0 + wwsq);
                a[(size_t) index] = (1.0 - x) / (1.0 + x);
            }
            ux.assign ((size_t) chans, std::vector<double> (a.size(), 0.0));
            uy = ux; dx = ux; dy = ux;
            // Temps de groupe dans le grave (pour annoncer la latence)
            const double w1 = 1.0e-3, w2 = 2.0e-3;
            const double p1 = std::arg (response (w1)), p2 = std::arg (response (w2));
            groupDelay = -(p2 - p1) / (w2 - w1);
        }

        void reset()
        {
            for (auto* v : { &ux, &uy, &dx, &dy })
                for (auto& c : *v) std::fill (c.begin(), c.end(), 0.0);
        }

        // passe-tout d'ordre 1 en z^-2 : y = a (x - y1) + x1, chaînés deux à deux (voies paire / impaire)
        static void stagesProcess (const std::vector<double>& coef, std::vector<double>& x, std::vector<double>& y,
                                   double& s0, double& s1)
        {
            const size_t nc = coef.size();
            size_t i = 0;
            for (; i + 1 < nc; i += 2)
            {
                const double t0 = (s0 - y[i]) * coef[i] + x[i];
                const double t1 = (s1 - y[i + 1]) * coef[i + 1] + x[i + 1];
                x[i] = s0; x[i + 1] = s1; y[i] = t0; y[i + 1] = t1;
                s0 = t0; s1 = t1;
            }
            if (i < nc)
            {
                const double t0 = (s0 - y[i]) * coef[i] + x[i];
                x[i] = s0; y[i] = t0; s0 = t0;   // nombre impair : la dernière section ne concerne que la voie paire
            }
        }

        void up (int ch, const float* in, float* out, int n)
        {
            auto& x = ux[(size_t) ch];
            auto& y = uy[(size_t) ch];
            for (int k = 0; k < n; ++k)
            {
                double even = in[k], odd = in[k];
                stagesProcess (a, x, y, even, odd);
                out[2 * k] = (float) even;
                out[2 * k + 1] = (float) odd;
            }
        }

        void down (int ch, const float* in, float* out, int n)
        {
            auto& x = dx[(size_t) ch];
            auto& y = dy[(size_t) ch];
            for (int k = 0; k < n; ++k)
            {
                double s0 = in[2 * k + 1], s1 = in[2 * k];
                stagesProcess (a, x, y, s0, s1);
                out[k] = (float) (0.5 * (s0 + s1));
            }
        }
    };

    std::array<Fir, kMaxStages> fir;
    std::array<Iir, kMaxStages> iir;
    std::array<std::vector<std::vector<float>>, kMaxStages + 1> buf;   // buf[(size_t) s] : cadence × 2^s
    int stages = 0, maxBlock = 1, channels = 2, fracHigh = 0;
    bool linearPhase = true;
    std::vector<std::vector<float>> fracHist;
    std::array<int, 2> fracPos { 0, 0 };
};

} // namespace triduck
