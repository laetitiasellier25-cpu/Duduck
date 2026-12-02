# Prompt de développement — Duduck (ex-TriDuck) v0.1 → v0.11

À coller dans une IA de code (Claude Code par exemple) pour reprendre ou refaire le développement.
Ce texte correspond au prototype livré dans ce dossier.

```text
Tu es un développeur C++ senior spécialisé en DSP et en plugins audio (JUCE 9, CMake). Construis la version 0.1 de « TriDuck », un plugin de ducking sidechain 3 en 1.

CONTEXTE
TriDuck se place sur les éléments qui doivent laisser la place (basse, synthés, pads). Sa clé sidechain est un kick, ou un bus kick + basse (+ toms, percus basses). Il enchaîne trois modules activables : 1) un comp sidechain, 2) un ducking spectral type soothe en mode Hard, 3) un shaper de finition calé sur l'attaque du kick. Les trois calculent des baisses de gain à partir de la clé, qui se multiplient sur le signal principal.

ARCHITECTURE
- Cœur DSP en C++17 sans dépendance à JUCE (dossier dsp/), testable hors plugin.
- Wrapper JUCE : bus principal stéréo + bus sidechain stéréo, AudioProcessorValueTreeState, latence annoncée avec setLatencySamples.
- Clé = somme mono du sidechain × gain d'entrée SC (−24…+24 dB).
- Chemin : principal → délai de lookahead (5 ms) → × gain comp → × gain shaper → étage spectral STFT → sortie.
- Calage : le comp n'anticipe pas (son gain est retardé de 5 ms) ; le shaper utilise les 5 ms d'avance ; la clé du spectral est alignée puis retardée d'un quart de FFT pour limiter le pré-ducking dû à la fenêtre STFT.
- Latence totale constante = lookahead + taille de FFT, module spectral actif ou non.

MODULE 1 — COMP
Passe-haut 12 dB/oct sur la clé (20–500 Hz, défaut 90) → détection RMS (5 ms) → ratio ∞:1, knee 6 dB → attaque 0,01 ms, release 1 ms sur la réduction en dB → mix : g = (1 − mix) + mix × g_comp.
Exposés : seuil (−60…0 dB, défaut −20), coupe-bas SC, mix (0–100 %, défaut 100).

MODULE 2 — SPECTRAL
STFT de 1 024 points jusqu'à 48 kHz (2 048 jusqu'à 96 kHz, 4 096 au-delà), recouvrement 75 %, racine de Hann en analyse et synthèse du signal principal (L et R empaquetés dans une seule FFT complexe), Hann pour l'analyse de la clé, calcul en double.
Par trame : niveau de la clé par bin en dBFS → grille log de 48 points par octave à partir de 20 Hz → réduction = min(profondeur, 0,5 × max(0, niveau − (−24 dBFS))) → élargissement par un max pondéré en triangle de demi-largeur 1 à 48 points (Sharpness 100 % = 1/24 d'octave, 0 % = 2 octaves) → retour aux bins par interpolation, léger lissage entre bins → attaque instantanée, release exponentielle par bin.
Exposés : profondeur (0–24 dB, défaut 9), sharpness (0–100 %, défaut 60), release (10–500 ms, défaut 80).

MODULE 3 — SHAPER
Détecteur de transitoires sur la clé : enveloppe rapide (attaque 0,05 ms, release 25 ms) ; déclenchement si elle monte de plus de 20 − 16 × sensibilité dB par rapport à son minimum des 4 dernières ms, si la clé dépasse −45 dBFS, et après 40 ms d'anti-redéclenchement. L'attaque exacte = l'échantillon qui suit ce minimum.
Courbe pleine bande, sans mix, démarrant à attaque + lookahead + décalage : chute en cosinus centrée (durée = lissage × 3 ms) vers 1 − profondeur, maintien, remontée vers 0 dB avec arrondi (c > 0 : 1 − (1 − q)^(1 + 3c) ; c < 0 : q^(1 + 3|c|)).
Exposés : profondeur (0–100 %, défaut 100), maintien (0–20 ms, défaut 3), remontée (2–200 ms, défaut 30), arrondi (−100…+100 %, défaut 0), décalage (−4…+10 ms, défaut 0), lissage (0–100 %, défaut 40), sensibilité (0–100 %, défaut 50).

GLOBAL
Marche/arrêt par module avec fondu de 10 ms, gain d'entrée SC, Delta (sortie = ce qui est retiré).

CONTRAINTES TEMPS RÉEL
Aucune allocation, aucun verrou ni accès disque dans processBlock ; tout est préalloué dans prepareToPlay. Paramètres lus de façon atomique et lissés. Dénormaux désactivés. De 44,1 à 192 kHz, toute taille de buffer.

TESTS (exécutable en ligne de commande, dossier tests/)
1. Latence : une impulsion ressort exactement à la latence annoncée.
2. Null test : modules coupés, sortie = entrée retardée (erreur < −120 dB).
3. Rendus WAV : kick et basse synthétiques à 125 BPM ; sec, chaque module seul, chaîne complète, delta.
4. Mesures : baisse de la basse sur les 50 premières ms de chaque kick ; énergie au-dessus de 8 kHz autour des déclenchements ; calage du shaper sur l'attaque.
5. Test d'hôte : charger le VST3 compilé, vérifier bus, latence, traitement et rappel d'état.

LIVRABLES
Projet CMake (JUCE par FetchContent), formats VST3, AU et Standalone, README de compilation, workflow GitHub Actions qui compile pour Mac (universel) et Windows et met les binaires à disposition. Interface v0.1 : éditeur générique de JUCE (remplacée en v0.2, voir plus bas).

Procède dans l'ordre : cœur DSP et tests, puis wrapper JUCE, puis CI. Signale tout écart à cette spec.
```


