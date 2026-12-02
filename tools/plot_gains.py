"""Trace la baisse de gain de chaque module autour de l'attaque du kick.

Usage : python3 tools/plot_gains.py renders/ renders/baisse_par_module.png
Lit les rendus « basse_*.wav » écrits par triduck_tests et compare chaque basse
traitée à la basse sèche, kick par kick, puis fait la moyenne en dB.
"""
import sys
import numpy as np
import scipy.io.wavfile as wav
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

src = sys.argv[1] if len(sys.argv) > 1 else "renders"
out = sys.argv[2] if len(sys.argv) > 2 else "renders/baisse_par_module.png"


def load(name):
    fs, x = wav.read(f"{src}/{name}")
    return fs, x[:, 0].astype(np.float64) / 2**31


fs, kick = load("kick.wav")
_, dry = load("basse_sec.wav")
series = [  # (fichier, nom affiché, couleur de la palette de référence, slots 1 à 4)
    ("basse_2_comp_seul.wav", "Comp", "#257de0"),
    ("basse_3_spectral_seul.wav", "Spectral", "#f47230"),
    ("basse_4_shaper_seul.wav", "Shaper", "#00b894"),
    ("basse_5_chaine_complete.wav", "Chaîne complète", "#191919"),
]

# Attaques des kicks : écrites par triduck_tests (kicks.txt) ; sinon, ancienne scène à 125 BPM
try:
    with open(f"{src}/kicks.txt") as fk:
        onsets = [int(v) for v in fk.read().split()]
except OSError:
    onsets = [int(round(b * 60.0 / 125.0 * fs)) for b in range(1, 14)]
onsets = [o for o in onsets if o - int(0.03 * fs) >= 0 and o + int(0.26 * fs) < len(dry)]

win = int(0.003 * fs)            # RMS sur 3 ms
hop = int(0.00025 * fs)          # un point toutes les 0,25 ms
t_ms = np.arange(-20.0, 250.0, hop * 1000.0 / fs)


def rms(x, a):
    seg = x[a: a + win]
    return np.sqrt(np.mean(seg * seg) + 1e-20)


def profile(proc):
    # moyenne pondérée par l'énergie : somme des énergies traitées / somme des énergies sèches sur
    # tous les kicks (un kick où la basse sèche est presque muette ne pèse presque rien)
    out = []
    for t in t_ms:
        ep = ed = 0.0
        for on in onsets:
            a = on + int(t * fs / 1000.0) - win // 2
            ep += rms(proc, a) ** 2
            ed += rms(dry, a) ** 2
        out.append(10 * np.log10(ep / ed))
    return np.clip(np.array(out), -40, 3)


ink, quiet, grid = "#191919", "#666666", "#e6e6e6"
plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10.5})
fig, (ax0, ax1) = plt.subplots(2, 1, figsize=(9.6, 6.4), height_ratios=[1, 2.4], sharex=True,
                               gridspec_kw={"hspace": 0.12})

# Contexte : un kick et la basse sèche
on = onsets[len(onsets) // 2]
idx = (on + (t_ms * fs / 1000.0)).astype(int)
ax0.plot(t_ms, dry[idx], color="#b3b3b3", lw=1.2, label="Basse sèche")
ax0.plot(t_ms, kick[idx], color=quiet, lw=1.2, label="Kick (clé)")
ax0.set_yticks([])
ax0.set_ylabel("Signal", color=quiet)
ax0.text(248, 0.75, "Kick (clé)", color=quiet, ha="right", va="center")
ax0.text(248, -0.55, "Basse sèche", color="#8c8c8c", ha="right", va="center")

# Baisse de gain moyenne par module
labels_y = {}
for f, name, col in series:
    p = profile(load(f)[1])
    chain = name == "Chaîne complète"
    # La chaîne passe dessous : là où elle se confond avec un module, la couleur du module reste visible
    ax1.plot(t_ms, p, color=col, lw=2.6 if chain else 2.0, label=name, solid_capstyle="round", zorder=2 if chain else 3)
    labels_y[name] = (p, col)

ax1.set_ylim(-41, 3)
ax1.set_ylabel("Baisse de la basse (dB)", color=quiet)
ax1.set_xlabel("Temps depuis l'attaque du kick (ms)", color=quiet)
ax1.set_xlim(-20, 250)
for ax in (ax0, ax1):
    ax.axvline(0, color=quiet, lw=1, ls=(0, (3, 3)))
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    ax.spines["left"].set_color(grid)
    ax.spines["bottom"].set_color("#bdbdbd")
    ax.tick_params(colors=quiet)
ax1.grid(axis="y", color=grid, lw=0.8)
ax1.set_axisbelow(True)

# Zone où la basse sèche s'éteint (fin de la note précédente, release de 25 ms) : le rapport
# traité / sec y compare deux niveaux presque nuls. Le creux étroit du spectral y « sonne »
# encore un peu (sa mémoire de la note), à un niveau absolu faible.
dry_lvl = []
for t in t_ms:
    dry_lvl.append(10 * np.log10(np.mean([rms(dry, on + int(t * fs / 1000.0) - win // 2) ** 2 for on in onsets])))
dry_lvl = np.array(dry_lvl)
body = np.median(dry_lvl[t_ms > 100])
quiet_zone = t_ms[(dry_lvl < body - 10) & (t_ms < 5)]
if len(quiet_zone):
    ax1.axvspan(quiet_zone[0], quiet_zone[-1], color="#f2f2f2", zorder=0)
    ax1.text(0.5 * (quiet_zone[0] + quiet_zone[-1]), -21, "fin de la note précédente", color=quiet,
             fontsize=8.5, ha="center", va="center", rotation=90)

# Étiquettes directes
direct = {"Comp": (57, -11.4), "Spectral": (62, -3.0), "Shaper": (40, 1.6), "Chaîne complète": (60, -17.5)}
for name, (x, y) in direct.items():
    ax1.text(x, y, name, color=ink, fontsize=10.5, fontweight="bold" if name == "Chaîne complète" else "normal")
    ax1.plot([x - 4], [y + 0.6], marker="s", ms=7, color=labels_y[name][1])
ax0.text(1.5, 0.95, "attaque", color=quiet, fontsize=9.5, va="top")

ax1.legend(loc="lower right", frameon=False, ncols=4, fontsize=9.5, labelcolor=ink)
fig.suptitle("Chaque module creuse la basse à son moment ; la chaîne complète cumule les trois",
             x=0.075, y=1.02, ha="left", fontsize=13, fontweight="bold", color=ink)
fig.text(0.075, 0.985, f"Kick trap court et clippé → 808 tenu (140 BPM) : moyenne sur {len(onsets)} kicks (pondérée par "
         "l'énergie), réglages par défaut.\nLe kick glisse de 280 à 55 Hz en 30 ms puis s'éteint vers 200 ms ; "
         "basse limitée à -40 dB pour la lisibilité.",
         color=quiet, fontsize=10, va="top")
fig.savefig(out, dpi=170, bbox_inches="tight", facecolor="white")
print("écrit :", out)
