# Duduck v0.11 — prototype

Plugin de ducking sidechain 3 en 1. Trois modules s'enchaînent, chacun activable, pilotés par une seule entrée sidechain (le kick, ou un bus kick + basse + toms) :

1. **Comp** façon C1, un seul réglage : l'**intensité** (le seuil). Ratio ∞:1, attaque 0,01 ms, release 1 ms, RMS, coupe-bas de la clé à 90 Hz et mix à 50 % sont figés : 6 dB de baisse au plus.
2. **Spectral** façon soothe en mode Hard, sidechain externe : à chaque instant il repère les résonances du kick (ce qui dépasse de la forme générale de son spectre, au-dessus d'un seuil réglé par la profondeur), pose une cloche sur chacune et l'applique à la basse par un filtre à phase minimale, comme soothe. Trois analyses travaillent ensemble : 93 ms pour le sub, 46 ms pour le knock (au-dessus de 120 Hz), 372 ms pour séparer des résonances tenues à quelques Hz d'écart. Pour chaque résonance, la méthode de la dérivée donne sa fréquence au dixième de Hz et sa pente de volume : la coupe suit le niveau du kick **à l'instant présent**, pas la moyenne de la fenêtre. Seulement entre deux filtres réglables (25 et 400 Hz par défaut). Trois réglages : profondeur, détail, release ; l'attaque est au plus rapide.
3. **Shaper** façon ShaperBox : une courbe de volume de 1/8 qu'on dessine (points, crayon qui simplifie le geste, ou formes dessinées sous le graphe) par-dessus la forme d'onde du kick. Elle part à chaque kick, jamais sur l'horloge.

Deux modes de traitement : **Linéaire** par défaut (filtres à phase linéaire comme soothe, 81 ms de latence compensée par la DAW) et **Live** (0 latence, pour jouer en direct). Suréchantillonnage x1 à x16 de l'étage de gain. **Bypass** (c'est aussi le bouton marche / arrêt de la DAW) et **Delta** (n'écouter que ce qui est retiré).

Une flèche à droite ouvre le tiroir **Basse restante** : la basse qui reste pendant le kick, en relief (où et quand), et un **test de calage du sidechain** qui mesure en ms l'écart entre la clé et la piste.

Le prompt de développement est dans `PROMPT.md`.

## Contenu du dossier

| Chemin | Contenu |
| --- | --- |
| `dsp/TriDuckDSP.h` | Cœur du traitement, C++17, indépendant de JUCE |
| `dsp/Oversampler.h` | Suréchantillonnage x2 à x16 (FIR phase linéaire ou IIR phase minimale) |
| `plugin/` | Enveloppe JUCE 9 : VST3, AU (Mac), Standalone, et l'interface (`PluginEditor.cpp`) |
| `fonts/` | Polices embarquées (tirées d'Archivo et d'IBM Plex Mono) et leurs licences |
| `tests/main.cpp` | Tests du cœur DSP et rendus audio avant/après |
| `tests/host_test.cpp` | Test d'hôte : charge le VST3 compilé comme une DAW, ouvre l'interface |
| `tests/ui_snapshot.cpp` | Rend l'interface réelle en PNG, et la manipule à la souris |
| `renders/` | Rendus audio de l'essai et graphique de la baisse par module |
| `tools/plot_gains.py` | Trace la baisse de chaque module autour du kick |
| `.github/workflows/build.yml` | Compilation automatique Mac (VST3 + AU) et Windows (VST3) |

## Écouter l'essai

Dans `renders/`, de la matière trap actuelle, à 140 BPM, réglages par défaut du plugin (Linéaire, comp à mix 50 %, shaper en 1/8) :

- **Kick** court et clippé (≈ 0,25 s), comme les kicks de trap d'aujourd'hui : clic aigu, knock (chute de hauteur 280 → 55 Hz en ≈ 30 ms), petit corps sub accordé sur la tonique, saturé puis clippé à −0,3 dBFS. Le sub long, c'est le 808 qui le porte.
- **808** tenu : sinus avec un knock de hauteur au départ de chaque note (+1 octave, 15 ms), saturation (harmoniques 2 et 3), slides de 80 ms en legato ; A1, F1, slide vers G1, E1. Quatre kicks tombent avec une nouvelle note, trois sur un 808 déjà tenu.

Les fichiers :

- `1_sec_kick_basse.wav` : sans traitement.
- `2_comp_seul.wav`, `3_spectral_seul.wav`, `4_shaper_seul.wav` : un module à la fois.
- `5_chaine_complete.wav` : les trois modules.
- `6_delta_ce_qui_est_retire.wav` : ce que la chaîne enlève à la basse.
- `basse_*.wav` : la basse seule, avant et après.

Baisse moyenne du 808 sur 19 kicks (dB) :

| Configuration | 10 ms avant | 0 à 50 ms | 50 à 150 ms | 150 à 250 ms | 300 à 450 ms |
| --- | --- | --- | --- | --- | --- |
| Comp seul | 0,0 | −4,5 | −1,6 | 0,0 | 0,0 |
| Spectral seul | 0,0 | −1,1 | −6,1 | −2,1 | −0,1 |
| Shaper seul | 0,0 | −2,7 | 0,0 | 0,0 | 0,0 |
| Chaîne complète | −0,1 | −9,1 | −7,6 | −2,1 | −0,1 |

Avec le mix du comp à 50 %, la chaîne enlève moitié moins sur les 50 premières ms qu'en v0.10 (−18,8 dB). Pour creuser plus : profondeur du spectral, ou une forme de shaper plus longue.

Le spectral ne coupe le 808 que là où est le kick : à pleine profondeur quand la note du 808 tombe sur le corps du kick (A1), beaucoup moins sur F1 ou E1. Le 808 revient entier dès que le kick est fini.

Précision du spectral (sinus purs en guise de 808, clé = kick trap, réglages par défaut) :

- sur le corps du kick (60 à 130 ms) : −17,2 dB à 55 Hz, −5,7 dB à 46 Hz, −1,3 dB à 41 Hz, −3,6 dB à 75 Hz, −0,5 dB à 200 Hz ;
- dans le temps, à 55 Hz : −0,3 dB avant le kick, −17,7 dB sur le corps, −2,1 dB à 200–300 ms, −0,1 dB après. Le knock est suivi aussi : −3,8 dB à 150 Hz pendant les 10 premières ms, plus rien à 60 ms ;
- résonances tenues proches (bus kick + 808) : à 12 Hz d'écart (46 et 58 Hz), deux creux de 12,1 et 10,2 dB avec 6 dB de remontée entre eux ; à 6 Hz d'écart, il faut monter le Détail pour les séparer ;
- profondeur réelle : à profondeur 7 et max cut 30 dB, −27,0 dB à 55 Hz sur le signal.

## Obtenir le plugin Mac sans rien installer (GitHub)

1. Crée un dépôt GitHub (il peut être privé) et pousse ce dossier dedans, y compris le dossier caché `.github` (dans le Finder : Cmd + Maj + point pour voir les fichiers cachés).
2. Onglet **Actions** : la compilation « Compilation Duduck » démarre seule, en une dizaine de minutes.
3. Télécharge l'artefact **Duduck-mac** (VST3 + AU) ou **Duduck-windows** (VST3).

## Compiler soi-même sur Mac

Prérequis : Xcode (ou ses Command Line Tools) et CMake (`brew install cmake`).

```
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"
cmake --build build --config Release -j 8
```

Les plugins sont dans `build/Duduck_artefacts/Release/` (`VST3/Duduck.vst3` et `AU/Duduck.component`).

## Installer sur Mac

1. Supprime l'ancien `Duduck.vst3` / `Duduck.component` (et `TriDuck` s'il traîne encore).
2. Copie `Duduck.vst3` dans `~/Library/Audio/Plug-Ins/VST3/` et `Duduck.component` dans `~/Library/Audio/Plug-Ins/Components/`.
3. Le prototype n'est pas notarisé par Apple : lève la quarantaine à chaque nouvelle version.

