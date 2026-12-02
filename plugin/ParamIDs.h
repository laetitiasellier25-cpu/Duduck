#pragma once
// Identifiants stables des paramètres : ne jamais les renommer (automation et projets sauvegardés).
// Retirés en v0.11 (ne pas les réutiliser pour autre chose) : compThr, compHpf, compMix, specAtk, specMaxCut,
// shOffset, shSens, shMode, shLength, procMode.

namespace triduck::ids
{
    inline constexpr const char* scGain    = "scGain";
    inline constexpr const char* ab        = "ab";        // Bypass global (latence conservée) ; c'est aussi le bypass de l'hôte
    inline constexpr const char* delta     = "delta";     // v0.11 : écouter ce qui est retiré
    inline constexpr const char* live      = "liveMode";  // v0.11 : Live (0 ms) ; sinon Linéaire
    inline constexpr const char* os        = "os";        // suréchantillonnage x1 … x16
    inline constexpr const char* compOn    = "compOn";
    inline constexpr const char* compInt   = "compInt";   // v0.11 : intensité 0..100 % (seuil 0 → -50 dB ; mix 50 % fixe)
    inline constexpr const char* specOn    = "specOn";
    inline constexpr const char* specDepth = "specAmount"; // v0.5 : profondeur 0..10 (seuil du mode Hard)
    inline constexpr const char* specSharp = "specDetail"; // v0.5 : Détail (netteté + sélectivité)
    inline constexpr const char* specRel   = "specRel";
    inline constexpr const char* specLow   = "specLow";   // filtres du spectral
    inline constexpr const char* specHigh  = "specHigh";
    inline constexpr const char* shOn      = "shOn";
    inline constexpr const char* shDepth   = "shDepth";
}