## v0.2 — interface réelle (d'après la maquette validée)

Fenêtre 1200 × 800 redimensionnable à proportions fixes, thème sombre, polices embarquées (Inter, DejaVu Sans Mono). Le cœur DSP publie des données d'affichage sans verrou (atomiques) ; l'interface les relit à 30 Hz.

- En-tête : niveau de la clé et alerte « aucun signal », gain sidechain, Live / Mix / HQ (seul Mix actif), Delta, latence.
- Comp : historique de 2 s de la baisse de gain par-dessus l'enveloppe du kick et le seuil ; seuil, coupe-bas SC, mix.
- Spectral : spectre avant / après, kick, coupe par fréquence ; profondeur, sharpness, release.
- Shaper : capture du dernier kick (−5 → +100 ms) avec le reste de basse après comp + spectral ; courbe à poignées (décalage, maintien + profondeur, remontée, arrondi), double-clic = défaut ; formes prédéfinies ; « Proposer une courbe depuis le reste » à partir du gain comp + spectral mesuré par tranches de 1 ms.
- Pied : baisse de chaque module sur l'attaque, baisse moyenne 0 → 50 ms, A/B avant · après, presets.


## v0.3 — retours après essai dans Ableton

- Nom : Duduck (codes Dudk / Dduk, bundle com.duduck.plugin).
- Interface : le numéro de chaque module l'allume ou le coupe (plus de pastilles « Actif »). Plus de Live / Mix / HQ ni de Delta : un seul bouton **Source** (basse d'origine). Potards : 600 px pour toute la course, Maj = 5 fois plus fin.
- Comp : afficher la profondeur et la durée de chaque baisse ; signaler quand le comp ne relâche plus entre les kicks (seuil ou coupe-bas trop bas).
- Spectral façon soothe, mode Hard : FFT 4096 à 44,1/48 kHz (10,8 Hz par bin), recouvrement 87,5 %. La coupe suit le niveau de la clé au-dessus d'un seuil fixe, pondérée par la proximité de la résonance principale ou d'un pic local. Elle est ensuite lissée en cloche (gaussienne en octaves, largeur = Sharpness) et saturée en douceur vers la profondeur. Jamais de plateau à bord franc.
- Shaper façon ShaperBox : modes **Audio** (déclenché par le kick) et **Synchro** (tempo de l'hôte, 1/16 à 1 mesure). Vue **Mesure** : oscilloscope d'une mesure calé sur le transport (kick, basse avant / après, courbe). Vue **Attaque** : zoom −5 → +100 ms.


## v0.4 — un seul shaper interactif, Live / Linéaire, suréchantillonnage

- Shaper : revenir à **une seule courbe** (plus de vues Mesure / Attaque), mais vivante, façon ShaperBox.
  - La courbe est une liste de points {x 0..1 de la longueur, y gain 0..1, c arrondi du segment suivant}, rendue dans une table de 2048 valeurs publiée au thread audio par un seqlock (aucun verrou côté audio). Elle est enregistrée avec le projet (enfant « Courbe » de l'état), sous verrou côté interface car certaines DAW sauvegardent depuis un autre fil.
  - Édition : glisser un point (premier et dernier : hauteur seulement), double-clic ajoute ou retire un point, glisser un segment règle son arrondi, clic droit ou « Formes » ouvre les formes de départ, la courbe calée sur le gain comp + spectral mesuré par tranches de 1 ms, et « Réinitialiser ».
  - Crayon : dessin à main levée qui remplace les points sous le trait ; au lâcher, allègement Douglas-Peucker (tolérance 1 pixel).
  - Fond : oscilloscope du cycle en cours (512 colonnes : kick, basse avant le shaper, après), peint au passage de la tête de lecture, avec traînée lumineuse et point qui suit la courbe. La phase est retardée comme le gain pour rester calée sur ce qu'on entend.
  - Longueur en valeur de note (1/32 à 1 mesure) au tempo de l'hôte, en Audio comme en Synchro. Réglages restants : profondeur, décalage, sensibilité (Audio).
- Mode **Live** (0 latence) : pas d'anticipation ; le spectral analyse sur une FFT deux fois plus courte et pilote 40 cloches IIR (RBJ, 1/6 d'octave, Q ≈ 8,65) dont les gains sont corrigés par l'inverse de leur matrice d'interaction ; phase minimale.
- Mode **Linéaire** : la chaîne v0.3 (anticipation 5 ms, STFT, phase linéaire), ≈ 98 ms de latence.
- **Suréchantillonnage** x1 à x16 de l'étage de gain (comp × shaper, appliqué après le spectral) : cascades de demi-bandes, FIR à fenêtre de Kaiser (127 / 35 / 19 / 19 coefficients, ≥ 90 dB) en Linéaire, IIR polyphase elliptiques à passe-tout (≥ 100 dB, 4 à 6 échantillons de latence) en Live. Le gain est interpolé à la cadence haute ; la latence fractionnaire est complétée pour rester entière ; la latence annoncée à l'hôte suit le mode et le facteur.
- Spectral plus précis : pics détectés sur les bins (interpolation parabolique en dB), pondérés par leur saillance et leur dominance ; une gaussienne par pic (σ = max(0,6 × 0,08^sharpness octave, 0,75 bin)), limitée par deux filtres bas / haut réglables à la souris sur l'affichage (25 et 400 Hz par défaut), puis saturation douce vers la profondeur.
- Interface simplifiée : en-tête = préréglage, clé, gain SC, Live / Linéaire, suréchantillonnage, Source, latence. Plus de pied de page, de A/B, de menu Forme ni de bouton Proposer. Rafraîchissement à 60 Hz, traits lumineux, fonds en dégradé.
- Tests ajoutés : Live (latence 0, null test), suréchantillonnage (latence exacte et transparence à chaque facteur et chaque phase), édition de la courbe à la souris, trait de crayon et rappel de la courbe depuis l'état du projet.


## v0.5 — le spectral refait comme soothe (en partant de la v0.4)

Retour : « on est loin d'un soothe ». On garde tout le reste de la v0.4 et on corrige le module spectral à partir de ce que décrivent le manuel de soothe3 et le brevet d'oeksound (EP 4380049) : détection des résonances comme ce qui dépasse de la tendance du spectre, mode Hard réglé par un seuil (la profondeur), arrondi le long des fréquences, moyenne dans le temps, filtre à phase minimale par transformée de Hilbert du log du gain (cepstre), appliqué par convolution.

- Analyse de la clé tous les 512 échantillons (11,6 ms à 44,1 kHz) sur une fenêtre de Hann asymétrique de 4096 points : 3/4 sur le passé, 1/4 (23 ms) sur l'avenir. Le sommet tombe sur le bloc appliqué, la coupe est en place à l'attaque sans creuser la basse longtemps avant.
- Détection (reprise de la v0.4, qui marchait) : maxima locaux du spectre de la clé au-dessus du seuil `4,8 − 5,4 × profondeur` dBFS, fréquence et niveau affinés par interpolation parabolique des dB, gardés s'ils dépassent la tendance (± 1/2 octave) de 1 + 2 × détail dB ou s'ils sont à moins de 24 − 15 × détail dB de la résonance principale. Coupe = niveau − seuil (1 dB par dB), plafonnée en douceur (max cut × tanh) pic par pic : jamais de plateau.
- Une cloche gaussienne par résonance, σ = max(0,6 × 0,08^détail octave, 3/4 de bin de résolution) ; filtres bas / haut adoucis sur 1/6 d'octave.
- Attaque et release par bin, constantes données à 50 Hz et multipliées par √(50 / f) (bornées entre 0,2 et 1,5) : plus rapides dans l'aigu, comme soothe.
- Application en Normal : FIR à phase minimale de 2048 points (cepstre réel replié, exponentielle complexe, fin adoucie), convolution partitionnée uniforme (4 partitions de 512, L et R empaquetés dans une FFT complexe), fondu entre l'ancien et le nouveau filtre sur chaque bloc ; filtre gardé tel quel si la coupe a bougé de moins de 0,05 dB. Latence 1024 + 512 = 1536 échantillons.
- Linéaire : FIR à phase nulle (IFFT du gain) fenêtré par une Tukey 30 %, 4095 points (8 partitions), la clé retardée de sa demi-longueur (2047) ; latence 3583 échantillons.
- Live : la même détection, sans avance, sur 2048 points, pilote le banc de cloches IIR de la v0.4.
- FFT réécrite (échanges de bit-reverse précalculés, deux premiers étages sans multiplication, twiddles contigus) et FFT réelle par FFT complexe de taille moitié : 3,5 % de CPU pour toute la chaîne.
- Interface : potards Profondeur (0–10), Détail, Attaque, Release, Max cut ; modes Live / Normal / Linéaire dans l'en-tête ; spectres affichés lissés sur ± 1/12 d'octave, calculés seulement quand l'interface est ouverte. Identifiants des paramètres changés (specAmount, specDetail, specAtk, specMaxCut, procMode) pour qu'un ancien projet ne soit pas mal relu.
- Tests : latences Normal et Linéaire à toutes les fréquences d'échantillonnage, null tests dans les deux modes, précision et cloche du spectral, gain comp + spectral juste avant l'attaque (mesuré sur ± 3 ms : la phase minimale décale un peu les graves).


## v0.6 — 808 modernes, résonances proches, vraie profondeur

Retours : « les kicks de test doivent être des kicks 808 modernes et clippés, la basse une 808 grondante et bien subby », « soothe sépare des résonances proches, il faut y arriver franchement, quitte à augmenter la latence », puis « rajoute de la profondeur au spectral, pour de vrai ».

- Matière de test : kick 808 (glissement 130 → 46 Hz en 18 ms, queue τ 350 ms, saturation tanh ×4, clic, clipper à −0,4 dBFS ; les kicks se chevauchent, clipper de bus) et basse 808 (sinus saturé ×2,2, F1 / G#1 glissé / F1 / D#1 / A#1 glissé / F1), trap à 140 BPM, kicks sur 0, 1,5, 2,5, 4, 5 et 6,5 temps de chaque paire de mesures. Les attaques sont écrites dans `renders/kicks.txt` pour le graphique.
- Double résolution : la fenêtre courte (4096 points, 93 ms) reste analysée à chaque bloc ; une fenêtre longue de 16384 points (372 ms), de même avance (23 ms), est analysée tous les 4 blocs. Sous 200 Hz, ses pics remplacent ceux de la fenêtre courte à ± 1 bin : niveau absolu de la fenêtre courte (réactivité), équilibre relatif de la fenêtre longue (séparation). Une cloche par pic, σ ≥ 3/4 de bin de la fenêtre qui l'a vu (2 Hz au lieu de 8 Hz).
- Profondeur : plafond doux par pic en minimum lissé (k = 1,5 dB) au lieu de tanh, max cut 0–40 dB (défaut 20).
- Application : grille du filtre = celle de la fenêtre longue, FIR à phase minimale de 8192 points (186 ms), 16 partitions de 512. Le cepstre est calculé sur la seule bande coupée (grille de 1024 points avec le filtre haut à 400 Hz), puis la queue en 1/f de la phase minimale, repliée par cette petite grille, est retirée et prolongée au-delà par le développement de la transformée de Hilbert discrète (moments de la coupe par parité, au 2e ordre) : même filtre à 0,01 dB près, deux grandes FFT de moins. Latence inchangée (1536 échantillons en Normal).
- Shaper : détection des attaques sur trois bandes (large bande, > 150 Hz, > 1,5 kHz, Butterworth d'ordre 4), minimum glissant par file monotone ; l'attaque est datée au dernier instant où l'enveloppe était au plancher (≤ minimum + moitié de la montée, 6 dB au plus). Un 808 qui retombe sur la queue encore pleine du précédent ne monte que de 2 à 8 dB en large bande, mais de plus de 20 dB au-dessus de 150 Hz. Fondu anti-clic de 1 ms centré sur l'attaque.
- Tests ajoutés (808) : creux étroit (−18,9 dB à 46 Hz, −5,4 à 40 Hz, −6,6 à 56 Hz), résonances à 12 et 6 Hz d'écart séparées (remontée de 7,4 et 10,8 dB entre les creux), profondeur réelle (−28,1 dB à profondeur 7 / max cut 30), 18 attaques de 808 superposés sur 18. CPU ≈ 7 % d'un cœur.


## v0.7 — vraie matière trap, spectral au présent

Retours : « un kick 808 à longue queue ? renseigne-toi sur les kicks et les 808 du moment », puis « peaufine encore le spectral, plus précis, des calculs plus profonds ».

- Matière refaite d'après la pratique actuelle : en trap, le kick est un échantillon court (0,1 à 0,3 s, clic + knock + un peu de sub, clippé) et c'est le 808, accordé, qui porte le sub tenu, avec knock de hauteur, saturation et slides. Kick : clic (bruit dérivé), chute de hauteur 280 → 55 Hz (τ 12 ms), corps τ 55 ms, tanh ×4,2, clipper −0,3 dBFS, 0,26 s. 808 : knock +1 octave (τ 15 ms), saturation asymétrique (harmoniques 2 et 3), slide 80 ms, A1 / F1 / G1 / E1. Kicks sur 0, 0,75, 2,5, 4, 4,75, 6,5 et 7,25 temps : 4 avec une nouvelle note, 3 sur un 808 tenu.
- Mesure de départ sur cette matière : la coupe à 55 Hz arrivait 30 ms en retard sur le corps du kick et traînait 100 à 150 ms après lui (−4,5 dB à 250–300 ms, −1,4 dB à 300–450 ms).
- Méthode de la dérivée : pour chaque fenêtre, une seconde FFT avec la dérivée de la fenêtre ; X_dh / X_h = −(μ + 2πi (f₀ − f)) donne la fréquence instantanée f₀ (0,07 Hz d'erreur avec des bins de 10,8 Hz) et la pente d'amplitude μ. Le niveau à l'instant du sommet de la fenêtre vaut le niveau moyen + 20 log (W(0) / W(μ)), W(μ) = Σ h(t) e^{μt} (table par fenêtre, μ de −150 à +150 /s, correction bornée à −24 / +6 dB). La forme (saillance, dominance) reste jugée sur le niveau moyen ; la coupe, sur le niveau présent.
- Fenêtre rapide Na / 2 (46 ms, même avance de 23 ms) au-dessus de 120 Hz : suit le knock. Grille de niveau en fondu sur ± 1/6 d'octave entre les deux spectres. Cloches de la fenêtre rapide : σ ≥ 1/2 bin.
- Résonances tenues ou mobiles : la fenêtre longue (372 ms, sous 120 Hz) ne place les coupes que si elle voit autant d'énergie que la fenêtre courte (somme du groupe ≥ niveau − 6 dB) ; sinon la résonance est brève ou bouge, et la fenêtre rapide donne sa fréquence et son niveau actuels.
- Recalcul du filtre aussi dès que la coupe a bougé de plus de 1 dB. Défauts : Détail 70 %, Release 40 ms.
- Résultats : 55 Hz −0,3 dB avant le kick, −17,7 dB sur le corps, −2,1 dB à 200–300 ms, −0,1 dB après ; 150 Hz −3,8 dB sur le knock (0–10 ms), −0,3 dB ensuite. Profondeur 7 / max cut 30 : −27,0 dB. Résonances tenues à 12 Hz d'écart : 6 dB de remontée entre les creux (moyenne sur 300 ms). Shaper : 19/19 kicks, clé kick seul ou bus kick + 808. CPU ≈ 6 à 8 % d'un cœur.

## v0.8 — nouvelle tête : claire, brillante, avec un personnage

Retours : « ma préférée c'est l'option C (clair, aplats de couleur), rends-la plus belle, avec des animations, plus transparente », « plus produit, plus professionnelle », « plus glossy, regarde d'autres plugins », « fais-moi une version plugin à essayer », puis « inspire-toi du personnage des pubs MAIF ».

- Thème clair : papier #F2EFE7, encre #16161A. Un aplat de couleur par module (comp #8FB2FF, spectral #FF9152, shaper #6FE3B4), translucide (82 %) par-dessus trois grandes taches floues des mêmes couleurs : le fond se devine à travers. Panneaux « verre » : ombre douce hors du panneau, reflet blanc dégradé en haut, liseré clair, coins de 22 px ; en-tête en verre blanc, en pastille.
- Tracés à l'encre sur des creux clairs (blanc 46 %, ombre intérieure) ; baisses en tons soutenus (#3563FF, #F2601A, #0FA874). Potards : arc de valeur à l'encre, capuchon blanc brillant (dégradé, reflet, ombre portée), index à l'encre. Boutons, menus et champs en pastilles ; segments Live / Normal / Linéaire et Audio / Synchro en pastille encre ; préréglage en pastille pleine ; Source allumé en orange. Grands chiffres à l'encre (Inter Bold 19 px) en haut de chaque module ; un module coupé pâlit.
- Personnage, dans l'esprit des pubs à bonshommes dessinés : un canard original au trait d'encre, une seule couleur (le bec, #FF5A2A, posée à côté du trait comme au feutre), qui se tient devant l'en-tête, la tête qui dépasse. Il se baisse avec la basse (plus forte baisse du moment entre comp, spectral et shaper, pleine à 12 dB) : genoux pliés, corps écrasé, tête rentrée, œil plissé, traits de vitesse au-dessus de la tête. Il cligne des yeux, saute quand on clique dessus. Trait « au feutre » : contour redécoupé tous les 2,5 px et dévié par un bruit lisse (±0,7 px), qui change 12 fois par seconde quand il bouge, comme un dessin animé refait image par image. Repeint seulement quand il change.
- Le point d'état du shaper pulse à chaque kick. Police : Inter seule (DejaVu Sans Mono retirée).
- Maquette : Option C · v2 sur le canevas (même design, animé : taches qui dérivent, coupe qui respire, tête de lecture, canard qui se baisse à chaque kick).
- Cœur DSP inchangé : tous les tests passent comme en v0.7.

## v0.9 — aube rosée, verre dépoli, canard de bain

Retours sur la v0.8 : « c'était mieux avant, je préférais les lignes simples, reprends l'option C, enlève le canard, rends ça pro, sérieux, fini », « j'aime la finesse de l'encadré autour de Live / Normal », « le noir pour sélectionner sur blanc, non : des bulles sans contour, translucides », puis « un canard en plastique, de la mousse, des bulles, une idée de bout en bout, très détaillé mais en traits simples », « quand on clique, des bulles ». Références montrées : un égaliseur à aplats et titres condensés (filets fins, courbe fine à points, potard noir à arc blanc), Pulsar 8200 (échelles imprimées, finition HD), FabFilter Timeless 3 (courbes à points, arcs), Astro Bot, l'écran de démarrage PS5 ; « du flou », « un peu Pixar », « fin de soirée, rosé du matin », « brume », « la nostalgie de moments qu'on n'a pas encore vécus », Lester Young, « volute, fumée de cigarette », « aérien », PNL.

- Ambiance dessinée une fois (600 × 400) : dégradé rosé du matin → brume lavande → papier chaud, halo chaud en haut à gauche, cinq rayons obliques, volutes de brume et de fumée (rubans pâles qui s'enroulent), nuages (grappes de disques), 90 points de poussière de lumière (bokeh doré, rosé, blanc). Flou rapide (trois moyennes glissantes ≈ gaussien). Le verre en voit une version très floue (240 × 160, flou 6).
- Panneaux : verre dépoli teinté (teinte du module à 52 %, 20 % si coupé), reflet blanc en haut, arête claire, ombre douce autour. Cadre fixe (ambiance, verre, titres, filets, légendes) mis en cache dans une image à la résolution physique de l'écran, refait seulement si l'échelle ou un module change.
- Traits : cadres et grilles en filets fins (encre 50 % / 22 %), ce que fait Duduck en trait blanc souligné d'un filet d'encre, signaux à l'encre (filet fin, trait, pointillé rond). Spectral : grille 30 / 100 / 300 / 1k / 3k / 10k, la coupe comme une courbe d'égaliseur avec un point sur les trois résonances les plus coupées, poignées rondes, fréquences en bulles.
- Titres en capitales condensées (Bebas Neue, OFL), le reste en Inter. Sélection et états allumés : bulles de savon (voile blanc translucide, bord à peine irisé, reflet, ombre douce, pas de contour) ; filet fin (1,3 px, encre 50 %) autour des groupes et des boutons. Potards : échelle imprimée (11 traits), capuchon noir brillant, arc et aiguille blancs. Préréglage avec flèches précédent / suivant.
- Le canard de bain : corps et tête en plastique jaune (dégradés, reflets spéculaires, reflet rosé côté lumière), bec orange, œil avec reflet (fermé quand il plonge fort), joue rosée, sur un petit nuage de mousse. Il flotte, plonge et s'incline avec la baisse (pleine à 12 dB), des bulles remontent quand il plonge, il saute au clic.
- Bulles au clic (sauf pendant l'édition des courbes) : 6 bulles de savon qui montent en ondulant puis éclatent (anneau, gouttelettes). Repeintes seulement dans leur zone.
- Cœur DSP inchangé : tous les tests passent.

## v0.10 — l'option C, à l'identique

Retour sur la v0.9 : « tu as tout raté, reprends l'option C exactement, le même, fais-m'en une version plugin ; je veux du détail dans le spectre, mais pas tout ce que montre un analyseur ; reste sur des lignes simples et lissées ».

- Reproduction de la maquette « Option C — Clair » (1200 × 800) : marges 28 / 26, en-tête de 54 px, grille 300 + 828 px, deux rangées de 330 px, écart 16 ; panneaux à coins de 22 px, aplats #8FB2FF, #FF9152, #6FE3B4 sur papier #F2EFE7, encre #16161A. Positions vérifiées sur une capture de la maquette (à 2 px près).
- Polices de la maquette, embarquées : Archivo en six instances statiques tirées de la police variable (400, 700, 800 ; titres 125 % 800 ; grands chiffres 110 % 900 ; nom 125 % 900), IBM Plex Mono 400 et 600, en sous-ensemble latin.
- Éléments repris tels quels :
  - pastilles (filet de 2 px, pleines quand elles sont choisies) ;
  - préréglage en pastille pleine avec chevron ;
  - pastille numérotée de 40 px et titre large ;
  - grands chiffres de 76 et 64 px avec l'unité sur la même ligne de base, sous-titres en mono 13 ;
  - potards : disque papier cerclé de 2,5 px, aiguille de 4 px, point central, deux repères de fin de course ; nom en capitales espacées, valeur en mono.
- Ajouts nécessaires au plugin, dans le même style : une pastille mono « SC » (gain de la clé), une pastille « Formes » dans le shaper, « clé muette » à côté de la version.
- Courbes à l'échelle de la maquette :
  - comp : 24 dB de baisse, clé de −48 à 0 dB ;
  - spectral : 20 Hz → 5 kHz, 0 → −60 dB, coupe à 4 px par dB, aplat papier depuis le haut ;
  - shaper : gain en dB, 0 dB à 10 px du haut, −30 dB à 20 px du bas, −∞ à 10 px du bas, linéaire en gain en dessous de −30 dB.
- Spectres lissés pour l'œil : gaussien en puissance sur l'axe log (σ ≈ 2,2 points, environ 1/11 d'octave ; 3,5 pour le kick), puis suivi temporel (montée de 60 % par image, descente d'au plus 0,9 dB par image). Tracés en B-spline quadratique, sans angle.
- Plus de canard, de bulles, de flou ni d'ambiance. Cœur DSP inchangé : tous les tests passent.

### v0.10.1 — corrections avant le premier essai sur Mac

- Polices renommées une par une (« Duduck Sans Regular / Bold / ExtraBold / Title / Hero / Mark », « Duduck Mono Regular / SemiBold ») : les six instances d'Archivo portaient le même nom interne, que le Mac pouvait confondre ; et la licence de Plex réserve le nom « Plex ».
- Shaper en Synchro : l'état n'affiche plus que le tempo (la longueur est déjà dans sa pastille), il ne touche plus « Formes ».
- Sous-titre du spectral : si la bande est large, « mode Hard » saute pour ne pas déborder sur le graphe.
- Spectre dessiné comme la maquette, à la demande (« rends le visuel comme ça, même si ça ne correspond pas exactement à ce qui se passe derrière ; on comprend sans tout voir dans le détail ») :
  - résonances de la basse relevées sur la télémétrie (σ 1,2 point) : maxima qui ressortent d'au moins 3 dB sur un tiers d'octave, position et niveau affinés par une parabole ;
  - coupes relevées de la même façon : plus de 1,5 dB, largeur à mi-profondeur, σ limité de 0,035 à 0,12 octave ;
  - chaque pic et chaque encoche est suivi d'une image à l'autre : il retombe de 1 dB (pics) ou 0,75 dB (encoches) par image, jamais deux à moins de 1/12 d'octave (pics) ou 1/4 d'octave (encoches), 14 pics et 4 encoches au plus ;
  - dessin : un pic gaussien de 0,055 octave par résonance sur un plancher à −62 dB ; la basse après = le même peigne, chaque pic abaissé de la coupe à sa fréquence ; encoches gaussiennes (le maximum des quatre) ; le kick lissé à σ 7 points.

## v0.11 — plus simple, un tiroir, le calage vérifié

Retours après essai de la v0.10.1 (« le design, j'adore ») :

- un **Bypass global** ;
- comp : un seul bouton, mix à 50 % et caché, « on augmente juste le seuil (l'intensité) » ;
- spectral : seulement profondeur, release et détail, attaque au plus rapide ;
- shaper : plus de Synchro ; un crayon plus simple, « quelques points, idéal pour un sidechain » ; plus de décalage (« ça fait croire qu'on n'est pas calé sur le kick ») ; les formes en petits dessins sous le graphe ; la forme d'onde du kick sur le graphe ; longueur fixée à 1/8 ; plus de compteur de kicks ; profondeur gardée, sensibilité « je sais pas » ;
- « une flèche à droite qui ouvre un spectrogramme 3D en 3:4, simple, fixe, lissé, cartoonesque, pour voir s'il nous reste de la basse dans le kick, où et quand » ;
- la vue du comp sur le côté, verticale, pour remplir sa colonne ;
- filtre toujours en linéaire, comme soothe, avec une version Live ; plus de Normal ;
- fenêtre qui s'étire en diagonale, mais aussi en largeur ou en hauteur seulement ;
- un **Delta** ;
- « comment vérifier, et assure-toi qu'il n'y a pas de latence avec mon sidechain, même avec des plugins sur mon kick ».

Fait :

- Paramètres (identifiants des anciens jamais réutilisés) : `ab` devient « 0 Bypass » et le bypass de l'hôte (getBypassParameter, processBlockBypassed = même chemin, latence gardée, fondu de 10 ms) ; nouveaux `delta`, `liveMode` (Live / Linéaire), `compInt` (intensité 0..100 % → seuil 0 → −50 dB). Retirés : compThr, compHpf, compMix, specAtk, specMaxCut, shOffset, shSens, shMode, shLength, procMode. Figés dans readParams : mix 50 %, coupe-bas 90 Hz, attaque 0,1 ms, max cut 20 dB, Audio, 1/8, décalage 0, sensibilité 50 %. Les projets v0.10 sont relus : seuil → intensité, Normal → Linéaire, courbe recalée sur 1/8 (mêmes ms).
- Delta : sec aligné − sortie, en fondu de 10 ms. Normal + delta = sec à −155 dB près.
- Test de calage : un second détecteur de transitoires (le même que celui du shaper, même horloge) écoute l'entrée principale quand le test est allumé ; chaque attaque de la clé est appariée à celle de la piste la plus proche (± 30 ms), on publie l'écart médian des 16 dernières paires et sa dispersion. Précis à 0,01 ms.
- Tiroir : le moteur garde sortie, basse sèche et clé passées au passe-bas (Butterworth 800 Hz) et sous-échantillonnées vers 3 kHz, et en copie −90 → +290 ms autour de chaque attaque. L'interface en tire 18 bandes (30 → 300 Hz) × 9 instants (0 → 200 ms) par démodulation gaussienne (σ de 0,2 f en fréquence, fenêtre tournée vers l'après), moyennés sur les kicks. Dessin : un relief par instant, rempli de papier (cache ceux de derrière), trait d'encre plus gras devant, orange là où la basse dépasse −30 dB pendant que le kick dépasse −18 dB.
- Shaper : forme d'onde du kick (min / max par colonne du cycle, lissée) en aplat à 16 % ; crayon : un y par colonne pendant le geste, puis Douglas-Peucker à 6 px, fusion des segments qui restent à moins de 5 px une fois arrondis, 6 points intérieurs au plus, arrondi de chaque segment ajusté au geste, aimants à 0 dB et −∞. Formes pour 1/8 : sèche, courte (défaut : mêmes ms que l'ancienne en 1/16), longue, pompe, auto ; miniatures en temps « au carré ».
- Comp vertical : présent en haut, 2 s vers le bas ; kick en aplat lissé à gauche, seuil en pointillé, baisse lissée en 3 px à droite (0 → −6 dB).
- Spectral : trois potards sous le grand chiffre, spectre agrandi à droite.
- Fenêtre libre : bords droit et bas étirables en plus du coin ; échelle = min (largeur / base, hauteur / 800), le contenu s'étend dans l'autre sens (panneaux et graphes fluides). Le tiroir ajoute 316 px ; taille et tiroir sont gardés dans l'état du projet.
- Tests : DSP (delta, calage, tiroir), hôte (Bypass de l'hôte, Delta, latence en Linéaire), interface (crayon ≤ 8 points, tiroir, calage, tailles libres, relecture d'un projet v0.10).