```
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Duduck.vst3
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/Duduck.component
```

4. Relance la DAW pour qu'elle rescanne ses plugins.

Les projets de la v0.10 se rouvrent : le seuil du comp devient l'intensité, Normal devient Linéaire, la courbe du shaper est recalée sur 1/8 (mêmes durées en ms). Les réglages retirés (mix, coupe-bas, attaque, max cut, décalage, sensibilité, Synchro, longueur) prennent leur valeur fixe.

## Utiliser

1. Insère Duduck sur la basse, ou sur les synthés et pads.
2. Choisis la piste du kick (ou un bus kick + basse + toms) dans le champ Sidechain de la DAW.
3. Règle le gain sidechain si besoin, puis l'intensité du comp, le spectral (profondeur, détail, release, filtres), et finis au shaper (une forme, ou ta courbe, et sa profondeur).
4. **Bypass** : la basse d'origine, sans traitement (même latence, sans clic). **Delta** : n'écoute que ce que Duduck retire.
5. **Linéaire** par défaut ; **Live** pour jouer ou enregistrer sans retard.

Le spectral se règle comme soothe :

- **Profondeur** (0 à 10) : seuil interne du mode Hard. Plus haut, plus de résonances du kick le dépassent et sont coupées, plus fort. Avec un kick trap clippé, 5 creuse environ 18 dB sur son corps.
- **Détail** : bas, coupes larges et douces qui prennent toute la masse du kick ; haut, seulement les résonances les plus nettes, en cloches étroites.
- **Release** : vitesse de retour de la coupe, donnée à 50 Hz, plus rapide dans l'aigu. L'attaque est au plus rapide, la coupe plafonne à 20 dB par résonance.

Commandes :

- Clic sur le numéro d'un module (1, 2, 3) : l'allume ou le coupe.
- Potards : glisser pour régler, **Maj + glisser** pour un réglage 5 fois plus fin, double-clic pour la valeur par défaut.
- Spectral : glisse les deux pointillés pour limiter la zone où il coupe.
- Shaper, en mode points :
  - glisser un point le déplace (le premier et le dernier ne bougent qu'en hauteur) ;
  - double-clic dans le vide ajoute un point, double-clic sur un point le retire ;
  - glisser un segment l'arrondit.
- Shaper, **Crayon** : dessine la courbe d'un geste. Au lâcher, Duduck la redessine en quelques points (6 au plus à l'intérieur), chaque segment arrondi pour suivre le geste ; près du haut ou du bas, le trait colle à 0 dB ou à −∞. Ce qui est hors du trait ne bouge pas.
- Shaper, **formes** (les petits dessins sous le graphe) : sèche, courte (défaut), longue, pompe, et auto (calée sur ce qui reste de la basse après le comp et le spectral). La forme choisie est en noir.
- La flèche ronde à droite ouvre ou ferme le tiroir. La fenêtre s'étire par le coin, le bord droit ou le bord bas ; sa taille et le tiroir sont gardés avec le projet.

## L'interface (v0.11)

L'option C, gardée telle quelle : fond papier, un aplat de couleur par module (bleu, orange, vert, et jaune pour le tiroir), traits d'encre simples, Archivo et IBM Plex Mono.

- **En-tête** : le nom, le préréglage, Linéaire / Live, suréchantillonnage, gain de la clé (« SC », glisser verticalement), Delta et Bypass (pastilles brique quand ils sont allumés), latence. Si le kick n'arrive pas, « clé muette » s'affiche à côté de la version.
- **Comp** (colonne de gauche) : le grand chiffre est la profondeur de la dernière baisse, avec sa durée. La vue est verticale et remplit la colonne : 2 secondes qui descendent (le présent en haut), le kick en aplat à gauche avec le seuil en pointillé, la baisse de la basse en trait de 3 px à droite, entre 0 et −6 dB. En bas, le potard **Intensité**.
- **Spectral** : le grand chiffre est la coupe la plus forte, avec sa fréquence et la bande. Dessous, trois potards. À droite, le spectre (20 Hz à 5 kHz), plus grand : la basse avant en trait fin, après en trait de 3 px, le kick en pointillé, les coupes en encoches papier qui descendent de la ligne du haut ; les deux pointillés verticaux délimitent la bande.
- **Shaper** : la courbe (trait de 3,5 px, points ronds) sur la forme d'onde du kick, lissée, en 1/8 (la durée en ms est à côté du titre). Le gain est en dB : 0 dB en haut, −30 dB près du bas, −∞ tout en bas. Dessous, les formes en petits dessins ; à droite, la profondeur ; en haut, Crayon.
- **Tiroir « Basse restante »** (3:4, à droite) : un relief par instant, de l'attaque (devant) à 200 ms (derrière), de 30 à 300 Hz. La hauteur, c'est la basse après Duduck ; en orange, de la basse restée là où le kick joue au même moment. Moyenné sur les derniers kicks : l'image est stable. Dessous, le test de calage (voir plus bas).
- La fenêtre s'étire librement : le contenu garde l'échelle qui tient dans les deux sens et les graphes s'élargissent ou s'allongent pour remplir le reste.

| Réglage | Plage | Défaut |
| --- | --- | --- |
| Bypass | marche / arrêt (latence gardée) | arrêt |
| Delta | marche / arrêt | arrêt |
| Mode Live | marche (0 ms) / arrêt (Linéaire) | Linéaire |
| Suréchantillonnage | x1, x2, x4, x8, x16 | x1 |
| Gain d'entrée sidechain | −24 à +24 dB | 0 dB |
| Comp : intensité (seuil 0 → −50 dB) | 0 à 100 % | 40 % (−20 dB) |
| Spectral : profondeur (seuil du mode Hard) | 0 à 10 | 5,0 |
| Spectral : détail | 0 à 100 % | 70 % |
| Spectral : release (à 50 Hz) | 10 à 500 ms | 40 ms |
| Spectral : filtre bas | 20 à 1 000 Hz | 25 Hz |
| Spectral : filtre haut | 40 à 5 000 Hz | 400 Hz |
| Shaper : profondeur | 0 à 100 % (100 % = −∞) | 100 % |

Figés : comp à mix 50 % et coupe-bas de la clé à 90 Hz ; spectral en attaque 0,1 ms et max cut 20 dB ; shaper déclenché par le kick, 1/8, sans décalage, sensibilité de détection 50 % (12 dB de montée en 4 ms). La courbe dessinée est enregistrée avec le projet (elle n'est pas automatisable, comme dans ShaperBox).

### Linéaire, Live et suréchantillonnage

| | Live | Linéaire |
| --- | --- | --- |
| Latence à 44,1 kHz | 0 (x1), 0,1 ms au-delà | 81,2 ms |
| Comp et shaper | Sans anticipation | 5 ms d'anticipation : la baisse est en place pile à l'attaque |
| Spectral : analyse du kick | Fenêtres de 46 et 23 ms, sans avance | Fenêtres de 93 ms (sub), 46 ms (knock) et 372 ms (résonances tenues), qui voient le kick 23 ms en avance |
| Spectral : application | 40 cloches IIR au 1/6 d'octave | FIR à phase linéaire de 4095 points : aucune rotation de phase sur la basse |
| Filtres de suréchantillonnage | IIR elliptiques, phase minimale, ≥ 100 dB | FIR demi-bande, phase linéaire, ≥ 90 dB |

Le filtre du spectral est recalculé toutes les 11,6 ms et passe de l'un à l'autre en fondu. Le suréchantillonnage ne porte que sur l'étage de gain (comp × shaper), là où une baisse de 0,01 ms crée des fréquences au-dessus de Nyquist. x4 suffit presque toujours.

### Vérifier le calage du sidechain

La latence de Duduck (81 ms en Linéaire) est annoncée à la DAW, qui la compense. Ce qui compte pour le sidechain, c'est que le kick arrive dans Duduck en même temps que la basse, même avec des plugins sur la piste du kick. Live compense la latence de l'audio (Options → Delay Compensation, activé par défaut) et doit donc livrer le kick à l'heure ; ce qu'il ne compense pas, c'est le calage des plugins synchronisés au tempo, d'où la suppression du mode Synchro : Duduck se cale sur le son du kick, jamais sur l'horloge. Le test ci-dessous le vérifie sur ton propre projet.

Pour le vérifier :

1. Copie un clip du kick sur la piste de la basse (la basse peut rester).
2. Ouvre le tiroir (flèche ronde à droite) et clique **Tester**, puis lance la lecture.
3. Duduck compare les attaques de la clé et celles de la piste : **0,0 ms · calé** = parfait. Un nombre positif = la clé arrive en retard (au-delà de 0,5 ms, c'est affiché en brique).
4. Supprime le clip copié.

Si la clé arrive en retard, prends le sidechain sur une copie de la piste du kick sans plugins (sortie « Sends Only ») : le même son, sans latence. Les tests mesurent ce calage à 0,01 ms près.

## Tests

```
cmake -B build-tests -DTRIDUCK_BUILD_PLUGIN=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build-tests
./build-tests/triduck_tests renders
```

Résultats sur la v0.11 :

- Latence exacte de 44,1 à 192 kHz, en Linéaire (81,2 ms à 44,1 kHz) et dans le mode Normal du cœur (34,8 ms, gardé pour les tests), et à chaque facteur de suréchantillonnage.
- Null test exact (aucun écart) en Normal et en Linéaire, −240 dB en Live, et résultat identique quelle que soit la taille de buffer.
- Suréchantillonnage transparent : −95 à −104 dB d'écart avec l'entrée en phase linéaire.
- Shaper : 18 kicks sur 18 détectés sur l'ancienne scène, 19 sur 19 sur les kicks trap, avec une clé kick seul comme avec un bus kick + 808, sans faux déclenchement.
- Spectral précis en fréquence et dans le temps sur le kick trap (voir plus haut), résonances tenues séparées, profondeur réelle ; même précision en Linéaire ; en Live, −9,4 dB à 50 Hz pendant le corps du kick.
- Mode Synchro du cœur (plus proposé dans le plugin) calé sur les temps : −204 dB juste après le temps, 0 dB au milieu de la double-croche.
- Oscilloscope du cycle et données d'affichage vérifiés.
- Delta : sortie normale + sortie delta = basse d'origine à −155 dB près.
- Test de calage : 0,00 ms quand la clé est calée, 4,99 ms pour une clé en retard de 5 ms, −2,99 ms pour une clé en avance de 3 ms.
- Tiroir : une capture par kick, le kick bien vu après l'attaque, la basse de sortie à −14 dB pendant les 50 premières ms.
- Environ 6 à 8 % d'un cœur en mono à 44,1 kHz sur la machine de test.

Le test d'hôte charge le VST3 compilé et vérifie les bus, la latence, le traitement, que le bouton marche / arrêt de l'hôte est le Bypass de Duduck (sortie = basse d'origine retardée, à −300 dB près), le Delta, le rappel d'état et l'ouverture de l'interface. Pour le lancer :

1. Configure avec `-DTRIDUCK_BUILD_HOST_TEST=ON`.
2. Lance `./build/triduck_host_test_artefacts/Release/triduck_host_test build/Duduck_artefacts/Release/VST3/Duduck.vst3`.

L'outil de rendu photographie l'interface réelle après un passage de kick + basse :

1. Configure avec `-DTRIDUCK_BUILD_UI_SNAPSHOT=ON`.
2. Lance `triduck_ui_snapshot interface.png [--trap] [--live] [--os 3] [--pencil] [--edit] [--demo] [--shaper-off] [--intensity 100] [--drawer] [--calib 4] [--size 1700x800] [--delta] [--bypass]` (`--trap` : kick trap et 808 à 140 BPM).
3. `--edit` glisse un point et en ajoute un à la souris, puis vérifie que la courbe est sauvegardée et rechargée à l'identique ; `--pencil` trace un trait tremblé au crayon et vérifie qu'il reste entre 3 et 8 points ; `--calib MS` allume le test de calage avec une clé en retard de MS ms ; `--size` vérifie la fenêtre étirée. À chaque lancement, l'outil relit aussi un projet de la v0.10 (seuil, mode, courbe en 1/16).

## Limites de la v0.11

- En Live, le spectral réagit avec un retard de l'ordre de 15 ms dans le grave et ses coupes sont nettement plus larges (cloches fixes au 1/6 d'octave, pas d'avance) : le comp et le shaper tiennent l'attaque. Pour la précision, Linéaire.
- En Linéaire, la coupe commence quelques ms avant le kick (anticipation, comme soothe), avec 81 ms de latence compensée par la DAW.
- Le relief du tiroir est un dessin moyenné : dans le très grave (30 Hz), il ne peut pas séparer deux instants à moins de ~25 ms l'un de l'autre (une analyse plus fine en temps serait plus floue en fréquence).
- La détection du kick (sensibilité figée à 50 %) se déclenche sur une montée de 12 dB en 4 ms : un clic net juste avant un kick (fin de sample coupée sans fondu) peut la déclencher trop tôt. Les fondus de clip de Live (activés par défaut) l'évitent.
- Un creux très étroit et profond garde la mémoire de ce qu'il coupe : si une note de basse s'arrête net dedans pendant le kick, la fin de la note peut ressortir un peu pendant une dizaine de ms. C'est la physique de tout filtre étroit, soothe compris. Un Détail plus bas (creux plus larges) ou le mode Linéaire l'évitent.
- Un kick court (≈ 0,2 s) a un spectre large de quelques Hz : sur son corps, le creux ne peut pas être plus étroit que lui. Les creux au Hz près, c'est pour les résonances tenues (un 808 dans la clé).
- Le choix de la piste sidechain se fait dans la DAW (un plugin ne peut pas le faire lui-même) ; l'interface signale quand la clé est muette.
- Testé sur Linux (tests DSP, chargement du VST3, rendu et manipulation de l'interface) ; la v0.10.1 tourne dans Ableton Live sur Mac, la v0.11 reste à écouter dans Live.
- Plugin non signé ni notarisé.
- Licence : JUCE est distribué sous AGPLv3 ou sous licence commerciale JUCE 9. Pour une diffusion gratuite, le plus simple est de publier le code en open source sous AGPLv3.
- Polices : Archivo et IBM Plex Mono (SIL Open Font License 1.1), en instances statiques et en sous-ensemble, renommées « Duduck Sans » et « Duduck Mono » (la licence de Plex réserve le nom « Plex » aux versions non modifiées) ; leurs licences sont dans `fonts/`.
