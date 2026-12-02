#include "PluginEditor.h"
#include "ParamIDs.h"
#include "TriDuckFonts.h"

namespace
{
using namespace juce;
namespace ids = triduck::ids;
using triduck::Telemetry;

// ============================================================================= Couleurs (option C : papier, encre, un aplat par module)
namespace col
{
    const Colour paper   { 0xfff2efe7 };      // fond papier
    const Colour ink     { 0xff16161a };      // encre : textes, traits, potards
    const Colour muted   { 0xff45454d };      // texte secondaire
    const Colour bg      = paper;
    const Colour comp    { 0xff8fb2ff };      // aplats des modules
    const Colour spec    { 0xffff9152 };
    const Colour shaper  { 0xff6fe3b4 };
    const Colour warn    { 0xffa83c00 };      // alertes, Bypass et Delta allumés
    const Colour drawer  { 0xffffd45e };      // tiroir « basse restante »
    const Colour hot     { 0xffff7a3d };      // de la basse restée sous le kick
}

// ============================================================================= Polices embarquées
// Tirées d'Archivo (les largeurs et graisses de la maquette) et d'IBM Plex Mono, licence OFL ; chaque police porte
// son propre nom (« Duduck Sans … », « Duduck Mono … ») : pas de confusion entre graisses sur Mac, et la licence
// de Plex interdit de garder son nom réservé sur une version modifiée (ici, un sous-ensemble).
struct Faces
{
    static Typeface::Ptr load (const char* data, int size) { return Typeface::createSystemTypefaceFor (data, (size_t) size); }
    Typeface::Ptr regular   = load (TriDuckFonts::DuduckSansRegular_ttf,   TriDuckFonts::DuduckSansRegular_ttfSize);     // Archivo 400
    Typeface::Ptr bold      = load (TriDuckFonts::DuduckSansBold_ttf,      TriDuckFonts::DuduckSansBold_ttfSize);        // Archivo 700
    Typeface::Ptr extraBold = load (TriDuckFonts::DuduckSansExtraBold_ttf, TriDuckFonts::DuduckSansExtraBold_ttfSize);   // Archivo 800
    Typeface::Ptr title     = load (TriDuckFonts::DuduckSansTitle_ttf,     TriDuckFonts::DuduckSansTitle_ttfSize);       // Archivo 125 % 800
    Typeface::Ptr hero      = load (TriDuckFonts::DuduckSansHero_ttf,      TriDuckFonts::DuduckSansHero_ttfSize);        // Archivo 110 % 900
    Typeface::Ptr mark      = load (TriDuckFonts::DuduckSansMark_ttf,      TriDuckFonts::DuduckSansMark_ttfSize);        // Archivo 125 % 900
    Typeface::Ptr mono      = load (TriDuckFonts::DuduckMonoRegular_ttf,   TriDuckFonts::DuduckMonoRegular_ttfSize);     // Plex Mono 400
    Typeface::Ptr monoBold  = load (TriDuckFonts::DuduckMonoSemiBold_ttf,  TriDuckFonts::DuduckMonoSemiBold_ttfSize);    // Plex Mono 600
};

enum class W { regular, semibold, bold };     // Archivo 400, 700, 800

Font makeFont (const Typeface::Ptr& tf, float px)
{
    FontOptions o;
    if (tf != nullptr) o = o.withTypeface (tf);
    return Font (o.withPointHeight (px));     // taille en px comme en CSS (taille du cadratin)
}

Font sans (float px, W w = W::regular)
{
    SharedResourcePointer<Faces> f;
    return makeFont (w == W::bold ? f->extraBold : (w == W::semibold ? f->bold : f->regular), px);
}

Font titleFont (float px) { SharedResourcePointer<Faces> f; return makeFont (f->title, px).withExtraKerningFactor (-0.02f); }   // titres : large, 800
Font heroFont (float px)  { SharedResourcePointer<Faces> f; return makeFont (f->hero, px).withExtraKerningFactor (-0.04f); }    // grands chiffres : 110 %, 900
Font markFont (float px)  { SharedResourcePointer<Faces> f; return makeFont (f->mark, px).withExtraKerningFactor (-0.04f); }    // le nom : large, 900
Font mono (float px, bool semibold = false) { SharedResourcePointer<Faces> f; return makeFont (semibold ? f->monoBold : f->mono, px); }

float textWidth (const Font& f, const String& s) { return GlyphArrangement::getStringWidth (f, s); }

String fr (const char* utf8) { return String::fromUTF8 (utf8); }

// Nombre à la française : virgule décimale, vrai signe moins
String num (double v, int decimals)
{
    if (std::abs (v) < 0.5 * std::pow (10.0, -decimals)) v = 0.0;
    // String (double, 0) afficherait toutes les décimales : on arrondit soi-même
    const String s = decimals <= 0 ? String (roundToInt (v)) : String (v, decimals);
    return s.replace (".", ",").replace ("-", fr ("−"));
}

String numAuto (double v) { return num (v, std::abs (v - std::round (v)) < 0.05 ? 0 : 1); }

// Capitales, accents compris (toUpperCase de JUCE laisse « é » en minuscule)
String upper (const String& t)
{
    return t.toUpperCase().replace (fr ("é"), fr ("É")).replace (fr ("è"), fr ("È")).replace (fr ("ê"), fr ("Ê")).replace (fr ("à"), fr ("À"));
}

// Courbe lissée : passe par le milieu de chaque segment (B-spline quadratique), sans angle
void addSmooth (Path& path, const std::vector<Point<float>>& p, bool startNew)
{
    if (p.empty()) return;
    if (startNew) path.startNewSubPath (p.front()); else path.lineTo (p.front());
    for (size_t i = 1; i + 1 < p.size(); ++i)
        path.quadraticTo (p[i], (p[i] + p[i + 1]) * 0.5f);
    if (p.size() > 1) path.lineTo (p.back());
}

Path smoothPath (const std::vector<Point<float>>& p)
{
    Path path;
    addSmooth (path, p, true);
    return path;
}

// Pointillé rond, motif 1 / 4 de la maquette
void dottedLine (Graphics& g, const Path& p, Colour c, float w)
{
    Path d;
    const float pattern[] = { 1.0f, 4.0f };
    PathStrokeType (w, PathStrokeType::curved, PathStrokeType::rounded).createDashedStroke (d, p, pattern, 2);
    g.setColour (c);
    g.fillPath (d);
}

// Valeur affichée pendant un réglage : pastille papier, filet d'encre, chiffres en mono
void valueTag (Graphics& g, const String& s, Point<float> at)
{
    const auto f = mono (12.0f, true);
    const auto r = Rectangle<float> (at.x, at.y, textWidth (f, s) + 18.0f, 26.0f);
    g.setColour (col::paper);
    g.fillRoundedRectangle (r, 13.0f);
    g.setColour (col::ink);
    g.drawRoundedRectangle (r.reduced (1.0f), 12.0f, 2.0f);
    g.setFont (f);
    g.drawText (s, r, Justification::centred, false);
}

// ============================================================================= Look
class Look : public LookAndFeel_V4
{
public:
    Look()
    {
        setColour (ComboBox::textColourId, col::ink);
        setColour (ComboBox::backgroundColourId, col::paper);
        setColour (ComboBox::outlineColourId, col::ink);
        setColour (ComboBox::arrowColourId, col::ink);
        setColour (PopupMenu::backgroundColourId, col::paper);
        setColour (PopupMenu::textColourId, col::ink);
        setColour (PopupMenu::headerTextColourId, col::muted);
        setColour (PopupMenu::highlightedBackgroundColourId, col::ink);
        setColour (PopupMenu::highlightedTextColourId, col::paper);
        setColour (TooltipWindow::backgroundColourId, col::paper);
        setColour (TooltipWindow::textColourId, col::ink);
        setColour (TooltipWindow::outlineColourId, col::ink);
    }

    // --- le potard de la maquette : disque papier cerclé d'encre, aiguille, point central, repères de fin de course
    void drawRotarySlider (Graphics& g, int x, int y, int w, int h, float pos,
                           float a0, float a1, Slider& s) override
    {
        const auto b = Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
        const bool hot = s.isMouseOverOrDragging();

        if (s.getProperties().contains ("field"))       // champ en pastille (gain SC) : glisser verticalement
        {
            const auto r = b.reduced (1.0f);
            if (hot) { g.setColour (col::ink.withAlpha (0.07f)); g.fillRoundedRectangle (r, r.getHeight() * 0.5f); }
            g.setColour (col::ink);
            g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 2.0f);
            g.setFont (mono (14.0f, true));
            g.drawText ("SC " + s.getTextFromValue (s.getValue()), b, Justification::centred, false);
            return;
        }

        const auto inkC = s.findColour (Slider::rotarySliderFillColourId);   // encre, ou grisée si le module est coupé
        const float size = jmin (b.getWidth(), b.getHeight());
        const auto c = b.getCentre();
        const float r = size * 0.5f - 4.0f;
        g.setColour (inkC);
        for (float a : { a0, a1 })
            g.drawLine (Line<float> (c.getPointOnCircumference (r + 1.0f, a), c.getPointOnCircumference (r + 4.0f, a)), 2.0f);
        const auto disc = Rectangle<float> (c.x - (r - 1.0f), c.y - (r - 1.0f), 2.0f * (r - 1.0f), 2.0f * (r - 1.0f));
        g.setColour (col::paper);
        g.fillEllipse (disc);
        g.setColour (inkC);
        g.drawEllipse (disc, hot ? 3.0f : 2.5f);
        const float ang = a0 + pos * (a1 - a0);
        Path needle;
        needle.startNewSubPath (c);
        needle.lineTo (c.getPointOnCircumference (r - 3.0f, ang));
        g.strokePath (needle, PathStrokeType (4.0f, PathStrokeType::curved, PathStrokeType::rounded));
        g.fillEllipse (c.x - 4.0f, c.y - 4.0f, 8.0f, 8.0f);
    }

    // --- pastilles : filet d'encre de 2 px ; choisie = pastille pleine, texte papier
    void drawButtonBackground (Graphics& g, Button& b, const Colour&, bool over, bool down) override
    {
        const auto full = b.getLocalBounds().toFloat();
        const float rad = full.getHeight() * 0.5f;
        if (b.getToggleState())
        {
            const auto fill = b.getProperties().contains ("warn") ? col::warn : col::ink;   // Bypass, Delta : ce qu'on entend change
            g.setColour (over ? fill.brighter (0.25f) : fill);
            g.fillRoundedRectangle (full, rad);
            return;
        }
        const auto r = full.reduced (1.0f);
        if (over || down) { g.setColour (col::ink.withAlpha (down ? 0.14f : 0.07f)); g.fillRoundedRectangle (r, rad - 1.0f); }
        g.setColour (b.isEnabled() ? col::ink : col::ink.withAlpha (0.35f));
        g.drawRoundedRectangle (r, rad - 1.0f, 2.0f);
    }

    Font getTextButtonFont (TextButton& b, int) override
    {
        return b.getProperties().contains ("mono") ? mono (14.0f, true) : sans (14.0f, W::semibold);
    }

    void drawButtonText (Graphics& g, TextButton& b, bool, bool) override
    {
        g.setFont (getTextButtonFont (b, 0));
        g.setColour (b.getToggleState() ? col::paper : (b.isEnabled() ? col::ink : col::ink.withAlpha (0.35f)));
        g.drawText (b.getButtonText(), b.getLocalBounds(), Justification::centred, false);
    }

    // --- menus : le préréglage en pastille pleine avec chevron, les autres en pastille mono
    void drawComboBox (Graphics& g, int w, int h, bool, int, int, int, int, ComboBox& box) override
    {
        const auto full = Rectangle<float> (0.0f, 0.0f, (float) w, (float) h);
        const float rad = full.getHeight() * 0.5f;
        const bool hot = box.isMouseOver (true);
        if (box.getProperties().contains ("dark"))
        {
            g.setColour (hot ? col::ink.brighter (0.25f) : col::ink);
            g.fillRoundedRectangle (full, rad);
            Path p;
            const float x0 = (float) w - 28.0f, cy = (float) h * 0.5f;
            p.startNewSubPath (x0 + 1.0f, cy - 2.0f);
            p.lineTo (x0 + 5.0f, cy + 2.0f);
            p.lineTo (x0 + 9.0f, cy - 2.0f);
            g.setColour (col::paper);
            g.strokePath (p, PathStrokeType (2.0f));
            return;
        }
        const auto r = full.reduced (1.0f);
        if (hot) { g.setColour (col::ink.withAlpha (0.07f)); g.fillRoundedRectangle (r, rad - 1.0f); }
        g.setColour (col::ink);
        g.drawRoundedRectangle (r, rad - 1.0f, 2.0f);
    }

    Font getComboBoxFont (ComboBox& box) override
    {
        return box.getProperties().contains ("dark") ? sans (14.0f, W::semibold) : mono (14.0f, true);
    }

    void positionComboBoxText (ComboBox& box, Label& label) override
    {
        label.setFont (getComboBoxFont (box));
        if (box.getProperties().contains ("dark")) label.setBounds (13, 0, box.getWidth() - 46, box.getHeight());
        else                                         label.setBounds (0, 0, box.getWidth(), box.getHeight());
    }

    // (la version de JUCE prend la couleur du LookAndFeel, pas celle de la boîte)
    void drawComboBoxTextWhenNothingSelected (Graphics& g, ComboBox& box, Label& label) override
    {
        g.setColour (box.findColour (ComboBox::textColourId));
        g.setFont (getComboBoxFont (box));
        g.drawFittedText (box.getTextWhenNothingSelected(), label.getBounds().withTrimmedLeft (5), Justification::centredLeft, 1);
    }

    Font getPopupMenuFont() override { return sans (14.0f); }

    void drawPopupMenuBackground (Graphics& g, int w, int h) override
    {
        g.fillAll (col::paper);
        g.setColour (col::ink);
        g.drawRect (0, 0, w, h, 2);
    }

    // --- redimensionnement : trois traits d'encre dans le coin, un filet sur les bords au survol
    void drawCornerResizer (Graphics& g, int w, int h, bool over, bool drag) override
    {
        g.setColour (col::ink.withAlpha (over || drag ? 0.9f : 0.45f));
        for (float o : { 5.0f, 9.0f, 13.0f })
            g.drawLine ((float) w - o, (float) h - 2.0f, (float) w - 2.0f, (float) h - o, 1.6f);
    }

    void drawStretchableLayoutResizerBar (Graphics& g, int w, int h, bool vertical, bool over, bool drag) override
    {
        if (! (over || drag)) return;
        g.setColour (col::ink.withAlpha (0.35f));
        if (vertical) g.fillRect ((float) w - 2.0f, 0.0f, 2.0f, (float) h);
        else          g.fillRect (0.0f, (float) h - 2.0f, (float) w, 2.0f);
    }

    // --- bulles d'aide : papier, filet d'encre
    Rectangle<int> getTooltipBounds (const String& tip, Point<int> pos, Rectangle<int> area) override
    {
        const float tw = textWidth (sans (12.5f), tip);
        const int w = (int) jmin (340.0f, tw + 26.0f);
        const int lines = (int) std::ceil (tw / 314.0f);
        const int h = 14 + 16 * jmax (1, lines);
        return Rectangle<int> (pos.x > area.getCentreX() ? pos.x - (w + 12) : pos.x + 20,
                               pos.y > area.getCentreY() ? pos.y - (h + 10) : pos.y + 20, w, h).constrainedWithin (area);
    }

    void drawTooltip (Graphics& g, const String& text, int w, int h) override
    {
        const auto r = Rectangle<float> (0.0f, 0.0f, (float) w, (float) h);
        g.setColour (col::paper);
        g.fillRoundedRectangle (r, 10.0f);
        g.setColour (col::ink);
        g.drawRoundedRectangle (r.reduced (1.0f), 9.0f, 2.0f);
        g.setFont (sans (12.5f));
        g.drawFittedText (text, Rectangle<int> (w, h).reduced (13, 6), Justification::centredLeft, 4);
    }
};


// ============================================================================= Réglage fin
// 600 px pour toute la course (au lieu de 220) ; Maj enfoncée : 5 fois plus fin.
class FineSlider : public Slider
{
public:
    void mouseDown (const MouseEvent& e) override
    {
        setMouseDragSensitivity (e.mods.isShiftDown() ? 3000 : 600);
        Slider::mouseDown (e);
    }
};

// ============================================================================= Bouton rotatif
// Comme la maquette : nom en capitales au-dessus, potard au milieu, valeur en mono en dessous.
class Knob : public Component
{
public:
    Knob (AudioProcessorValueTreeState& st, const char* id, const String& title, Colour accent,
          std::function<String (double)> fmt, bool bipolar = false)
        : name (title)
    {
        slider.setSliderStyle (Slider::RotaryVerticalDrag);
        slider.setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
        slider.setRotaryParameters (MathConstants<float>::pi * 1.25f, MathConstants<float>::pi * 2.75f, true);
        slider.setMouseDragSensitivity (600);
        slider.setColour (Slider::rotarySliderFillColourId, accent);
        if (bipolar) slider.getProperties().set ("bipolar", true);
        addAndMakeVisible (slider);
        attachment = std::make_unique<AudioProcessorValueTreeState::SliderAttachment> (st, id, slider);
        slider.textFromValueFunction = std::move (fmt);   // après l'attachement (qui impose le sien)
        if (auto* p = st.getParameter (id))
            slider.setDoubleClickReturnValue (true, p->convertFrom0to1 (p->getDefaultValue()));
        slider.onValueChange = [this] { repaint(); };
        slider.setTooltip (fr ("Glisser : régler · Maj + glisser : réglage fin · double-clic : valeur par défaut"));
    }

    void setAccent (Colour c)
    {
        if (slider.findColour (Slider::rotarySliderFillColourId) == c) return;
        slider.setColour (Slider::rotarySliderFillColourId, c);
        repaint();
    }

    void setDiameter (int d) { diameter = d; resized(); }

    // largeur de la colonne, comme en CSS : la plus large du nom, du potard et de la valeur
    int idealWidth()
    {
        return (int) std::ceil (jmax ((float) diameter, textWidth (labelFont(), upper (name)),
                                      textWidth (valueFont(), slider.getTextFromValue (slider.getValue()))));
    }
    static int heightFor (int d) { return 14 + 5 + d + 5 + 18; }

    void resized() override { slider.setBounds ((getWidth() - diameter) / 2, 19, diameter, diameter); }

    void paint (Graphics& g) override
    {
        g.setColour (slider.findColour (Slider::rotarySliderFillColourId));
        g.setFont (labelFont());
        g.drawText (upper (name), Rectangle<float> (0.0f, 0.0f, (float) getWidth(), 14.0f), Justification::centred, false);
        g.setFont (valueFont());
        g.drawText (slider.getTextFromValue (slider.getValue()),
                    Rectangle<float> (0.0f, (float) (24 + diameter), (float) getWidth(), 18.0f), Justification::centred, false);
    }

    static Font labelFont() { return sans (11.0f, W::semibold).withExtraKerningFactor (0.08f); }
    static Font valueFont() { return mono (14.0f, true); }

    FineSlider slider;

private:
    String name;
    int diameter = 56;
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> attachment;
};

// ============================================================================= Champ numérique
class Field : public Component, public SettableTooltipClient
{
public:
    Field (AudioProcessorValueTreeState& st, const char* id, const String& title, std::function<String (double)> fmt)
    {
        slider.setName (title);
        slider.setSliderStyle (Slider::RotaryVerticalDrag);
        slider.setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
        slider.setMouseDragSensitivity (600);
        slider.getProperties().set ("field", true);
        addAndMakeVisible (slider);
        attachment = std::make_unique<AudioProcessorValueTreeState::SliderAttachment> (st, id, slider);
        slider.textFromValueFunction = std::move (fmt);
        if (auto* p = st.getParameter (id))
            slider.setDoubleClickReturnValue (true, p->convertFrom0to1 (p->getDefaultValue()));
        slider.setMouseCursor (MouseCursor::UpDownResizeCursor);
    }

    void resized() override { slider.setBounds (getLocalBounds()); }

    FineSlider slider;

private:
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> attachment;
};

// ============================================================================= Pastille numérotée + titre = interrupteur du module
class ModuleToggle : public Button
{
public:
    ModuleToggle (const char* number, const String& title, Colour accent)
        : Button (title), num (number), name (title), colour (accent)
    {
        setClickingTogglesState (true);
        setTooltip (fr ("Clique pour allumer ou couper ce module"));
    }

    float idealWidth() const { return 50.0f + textWidth (titleFont (26.0f), name) + 4.0f; }

    void paintButton (Graphics& g, bool over, bool) override
    {
        const bool on = getToggleState();
        const auto r = getLocalBounds().toFloat();
        const Rectangle<float> c (0.0f, r.getCentreY() - 20.0f, 40.0f, 40.0f);
        if (on)
        {
            g.setColour (over ? col::ink.brighter (0.3f) : col::ink);
            g.fillEllipse (c);
            g.setColour (col::paper);
        }
        else
        {
            g.setColour (col::ink.withAlpha (over ? 0.85f : 0.5f));
            g.drawEllipse (c.reduced (1.0f), 2.0f);
        }
        g.setFont (sans (20.0f, W::bold));
        g.drawText (num, c, Justification::centred, false);
        g.setColour (on ? col::ink : col::ink.withAlpha (0.45f));
        g.setFont (titleFont (26.0f));
        g.drawText (name, r.withTrimmedLeft (50.0f), Justification::centredLeft, false);
        (void) colour;
    }

private:
    String num, name;
    Colour colour;
};

// ============================================================================= 1 — Vue du comp, verticale : 2 secondes qui descendent
// Le plus récent en haut. À gauche, le kick (aplat) et le seuil ; à droite, la baisse de la basse (trait de 3 px).
class CompView : public Component
{
public:
    std::array<float, Telemetry::kHist> gr {}, key {};
    float thresholdDb = -20.0f;
    bool enabled = true;

    CompView() { key.fill (-100.0f); setInterceptsMouseClicks (false, false); }

    void paint (Graphics& g) override
    {
        const float H = (float) getHeight(), x0 = 4.0f, x1 = (float) getWidth() - 4.0f;
        const float top = 24.0f, bot = H - 24.0f;
        const auto inkC = enabled ? col::ink : col::ink.withAlpha (0.35f);
        constexpr int n = Telemetry::kHist;
        auto yAt  = [&] (int i) { return top + (bot - top) * (float) (n - 1 - i) / (float) (n - 1); };
        auto env  = [] (float db) { return jlimit (0.0f, 1.0f, (db + 48.0f) / 48.0f); };                 // clé : −48 → 0 dB
        auto xEnv = [&] (float e) { return x0 + e * (x1 - x0) * 0.5f; };
        auto xGr  = [&] (float db) { return x1 - jlimit (0.0f, 1.0f, db / 6.0f) * (x1 - x0) * 0.45f; };  // mix 50 % : 6 dB au plus

        // le kick : un aplat à 12 %, depuis la gauche, lissé
        std::vector<Point<float>> kp, gp;
        for (int i = n - 1; i >= 0; i -= 2) kp.push_back ({ xEnv (env (key[(size_t) i])), yAt (i) });
        for (int i = 0; i < n; i += 2) gp.push_back ({ xGr (gr[(size_t) i]), yAt (i) });
        Path area;
        area.startNewSubPath (x0, yAt (n - 1));
        addSmooth (area, kp, false);
        area.lineTo (x0, yAt (0));
        area.closeSubPath();
        g.setColour (col::ink.withAlpha (enabled ? 0.12f : 0.06f));
        g.fillPath (area);

        // repères : le seuil sur le kick, 0 et −6 dB sur la baisse (pointillés fins)
        const float dash[] = { 2.0f, 4.0f };
        const float xt = xEnv (env (thresholdDb));
        g.setColour (inkC);
        for (float x : { xt, xGr (0.0f), xGr (6.0f) })
            g.drawDashedLine (Line<float> (x, top - 6.0f, x, bot + 6.0f), dash, 2, 1.0f);
        g.setFont (mono (11.0f));
        g.drawSingleLineText ("kick", roundToInt (x0), 12);
        g.drawSingleLineText (fr ("−6"), roundToInt (xGr (6.0f)), 12, Justification::horizontallyCentred);
        g.drawSingleLineText ("0 dB", roundToInt (x1), 12, Justification::right);
        const String thr = fr ("seuil ") + numAuto (thresholdDb);
        const float tw = textWidth (mono (11.0f), thr);
        g.drawSingleLineText (thr, roundToInt (jlimit (x0, x1 - tw, xt - 0.5f * tw)), roundToInt (H - 6.0f));

        // la baisse de la basse : un trait de 3 px, lissé, et un point sur l'instant présent
        gp.push_back ({ xGr (gr[(size_t) (n - 1)]), yAt (n - 1) });
        g.strokePath (smoothPath (gp), PathStrokeType (3.0f, PathStrokeType::curved, PathStrokeType::rounded));
        const float xn = xGr (gr[(size_t) (n - 1)]);
        g.fillEllipse (xn - 6.0f, top - 6.0f, 12.0f, 12.0f);
    }
};

// ============================================================================= 2 — Vue spectrale (500 × 176) : avant, après, kick, la coupe ; la bande se glisse
class SpectrumView : public Component, public SettableTooltipClient
{
public:
    std::array<float, Telemetry::kSpec> before {}, key {}, gr {};     // lecture du moteur, lissée
    bool enabled = true;

    explicit SpectrumView (AudioProcessorValueTreeState& st)
    {
        before.fill (-100.0f); key.fill (-100.0f);
        dBefore.fill (-62.0f); dAfter.fill (-62.0f); dKey.fill (-62.0f);
        pLow = st.getParameter (ids::specLow);
        pHigh = st.getParameter (ids::specHigh);
        setTooltip (fr ("Glisse les pointillés pour limiter la zone où le spectral peut couper"));
    }

    // Lecture du moteur, lissée pour l'œil : en fréquence (≈ 1/11 d'octave, en puissance), puis dans le temps
    void push (const Telemetry& t)
    {
        std::array<float, Telemetry::kSpec> b {}, k {}, c {};
        for (int i = 0; i < Telemetry::kSpec; ++i)
        {
            const auto s = (size_t) i;
            b[s] = t.specBeforeDb[s].load (std::memory_order_relaxed);
            k[s] = t.specKeyDb[s].load (std::memory_order_relaxed);
            c[s] = t.specGrDb[s].load (std::memory_order_relaxed);
        }
        smooth (b, 1.2f, true);          // assez fin pour séparer les harmoniques de la basse
        smooth (k, 7.0f, true);          // le kick : une forme générale
        smooth (c, 1.0f, false);
        for (size_t s = 0; s < (size_t) Telemetry::kSpec; ++s)
        {
            follow (before[s], b[s]);
            follow (key[s], k[s]);
            gr[s] = jmax (c[s], gr[s] - 1.5f);              // la coupe suit la vraie, et retombe en douceur
        }
        stylize();
    }

    void paint (Graphics& g) override
    {
        const float W = (float) getWidth(), H = (float) getHeight();
        const auto inkC = enabled ? col::ink : col::ink.withAlpha (0.35f);
        auto yDb  = [&] (float db) { return 10.0f + jlimit (0.0f, 60.0f, -db) / 60.0f * (H - 32.0f); };   // 0 → −60 dB
        auto yCut = [&] (float d)  { return 8.0f + jlimit (0.0f, (H - 30.0f) / 4.0f, d) * 4.0f; };       // 4 px par dB coupé

        std::vector<Point<float>> pb, pa, pk, pc;
        for (int n = 0; n < kDisp; ++n)
        {
            const float x = 6.0f + (W - 12.0f) * (float) n / (float) (kDisp - 1);
            const auto s = (size_t) n;
            pb.push_back ({ x, yDb (dBefore[s]) });
            pa.push_back ({ x, yDb (dAfter[s]) });
            pk.push_back ({ x, yDb (dKey[s]) });
            pc.push_back ({ x, yCut (dCut[s]) });
        }

        // les coupes : des encoches nettes qui descendent d'une ligne plate, l'intérieur en papier
        const Path cut = smoothPath (pc);
        Path area (cut);
        area.lineTo (pc.back().x, 8.0f);
        area.lineTo (pc.front().x, 8.0f);
        area.closeSubPath();
        g.setColour (col::paper);
        g.fillPath (area);
        g.setColour (inkC);
        g.strokePath (cut, PathStrokeType (2.0f, PathStrokeType::curved, PathStrokeType::rounded));

        // la basse avant (trait fin), le kick (pointillé), la basse après (trait de 3 px)
        g.setColour (col::ink.withAlpha (enabled ? 0.4f : 0.2f));
        g.strokePath (smoothPath (pb), PathStrokeType (1.5f, PathStrokeType::curved, PathStrokeType::rounded));
        dottedLine (g, smoothPath (pk), inkC, 1.5f);
        g.setColour (inkC);
        g.strokePath (smoothPath (pa), PathStrokeType (3.0f, PathStrokeType::curved, PathStrokeType::rounded));

        // la bande du spectral : deux pointillés verticaux, qu'on glisse
        for (int k = 0; k < 2; ++k)
        {
            const float x = xF (value (k == 0 ? pLow : pHigh));
            Path v;
            v.startNewSubPath (x, 4.0f);
            v.lineTo (x, H - 18.0f);
            dottedLine (g, v, col::ink, (hovered == k || dragging == k) ? 2.6f : 1.5f);
        }

        g.setColour (col::ink);
        g.setFont (mono (11.0f));
        const std::pair<double, const char*> ticks[] = { { 50.0, "50" }, { 100.0, "100" }, { 200.0, "200" },
                                                         { 500.0, "500" }, { 1000.0, "1k" }, { 2000.0, "2k" } };
        for (auto& [f, s] : ticks)
            g.drawSingleLineText (s, roundToInt (xF (f)), roundToInt (H - 4.0f), Justification::horizontallyCentred);
    }

    void mouseMove (const MouseEvent& e) override
    {
        const int h = hit (e.position);
        if (h != hovered) { hovered = h; repaint(); }
        setMouseCursor (h >= 0 ? MouseCursor::LeftRightResizeCursor : MouseCursor::NormalCursor);
    }
    void mouseExit (const MouseEvent&) override { hovered = -1; repaint(); }
    void mouseDown (const MouseEvent& e) override
    {
        dragging = hit (e.position);
        if (auto* prm = param (dragging)) prm->beginChangeGesture();
    }
    void mouseDrag (const MouseEvent& e) override
    {
        auto* prm = param (dragging);
        if (prm == nullptr) return;
        const double f = kFLo * std::pow (kFHi / kFLo, (double) jlimit (0.0f, 1.0f, (e.position.x - 6.0f) / ((float) getWidth() - 12.0f)));
        double v = prm->getNormalisableRange().snapToLegalValue ((float) f);
        if (dragging == 0) v = jmin (v, value (pHigh) / 1.25);        // garde au moins 1/3 d'octave entre les deux
        else               v = jmax (v, value (pLow) * 1.25);
        prm->setValueNotifyingHost (prm->convertTo0to1 ((float) v));
        repaint();
    }
    void mouseUp (const MouseEvent&) override
    {
        if (auto* prm = param (dragging)) prm->endChangeGesture();
        dragging = -1;
    }
    void mouseDoubleClick (const MouseEvent& e) override
    {
        if (auto* prm = param (hit (e.position)))
        {
            prm->beginChangeGesture();
            prm->setValueNotifyingHost (prm->getDefaultValue());
            prm->endChangeGesture();
        }
    }

private:
    static constexpr double kFLo = 20.0, kFHi = 5000.0;              // l'échelle de la maquette
    float xF (double f) const { return 6.0f + (float) (std::log2 (f / kFLo) / std::log2 (kFHi / kFLo)) * ((float) getWidth() - 12.0f); }
    static double value (RangedAudioParameter* prm) { return prm->convertFrom0to1 (prm->getValue()); }
    RangedAudioParameter* param (int k) const { return k == 0 ? pLow : (k == 1 ? pHigh : nullptr); }
    int hit (Point<float> pt) const
    {
        const float dl = std::abs (pt.x - xF (value (pLow))), dh = std::abs (pt.x - xF (value (pHigh)));
        if (jmin (dl, dh) > 7.0f) return -1;
        return dl <= dh ? 0 : 1;
    }

    // monte vite, retombe en douceur
    static void follow (float& d, float v, float fall = 0.9f) { d = v > d ? d + 0.6f * (v - d) : jmax (v, d - fall); }

    // ---------------------------------------------------------------- le dessin « maquette »
    // On ne montre pas l'analyseur tel quel : on relève les vraies résonances de la basse (fréquence, niveau) et les vraies
    // coupes (fréquence, profondeur, largeur), puis on les redessine proprement. Un pic net par résonance sur un plancher
    // à −62 dB, une encoche nette par coupe ; la basse après = avant − coupe ; le kick, très lissé.
    static constexpr int kDisp = 300;                                                    // points du dessin, 20 Hz → 5 kHz
    static constexpr double kPerOct = (Telemetry::kSpec - 1) / 9.965784284662087;        // points de la télémétrie par octave
    std::array<float, kDisp> dBefore {}, dAfter {}, dKey {}, dCut {};

    struct Bump { double oct; float level, width; };     // oct : octaves au-dessus de 20 Hz

    // maximum local affiné par une parabole (position et hauteur entre deux points)
    template <typename Array>
    static Bump refine (const Array& a, int i, float width)
    {
        const float l = a[(size_t) i - 1], v = a[(size_t) i], r = a[(size_t) i + 1];
        const float den = l - 2.0f * v + r;
        const float d = den < -1.0e-6f ? jlimit (-0.5f, 0.5f, 0.5f * (l - r) / den) : 0.0f;
        return { ((double) i + d) / kPerOct, v - 0.25f * (l - r) * d, width };
    }

    std::vector<Bump> heldPeaks, heldNotches;

    // Suit des bosses d'une image à l'autre : chacune retombe doucement ; une bosse trouvée près d'une bosse tenue
    // (à moins de « near » octave) la remplace si elle est plus haute, sinon la tenue reste et glisse vers elle ;
    // les nouvelles s'ajoutent ; jamais deux bosses voisines en double.
    static void track (std::vector<Bump>& held, const std::vector<Bump>& found, double near, float fall, float drop, size_t keep)
    {
        for (auto& h : held) h.level -= fall;
        for (auto& f : found)
        {
            Bump* best = nullptr;
            for (auto& h : held)
                if (std::abs (h.oct - f.oct) < near && (best == nullptr || std::abs (h.oct - f.oct) < std::abs (best->oct - f.oct))) best = &h;
            if (best == nullptr)              held.push_back (f);
            else if (f.level >= best->level) *best = f;
            else                              best->oct += 0.3 * (f.oct - best->oct);
        }
        std::sort (held.begin(), held.end(), [] (const Bump& x, const Bump& y) { return x.level > y.level; });
        std::vector<Bump> out;
        for (auto& h : held)
        {
            if (h.level < drop || out.size() >= keep) continue;
            bool dup = false;
            for (auto& o : out) dup = dup || std::abs (o.oct - h.oct) < near;
            if (! dup) out.push_back (h);
        }
        held = out;
    }

    void stylize()
    {
        const double span = std::log2 (kFHi / kFLo);
        const int iMax = jmin (Telemetry::kSpec - 2, (int) (span * kPerOct));

        // les résonances de la basse : maxima qui ressortent d'au moins 3 dB sur un tiers d'octave
        std::vector<Bump> peaks;
        for (int i = 1; i < iMax; ++i)
        {
            const float v = before[(size_t) i];
            if (v < -58.0f || v <= before[(size_t) i - 1] || v < before[(size_t) i + 1]) continue;
            float lmin = v, rmin = v;
            for (int j = i - 1; j >= jmax (0, i - 8) && before[(size_t) j] <= v; --j) lmin = jmin (lmin, before[(size_t) j]);
            for (int j = i + 1; j <= jmin (iMax, i + 8) && before[(size_t) j] <= v; ++j) rmin = jmin (rmin, before[(size_t) j]);
            if (v - jmax (lmin, rmin) >= 3.0f) peaks.push_back (refine (before, i, 0.055f));
        }
        track (heldPeaks, peaks, 1.0 / 12.0, 1.0f, -60.0f, 14);

        // les coupes : maxima de plus de 1,5 dB, largeur mesurée à mi-profondeur ; quatre au plus, jamais à moins
        // d'un quart d'octave l'une de l'autre : on lit la coupe d'un coup d'œil
        std::vector<Bump> notches;
        for (int i = 1; i < iMax; ++i)
        {
            const float v = gr[(size_t) i];
            if (v < 1.5f || v < gr[(size_t) i - 1] || v <= gr[(size_t) i + 1]) continue;
            auto half = [&] (int dir)
            {
                for (int j = i + dir, n = 1; j > 0 && j < iMax && n < 24; j += dir, ++n)
                    if (gr[(size_t) j] <= 0.5f * v)
                    {
                        const float x = gr[(size_t) (j - dir)], y = gr[(size_t) j];
                        return (float) n - 1.0f + (x - 0.5f * v) / jmax (1.0e-6f, x - y);
                    }
                return 6.0f;
            };
            const float sigma = jlimit (0.035f, 0.12f, (half (-1) + half (+1)) / (float) kPerOct / 2.355f);
            notches.push_back (refine (gr, i, sigma));
        }
        track (heldNotches, notches, 0.25, 0.75f, 1.0f, 4);

        auto cutAt = [&] (double o)
        {
            float c = 0.0f;
            for (auto& q : heldNotches)
            {
                const double z = (o - q.oct) / q.width;
                if (std::abs (z) < 5.0) c = jmax (c, q.level * (float) std::exp (-0.5 * z * z));
            }
            return c;
        };

        // un pic net par résonance (σ = 0,055 octave) sur un plancher à −62 dB ; après = chaque pic abaissé de la coupe à sa fréquence
        std::vector<double> ampB, ampA;
        for (auto& q : heldPeaks)
        {
            ampB.push_back (std::pow (10.0, 0.1 * (double) q.level));
            ampA.push_back (std::pow (10.0, 0.1 * (double) (q.level - cutAt (q.oct))));
        }
        const double floorP = std::pow (10.0, -6.2);
        for (int n = 0; n < kDisp; ++n)
        {
            const double o = span * n / (kDisp - 1);
            double pb = floorP, pa = floorP;
            for (size_t q = 0; q < heldPeaks.size(); ++q)
            {
                const double z = (o - heldPeaks[q].oct) / heldPeaks[q].width;
                if (std::abs (z) < 5.0)
                {
                    const double e = std::exp (-0.5 * z * z);
                    pb += ampB[q] * e;
                    pa += ampA[q] * e;
                }
            }
            const double ki = jlimit (0.0, (double) Telemetry::kSpec - 1.001, o * kPerOct);
            const int k0 = (int) ki;
            const auto s = (size_t) n;
            dBefore[s] = (float) (10.0 * std::log10 (pb));
            dAfter[s]  = (float) (10.0 * std::log10 (pa));
            dCut[s]    = cutAt (o);
            follow (dKey[s], key[(size_t) k0] + (float) (ki - k0) * (key[(size_t) k0 + 1] - key[(size_t) k0]));
        }
    }

    // lissage gaussien sur l'axe log (24 points par octave), en puissance pour les spectres
    static void smooth (std::array<float, Telemetry::kSpec>& x, float sigma, bool power)
    {
        const int R = (int) std::ceil (3.0f * sigma);
        std::vector<double> w ((size_t) (2 * R + 1));
        for (int j = -R; j <= R; ++j) w[(size_t) (j + R)] = std::exp (-0.5 * (double) (j * j) / (double) (sigma * sigma));
        std::array<double, Telemetry::kSpec> v {};
        for (size_t i = 0; i < v.size(); ++i) v[i] = power ? std::pow (10.0, 0.1 * (double) jmax (-140.0f, x[i])) : (double) x[i];
        for (int i = 0; i < Telemetry::kSpec; ++i)
        {
            double sv = 0.0, sw = 0.0;
            for (int j = -R; j <= R; ++j)
            {
                const int q = i + j;
                if (q < 0 || q >= Telemetry::kSpec) continue;
                sv += w[(size_t) (j + R)] * v[(size_t) q];
                sw += w[(size_t) (j + R)];
            }
            x[(size_t) i] = power ? (float) (10.0 * std::log10 (sv / sw + 1.0e-14)) : (float) (sv / sw);
        }
    }

    RangedAudioParameter *pLow = nullptr, *pHigh = nullptr;
    int hovered = -1, dragging = -1;
};

// ============================================================================= 3 — Shaper : une courbe sur la forme d'onde du kick (1/8)
class ShaperView : public Component, public SettableTooltipClient
{
public:
    std::array<float, Telemetry::kCyc> kMin {}, kMax {};     // forme d'onde du kick sur le cycle (−1..1)
    float playhead = -1.0f, lengthMs = 250.0f;
    bool hasData = false, enabled = true, pencil = false;
    std::function<void (const std::vector<triduck::CurvePoint>&)> onChange;

    std::vector<triduck::CurvePoint> pts = triduck::defaultCurveEighth();

    ShaperView()
    {
        setRepaintsOnMouseActivity (true);
        setTooltip (fr ("Glisse les points · double-clic : ajouter ou retirer un point · glisse un segment pour l'arrondir"));
    }

    void paint (Graphics& g) override
    {
        const auto p = plot();
        const float H = (float) getHeight();
        const bool drawing = ! stroke.empty();
        const auto inkC = enabled && ! drawing ? col::ink : col::ink.withAlpha (0.35f);

        // le kick : sa forme d'onde, lissée, en aplat à 16 %
        if (hasData)
        {
            const float mid = p.getCentreY(), amp = p.getHeight() * 0.46f;
            std::vector<Point<float>> top, bot;
            constexpr int step = 2;
            for (int k = 0; k < Telemetry::kCyc; k += step)
            {
                float hi = 0.0f, lo = 0.0f;
                for (int j = k; j < jmin (k + step, Telemetry::kCyc); ++j)
                {
                    hi = jmax (hi, kMax[(size_t) j]);
                    lo = jmin (lo, kMin[(size_t) j]);
                }
                const float x = xOf (((double) k + 0.5 * step) / (double) Telemetry::kCyc);
                top.push_back ({ x, mid - jlimit (0.0f, 1.0f, hi) * amp });
                bot.push_back ({ x, mid - jlimit (-1.0f, 0.0f, lo) * amp });
            }
            std::reverse (bot.begin(), bot.end());
            Path wave;
            addSmooth (wave, top, true);
            addSmooth (wave, bot, false);
            wave.closeSubPath();
            g.setColour (col::ink.withAlpha (enabled ? 0.16f : 0.08f));
            g.fillPath (wave);
        }

        // la courbe : un trait de 3,5 px
        Path line;
        bool first = true;
        for (float x = xOf (0.0); x <= xOf (1.0) + 0.01f; x += 1.0f)
        {
            const float y = yOf (triduck::curveValue (pts, xNorm (x)));
            if (first) { line.startNewSubPath (x, y); first = false; } else line.lineTo (x, y);
        }
        if (hoverSeg >= 0 && dragPoint < 0 && ! drawing)
        {
            Path seg;
            const auto& a = pts[(size_t) hoverSeg];
            const auto& c = pts[(size_t) hoverSeg + 1];
            for (float x = xOf (a.x); x <= xOf (c.x) + 0.01f; x += 1.0f)
            {
                const float y = yOf (triduck::curveValue (pts, xNorm (x)));
                if (seg.isEmpty()) seg.startNewSubPath (x, y); else seg.lineTo (x, y);
            }
            g.setColour (col::ink.withAlpha (0.15f));
            g.strokePath (seg, PathStrokeType (11.0f, PathStrokeType::curved, PathStrokeType::rounded));
        }
        g.setColour (inkC);
        g.strokePath (line, PathStrokeType (3.5f, PathStrokeType::curved, PathStrokeType::rounded));

        // les points : papier cerclé d'encre
        for (size_t i = 0; i < pts.size(); ++i)
        {
            const Point<float> c (xOf (pts[i].x), yOf (pts[i].y));
            const bool hot = (int) i == hoverPoint || (int) i == dragPoint;
            float gap = 1.0e9f;
            if (i > 0)              gap = jmin (gap, c.getDistanceFrom ({ xOf (pts[i - 1].x), yOf (pts[i - 1].y) }));
            if (i + 1 < pts.size()) gap = jmin (gap, c.getDistanceFrom ({ xOf (pts[i + 1].x), yOf (pts[i + 1].y) }));
            const bool small = ! hot && gap < 14.0f;
            const float r = small ? 4.0f : (hot ? 7.5f : 6.0f);
            g.setColour (col::paper);
            g.fillEllipse (c.x - r, c.y - r, 2.0f * r, 2.0f * r);
            g.setColour (inkC);
            g.drawEllipse (c.x - r, c.y - r, 2.0f * r, 2.0f * r, small ? 2.0f : 2.5f);
        }

        // le trait de crayon en cours : un pointillé gras
        if (drawing)
        {
            Path tr;
            bool started = false;
            for (size_t c = 0; c < stroke.size(); ++c)
            {
                if (! drawn (stroke[c])) { started = false; continue; }
                const Point<float> q (p.getX() + (float) c, stroke[c]);
                if (! started) { tr.startNewSubPath (q); started = true; } else tr.lineTo (q);
            }
            dottedLine (g, tr, col::ink, 3.0f);
        }

        // la tête de lecture : un trait de 2 px sur toute la hauteur, un point sur la courbe
        if (playhead >= 0.0f && ! drawing)
        {
            const float x = xOf (playhead);
            g.setColour (inkC);
            g.fillRect (x - 1.0f, 0.0f, 2.0f, H);
            const float y = yOf (triduck::curveValue (pts, playhead));
            g.fillEllipse (x - 7.0f, y - 7.0f, 14.0f, 14.0f);
        }

        if (dragPoint >= 0)                                                  // valeur sous la souris pendant un réglage
        {
            const auto& q = pts[(size_t) dragPoint];
            const String s = num (q.x * lengthMs, 1) + " ms · " + (q.y <= 0.001f ? fr ("−∞ dB") : num (20.0 * std::log10 (q.y), 1) + " dB");
            valueTag (g, s, { jmin (xOf (q.x) + 14.0f, (float) getWidth() - 170.0f), jmax (2.0f, yOf (q.y) - 36.0f) });
        }
    }

    // ------------------------------------------------------------------ souris
    void mouseMove (const MouseEvent& e) override
    {
        const int hp = pencil ? -1 : hitPoint (e.position);
        const int hs = pencil || hp >= 0 ? -1 : hitSegment (e.position);
        if (hp != hoverPoint || hs != hoverSeg) { hoverPoint = hp; hoverSeg = hs; repaint(); }
        setMouseCursor (pencil ? MouseCursor::CrosshairCursor
                      : hp >= 0 ? MouseCursor::DraggingHandCursor
                      : hs >= 0 ? MouseCursor::UpDownResizeCursor
                      : MouseCursor::NormalCursor);
    }

    void mouseExit (const MouseEvent&) override { hoverPoint = hoverSeg = -1; repaint(); }

    void mouseDown (const MouseEvent& e) override
    {
        if (pencil) { beginStroke (e.position); return; }
        dragPoint = hitPoint (e.position);
        dragSeg = dragPoint >= 0 ? -1 : hitSegment (e.position);
    }

    void mouseDrag (const MouseEvent& e) override
    {
        if (pencil) { if (! stroke.empty()) strokeTo (e.position); return; }
        if (dragPoint >= 0)
        {
            auto& q = pts[(size_t) dragPoint];
            const bool edge = dragPoint == 0 || dragPoint == (int) pts.size() - 1;
            if (! edge)
            {
                const float lo = pts[(size_t) dragPoint - 1].x + 0.0005f, hi = pts[(size_t) dragPoint + 1].x - 0.0005f;
                q.x = jlimit (lo, hi, (float) xNorm (e.position.x));
            }
            q.y = jlimit (0.0f, 1.0f, (float) gOf (e.position.y));
            changed();
        }
        else if (dragSeg >= 0)
        {
            auto& a = pts[(size_t) dragSeg];
            const auto& c = pts[(size_t) dragSeg + 1];
            if (std::abs (c.y - a.y) > 0.02f)
            {
                // valeur visée au milieu du segment → arrondi (inverse de curveShape à q = 0,5)
                const double s = jlimit (0.03, 0.97, (gOf (e.position.y) - a.y) / (double) (c.y - a.y));
                const double cc = s >= 0.5 ? (std::log2 (1.0 / (1.0 - s)) - 1.0) / 3.0 : -(std::log2 (1.0 / s) - 1.0) / 3.0;
                a.c = (float) jlimit (-1.0, 1.0, cc);
                changed();
            }
        }
    }

    void mouseUp (const MouseEvent&) override
    {
        if (! stroke.empty())
        {
            fitStroke();
            stroke.clear();
            changed();
        }
        dragPoint = dragSeg = -1;
        repaint();
    }

    void mouseDoubleClick (const MouseEvent& e) override
    {
        if (pencil) return;
        const int hp = hitPoint (e.position);
        if (hp > 0 && hp < (int) pts.size() - 1)
        {
            pts.erase (pts.begin() + hp);              // double-clic sur un point : on le retire
        }
        else if (hp < 0)
        {
            const float x = (float) jlimit (0.001, 0.999, xNorm (e.position.x));
            const float y = jlimit (0.0f, 1.0f, (float) gOf (e.position.y));
            auto it = std::upper_bound (pts.begin(), pts.end(), x, [] (float v, const triduck::CurvePoint& q) { return v < q.x; });
            pts.insert (it, { x, y, 0.0f });          // double-clic ailleurs : nouveau point
        }
        hoverPoint = hoverSeg = -1;
        changed();
    }

    void setPoints (const std::vector<triduck::CurvePoint>& p) { pts = p; repaint(); }

private:
    // Échelle de la maquette : 0 dB à 10 px du haut, −30 dB à 20 px du bas, −∞ à 10 px du bas (linéaire en gain en dessous de −30 dB)
    static constexpr double kG30 = 0.031622776601683794;
    Rectangle<float> plot() const { return { 6.0f, 10.0f, (float) getWidth() - 12.0f, (float) getHeight() - 20.0f }; }
    float  xOf (double xn) const { const auto p = plot(); return p.getX() + p.getWidth() * (float) xn; }
    double xNorm (float x) const { const auto p = plot(); return jlimit (0.0, 1.0, (double) ((x - p.getX()) / p.getWidth())); }
    float  yOf (double gn) const
    {
        const float yTop = 10.0f, y30 = (float) getHeight() - 20.0f, yInf = (float) getHeight() - 10.0f;
        if (gn >= kG30) return yTop + (float) (-20.0 * std::log10 (jmin (1.0, gn)) / 30.0) * (y30 - yTop);
        return y30 + (float) (1.0 - jmax (0.0, gn) / kG30) * (yInf - y30);
    }
    double gOf (float y) const
    {
        const float yTop = 10.0f, y30 = (float) getHeight() - 20.0f, yInf = (float) getHeight() - 10.0f;
        if (y <= y30) return std::pow (10.0, -30.0 * (double) jmax (0.0f, y - yTop) / (double) (y30 - yTop) / 20.0);
        return kG30 * jmax (0.0, 1.0 - (double) (y - y30) / (double) (yInf - y30));
    }

    int hitPoint (Point<float> pt) const
    {
        for (int i = (int) pts.size() - 1; i >= 0; --i)
            if (Point<float> (xOf (pts[(size_t) i].x), yOf (pts[(size_t) i].y)).getDistanceFrom (pt) < 10.0f) return i;
        return -1;
    }

    int hitSegment (Point<float> pt) const
    {
        const auto p = plot();
        if (! p.expanded (4.0f).contains (pt)) return -1;
        const double xn = xNorm (pt.x);
        if (std::abs (yOf (triduck::curveValue (pts, xn)) - pt.y) > 10.0f) return -1;
        for (size_t i = 0; i + 1 < pts.size(); ++i)
            if (xn >= pts[i].x && xn <= pts[i + 1].x) return (int) i;
        return -1;
    }

    // ------------------------------------------------------------------ crayon
    // Pendant le geste : un y par colonne du graphe (kNone : pas dessinée). Au lâcher : quelques points seulement, chaque segment
    // arrondi pour suivre le geste ; aimanté à 0 dB et à −∞ ; ce qui est hors du trait ne bouge pas.
    void beginStroke (Point<float> pos)
    {
        stroke.assign ((size_t) jmax (2, roundToInt (plot().getWidth()) + 1), kNone);
        lastStroke = clampY (pos);
        stroke[(size_t) column (lastStroke.x)] = lastStroke.y;
        repaint();
    }

    void strokeTo (Point<float> pos)
    {
        const auto q = clampY (pos);
        const int c0 = column (lastStroke.x), c1 = column (q.x);
        if (c0 == c1) stroke[(size_t) c1] = q.y;
        else
        {
            const int dir = c1 > c0 ? 1 : -1;
            for (int c = c0; c != c1 + dir; c += dir)
                stroke[(size_t) c] = lastStroke.y + (q.y - lastStroke.y) * (float) (c - c0) / (float) (c1 - c0);
        }
        lastStroke = q;
        repaint();
    }

    int column (float x) const { return jlimit (0, (int) stroke.size() - 1, roundToInt (x - plot().getX())); }
    Point<float> clampY (Point<float> q) const { return { q.x, jlimit (yOf (1.0), yOf (0.0), q.y) }; }

    void fitStroke()
    {
        const auto p = plot();
        const int n = (int) stroke.size();
        int c0 = -1, c1 = -1;
        for (int c = 0; c < n; ++c)
            if (drawn (stroke[(size_t) c])) { if (c0 < 0) c0 = c; c1 = c; }
        if (c0 < 0 || c1 - c0 < 3) return;                                     // un simple clic : rien
        for (int c = c0 + 1, last = c0; c <= c1; ++c)                           // trous (souris rapide) : on relie
            if (drawn (stroke[(size_t) c]))
            {
                for (int k = last + 1; k < c; ++k)
                    stroke[(size_t) k] = stroke[(size_t) last] + (stroke[(size_t) c] - stroke[(size_t) last]) * (float) (k - last) / (float) (c - last);
                last = c;
            }
        if (c0 <= 10)     { for (int c = 0; c < c0; ++c) stroke[(size_t) c] = stroke[(size_t) c0]; c0 = 0; }          // près des bords :
        if (c1 >= n - 11) { for (int c = c1 + 1; c < n; ++c) stroke[(size_t) c] = stroke[(size_t) c1]; c1 = n - 1; }  // jusqu'au bout
        const float yTop = yOf (1.0), yBot = yOf (0.0);
        for (int c = c0; c <= c1; ++c)                                         // aimants : 0 dB, −∞
        {
            auto& y = stroke[(size_t) c];
            if (y <= yTop + 5.0f) y = yTop; else if (y >= yBot - 5.0f) y = yBot;
        }

        std::vector<Point<float>> s;
        for (int c = c0; c <= c1; ++c) s.push_back ({ p.getX() + (float) c, stroke[(size_t) c] });

        // écart (px, au pire) entre le geste et un segment [a, b] arrondi de cc ; et le meilleur arrondi
        auto segErr = [&] (int a, int b, double cc)
        {
            const double ga = gOf (s[(size_t) a].y), gb = gOf (s[(size_t) b].y);
            const double w = jmax (1.0f, s[(size_t) b].x - s[(size_t) a].x);
            double worst = 0.0;
            for (int i = a + 1; i < b; i += 2)
            {
                const double gq = ga + (gb - ga) * triduck::curveShape ((s[(size_t) i].x - s[(size_t) a].x) / w, cc);
                worst = jmax (worst, (double) std::abs (yOf (gq) - s[(size_t) i].y));
            }
            return worst;
        };
        auto bestC = [&] (int a, int b, double& err)
        {
            double bc = 0.0;
            err = segErr (a, b, 0.0);
            if (std::abs (s[(size_t) b].y - s[(size_t) a].y) < 2.0f) return 0.0;     // segment plat : droit
            for (int k = -20; k <= 20; ++k)
            {
                const double e = segErr (a, b, k / 20.0);
                if (e < err - 1.0e-6) { err = e; bc = k / 20.0; }
            }
            return bc;
        };

        // 1) Douglas-Peucker à 6 px  2) on retire les points dont les deux segments, réunis et arrondis,
        // restent à moins de 5 px du geste  3) au plus 6 points intérieurs
        std::vector<int> idx { 0, (int) s.size() - 1 };
        {
            std::vector<char> keep (s.size(), 0);
            keep.front() = keep.back() = 1;
            std::vector<std::pair<int, int>> todo { { 0, (int) s.size() - 1 } };
            while (! todo.empty())
            {
                const auto [a, b] = todo.back();
                todo.pop_back();
                if (b <= a + 1) continue;
                const auto A = s[(size_t) a], B = s[(size_t) b];
                float best = -1.0f;
                int bi = a;
                for (int i = a + 1; i < b; ++i)
                {
                    Point<float> onLine;
                    const float d = Line<float> (A, B).getDistanceFromPoint (s[(size_t) i], onLine);
                    if (d > best) { best = d; bi = i; }
                }
                if (best > 6.0f) { keep[(size_t) bi] = 1; todo.push_back ({ a, bi }); todo.push_back ({ bi, b }); }
            }
            idx.clear();
            for (size_t i = 0; i < s.size(); ++i) if (keep[i]) idx.push_back ((int) i);
        }
        for (;;)
        {
            int bestK = -1;
            double bestE = 1.0e9;
            for (size_t k = 1; k + 1 < idx.size(); ++k)
            {
                double e = 0.0;
                bestC (idx[k - 1], idx[k + 1], e);
                if (e < bestE) { bestE = e; bestK = (int) k; }
            }
            if (bestK < 0 || (bestE > 5.0 && idx.size() <= 8)) break;
            idx.erase (idx.begin() + bestK);
        }

        std::vector<triduck::CurvePoint> fit;
        for (size_t k = 0; k < idx.size(); ++k)
        {
            double e = 0.0;
            const double cc = k + 1 < idx.size() ? bestC (idx[k], idx[k + 1], e) : 0.0;
            fit.push_back ({ (float) xNorm (s[(size_t) idx[k]].x), (float) jlimit (0.0, 1.0, gOf (s[(size_t) idx[k]].y)), (float) cc });
        }

        // raccord avec la courbe d'avant, hors du trait
        const float xa = fit.front().x, xb = fit.back().x;
        std::vector<triduck::CurvePoint> out;
        if (c0 > 0)
        {
            for (const auto& q : pts) if (q.x < xa - 0.002f) out.push_back (q);
            out.push_back ({ xa - 0.001f, (float) triduck::curveValue (pts, xa - 0.001), 0.0f });
        }
        for (const auto& q : fit) out.push_back (q);
        if (c1 < n - 1)
        {
            out.back().c = 0.0f;
            out.push_back ({ xb + 0.001f, (float) triduck::curveValue (pts, xb + 0.001), 0.0f });
            for (const auto& q : pts) if (q.x > xb + 0.002f) out.push_back (q);
        }
        std::vector<triduck::CurvePoint> clean;
        for (const auto& q : out)
            if (clean.empty() || q.x > clean.back().x + 0.0004f) clean.push_back (q);
        if (clean.size() < 2) return;
        clean.front().x = 0.0f;
        clean.back().x = 1.0f;
        pts = std::move (clean);
    }

    void changed()
    {
        if (onChange) onChange (pts);
        repaint();
    }

    static constexpr float kNone = -1.0e9f;       // colonne pas (encore) dessinée
    static bool drawn (float y) { return y > -1.0e8f; }
    std::vector<float> stroke;
    Point<float> lastStroke;
    int hoverPoint = -1, hoverSeg = -1, dragPoint = -1, dragSeg = -1;
};

// ============================================================================= Formes du shaper : petits dessins sous le graphe
class ShapeStrip : public Component, public TooltipClient
{
public:
    struct Item { String name, tip; std::vector<triduck::CurvePoint> pts; };
    std::vector<Item> items;
    std::vector<triduck::CurvePoint> current;
    bool enabled = true;
    std::function<void (int)> onPick;

    ShapeStrip() { setRepaintsOnMouseActivity (true); }

    String getTooltip() override { return hover >= 0 && hover < (int) items.size() ? items[(size_t) hover].tip : String(); }

    static bool same (const std::vector<triduck::CurvePoint>& a, const std::vector<triduck::CurvePoint>& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::abs (a[i].x - b[i].x) > 1.0e-3f || std::abs (a[i].y - b[i].y) > 1.0e-3f || std::abs (a[i].c - b[i].c) > 1.0e-3f)
                return false;
        return true;
    }

    void paint (Graphics& g) override
    {
        const auto inkC = enabled ? col::ink : col::ink.withAlpha (0.4f);
        for (int i = 0; i < (int) items.size(); ++i)
        {
            const auto r = cell (i);
            const bool sel = same (items[(size_t) i].pts, current);
            if (sel)
            {
                g.setColour (inkC);
                g.fillRoundedRectangle (r, 12.0f);
            }
            else
            {
                if (i == hover) { g.setColour (col::ink.withAlpha (0.08f)); g.fillRoundedRectangle (r.reduced (1.0f), 11.0f); }
                g.setColour (inkC);
                g.drawRoundedRectangle (r.reduced (1.0f), 11.0f, 2.0f);
            }
            // la courbe en miniature : temps « au carré » (l'attaque prend de la place), gain en dB comme le graphe
            const auto a = r.reduced (12.0f, 8.0f);
            Path path;
            for (int k = 0; k <= 64; ++k)
            {
                const double u = k / 64.0;
                const float x = a.getX() + (float) u * a.getWidth();
                const float y = a.getY() + yNorm (triduck::curveValue (items[(size_t) i].pts, u * u)) * a.getHeight();
                if (k == 0) path.startNewSubPath (x, y); else path.lineTo (x, y);
            }
            g.setColour (sel ? col::paper : inkC);
            g.strokePath (path, PathStrokeType (2.2f, PathStrokeType::curved, PathStrokeType::rounded));
            g.setFont (mono (10.5f, true));
            g.drawText (items[(size_t) i].name, r.reduced (10.0f, 5.0f), Justification::bottomRight, false);
        }
    }

    void mouseMove (const MouseEvent& e) override { setHover (hit (e.position)); }
    void mouseExit (const MouseEvent&) override { setHover (-1); }
    void mouseUp (const MouseEvent& e) override
    {
        const int i = hit (e.position);
        if (i >= 0 && onPick) onPick (i);
    }

private:
    Rectangle<float> cell (int i) const
    {
        const int n = jmax (1, (int) items.size());
        const float gap = 12.0f, w = ((float) getWidth() - gap * (float) (n - 1)) / (float) n;
        return { (float) i * (w + gap), 0.0f, w, (float) getHeight() };
    }
    int hit (Point<float> p) const
    {
        for (int i = 0; i < (int) items.size(); ++i) if (cell (i).contains (p)) return i;
        return -1;
    }
    void setHover (int h)
    {
        if (h == hover) return;
        hover = h;
        setMouseCursor (h >= 0 ? MouseCursor::PointingHandCursor : MouseCursor::NormalCursor);
        repaint();
    }
    static float yNorm (double gv)              // 0 dB en haut, −30 dB aux 4/5, −∞ en bas
    {
        constexpr double g30 = 0.031622776601683794;
        if (gv >= g30) return (float) (-20.0 * std::log10 (jmin (1.0, gv)) / 30.0 * 0.8);
        return (float) (0.8 + 0.2 * (1.0 - jmax (0.0, gv) / g30));
    }

    int hover = -1;
};

// ============================================================================= Tiroir : la basse qui reste pendant le kick, en relief (3:4)
// À chaque kick, le moteur envoie la sortie, la basse sèche et la clé autour de l'attaque (~3 kHz). On en tire
// 18 bandes de 30 à 300 Hz × 9 instants de 0 à 200 ms (démodulation gaussienne, ≈ 1/2 octave, fenêtre tournée vers
// l'après : l'instant 0 parle de ce qui suit l'attaque), moyennés sur les derniers kicks : une image stable. Un relief
// par instant (devant : l'attaque), la hauteur = la basse après Duduck, en orange là où le kick joue en même temps.
class Spectro3D : public Component, public SettableTooltipClient
{
public:
    static constexpr int kF = 18, kT = 9;
    static constexpr double kF0 = 30.0, kF1 = 300.0, kTmaxMs = 200.0;
    bool hasData = false;

    Spectro3D()
    {
        for (auto& row : dOut) row.fill (-60.0f);
        for (auto& row : dKey) row.fill (-60.0f);
        setTooltip (fr ("La basse après Duduck pendant le kick : devant, l'attaque ; derrière, 200 ms plus tard. "
                        "En orange : de la basse restée là où le kick joue au même moment."));
    }

    // Relit la dernière capture ; false si une autre est arrivée pendant la lecture (on réessaiera)
    bool analyze (const Telemetry& t, int expected)
    {
        const int len = jlimit (0, Telemetry::kTf, t.tfLen.load (std::memory_order_relaxed));
        const int pre = t.tfPre.load (std::memory_order_relaxed);
        const double fd = (double) t.tfRate.load (std::memory_order_relaxed);
        if (len < 64 || fd < 100.0) return true;
        xo.resize ((size_t) len); xd.resize ((size_t) len); xk.resize ((size_t) len);
        for (int j = 0; j < len; ++j)
        {
            const auto c = (size_t) j;
            xo[c] = t.tfOut[c].load (std::memory_order_relaxed);
            xd[c] = t.tfDry[c].load (std::memory_order_relaxed);
            xk[c] = t.tfKey[c].load (std::memory_order_relaxed);
        }
        if (t.tfCount.load (std::memory_order_acquire) != expected) return false;

        if (std::abs (fd - basesFd) > 1.0e-6 || len != basesLen) prepareBases (fd, len);
        for (int f = 0; f < kF; ++f)
        {
            const double st = fd / (kTwoPi * 0.2 * bandHz (f));          // écart type de la fenêtre (échantillons)
            const int R = (int) std::ceil (3.0 * st);
            const auto& cs = cosT[(size_t) f];
            const auto& sn = sinT[(size_t) f];
            for (int ti = 0; ti < kT; ++ti)
            {
                const double nc = pre + kTmaxMs * 0.001 * fd * ti / (kT - 1.0);
                const int a = jmax (0, (int) std::floor (nc - R)), b = jmin (len - 1, (int) std::ceil (nc + R));
                double ro = 0, io = 0, rd = 0, id = 0, rk = 0, ik = 0, sw = 0;
                for (int j = a; j <= b; ++j)
                {
                    const double u = (j - nc) / (j < nc ? 0.35 * st : st), w = std::exp (-0.5 * u * u);
                    const double c = cs[(size_t) j], s = sn[(size_t) j];
                    ro += w * xo[(size_t) j] * c; io -= w * xo[(size_t) j] * s;
                    rd += w * xd[(size_t) j] * c; id -= w * xd[(size_t) j] * s;
                    rk += w * xk[(size_t) j] * c; ik -= w * xk[(size_t) j] * s;
                    sw += w;
                }
                const double nrm = sw > 0.0 ? 1.0 / (sw * sw) : 0.0;
                const double po = (ro * ro + io * io) * nrm, pd = (rd * rd + id * id) * nrm, pk = (rk * rk + ik * ik) * nrm;
                auto avg = [this] (double& e, double v) { e = captures == 0 ? v : 0.65 * e + 0.35 * v; };
                avg (eOut[(size_t) ti][(size_t) f], po);
                avg (eDry[(size_t) ti][(size_t) f], pd);
                avg (eKey[(size_t) ti][(size_t) f], pk);
            }
        }
        ++captures;

        double refD = 0.0, refK = 0.0;
        for (int ti = 0; ti < kT; ++ti)
            for (int f = 0; f < kF; ++f)
            {
                refD = jmax (refD, eDry[(size_t) ti][(size_t) f], eOut[(size_t) ti][(size_t) f]);
                refK = jmax (refK, eKey[(size_t) ti][(size_t) f]);
            }
        hasData = refD > 1.0e-10 || refK > 1.0e-10;
        for (int ti = 0; ti < kT; ++ti)
            for (int f = 0; f < kF; ++f)
            {
                const auto a = (size_t) ti, b = (size_t) f;
                dOut[a][b] = refD > 1.0e-10 ? (float) jlimit (-60.0, 0.0, 10.0 * std::log10 (eOut[a][b] / refD + 1.0e-30)) : -60.0f;
                dKey[a][b] = refK > 1.0e-10 ? (float) jlimit (-60.0, 0.0, 10.0 * std::log10 (eKey[a][b] / refK + 1.0e-30)) : -60.0f;
            }
        repaint();
        return true;
    }

    void paint (Graphics& g) override
    {
        const float Wd = (float) getWidth(), H = (float) getHeight();
        const float xL = 4.0f, xR = Wd - 44.0f, yFront = H - 30.0f, yBack = H * 0.36f, hMax = H * 0.3f;
        const float cx = 0.5f * (xL + xR), wF = xR - xL, scBack = 0.72f;


        for (int ti = kT - 1; ti >= 0; --ti)          // de l'arrière vers l'avant : chaque relief cache ceux de derrière
        {
            const float d = (float) ti / (float) (kT - 1), sc = 1.0f - (1.0f - scBack) * d;
            const float base = yFront - d * (yFront - yBack), w = wF * sc, left = cx - 0.5f * w;
            auto xAt = [&] (int f) { return left + w * (float) f / (float) (kF - 1); };
            auto hOf = [&] (float db) { return jlimit (0.0f, 1.0f, (db + 36.0f) / 36.0f) * hMax * sc; };
            std::vector<Point<float>> pb;
            for (int f = 0; f < kF; ++f) pb.push_back ({ xAt (f), base - hOf (dOut[(size_t) ti][(size_t) f]) });
            Path ridge;
            ridge.startNewSubPath (left, base);
            addSmooth (ridge, pb, false);
            ridge.lineTo (left + w, base);
            ridge.closeSubPath();
            ColourGradient grad (shade (ti, 0), left, 0.0f, shade (ti, kF - 1), left + w, 0.0f, false);
            for (int f = 1; f < kF - 1; ++f) grad.addColour ((double) f / (kF - 1), shade (ti, f));
            g.setGradientFill (grad);
            g.fillPath (ridge);
            g.setColour (col::ink.withAlpha (0.22f));                    // le pied du relief, pour séparer les tranches
            g.drawLine (left, base, left + w, base, 1.2f);
            g.setColour (col::ink.withAlpha (hasData ? 1.0f : 0.3f));
            g.strokePath (smoothPath (pb), PathStrokeType (3.0f - 1.2f * d, PathStrokeType::curved, PathStrokeType::rounded));
            if (ti == 0 || ti == kT / 2 || ti == kT - 1)
            {
                g.setColour (col::ink);
                g.setFont (mono (10.0f));
                g.drawSingleLineText (ti == 0 ? "0 ms" : (ti == kT - 1 ? "200 ms" : "100"), roundToInt (left + w + 6.0f), roundToInt (pb.back().y + 4.0f));
            }
        }

        g.setColour (col::ink);
        g.setFont (mono (10.0f));
        const std::pair<double, const char*> ticks[] = { { 40.0, "40" }, { 80.0, "80" }, { 160.0, "160 Hz" } };
        for (const auto& [f, s] : ticks)
        {
            const float x = xL + wF * (float) (std::log (f / kF0) / std::log (kF1 / kF0));
            g.drawSingleLineText (s, roundToInt (x), roundToInt (yFront + 17.0f), Justification::horizontallyCentred);
        }

        if (! hasData)
        {
            const String s = fr ("en attente d'un kick");
            const auto f = mono (12.0f, true);
            const auto r = Rectangle<float> (0.0f, 0.0f, textWidth (f, s) + 24.0f, 28.0f).withCentre ({ Wd * 0.5f, H * 0.42f });
            g.setColour (col::paper);
            g.fillRoundedRectangle (r, 14.0f);
            g.setColour (col::ink);
            g.drawRoundedRectangle (r.reduced (1.0f), 13.0f, 2.0f);
            g.setFont (f);
            g.drawText (s, r, Justification::centred, false);
        }
    }

private:
    static constexpr double kTwoPi = 6.283185307179586;
    static double bandHz (int f) { return kF0 * std::pow (kF1 / kF0, f / (kF - 1.0)); }

    // papier, et orange là où il reste de la basse (> −30 dB) pendant que le kick joue (> −18 dB)
    Colour shade (int ti, int f) const
    {
        if (! hasData) return col::paper;
        const float b = jlimit (0.0f, 1.0f, (dOut[(size_t) ti][(size_t) f] + 30.0f) / 18.0f);
        const float k = jlimit (0.0f, 1.0f, (dKey[(size_t) ti][(size_t) f] + 18.0f) / 12.0f);
        return col::paper.interpolatedWith (col::hot, 0.92f * b * k);
    }

    void prepareBases (double fd, int len)
    {
        basesFd = fd; basesLen = len;
        for (int f = 0; f < kF; ++f)
        {
            auto& cs = cosT[(size_t) f];
            auto& sn = sinT[(size_t) f];
            cs.resize ((size_t) len); sn.resize ((size_t) len);
            const double w = kTwoPi * bandHz (f) / fd;
            for (int j = 0; j < len; ++j) { cs[(size_t) j] = (float) std::cos (w * j); sn[(size_t) j] = (float) std::sin (w * j); }
        }
    }

    std::array<std::array<double, kF>, kT> eOut {}, eDry {}, eKey {};
    std::array<std::array<float, kF>, kT> dOut {}, dKey {};
    std::array<std::vector<float>, kF> cosT, sinT;
    std::vector<float> xo, xd, xk;
    double basesFd = 0.0;
    int basesLen = 0, captures = 0;
};

// ============================================================================= Flèche du tiroir : un rond cerclé d'encre, sur le bord droit
class DrawerArrow : public Button
{
public:
    bool open = false;
    DrawerArrow() : Button ("tiroir") { setTooltip (fr ("Basse restante : la basse qui reste pendant le kick, en relief, et le test de calage du sidechain")); }

    void paintButton (Graphics& g, bool over, bool down) override
    {
        const auto r = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (over || down ? col::ink : col::paper);
        g.fillEllipse (r);
        g.setColour (col::ink);
        g.drawEllipse (r, 2.0f);
        const auto c = r.getCentre();
        const float dir = open ? -1.0f : 1.0f;              // fermé : ›   ouvert : ‹
        Path p;
        p.startNewSubPath (c.x - 2.5f * dir, c.y - 5.0f);
        p.lineTo (c.x + 2.5f * dir, c.y);
        p.lineTo (c.x - 2.5f * dir, c.y + 5.0f);
        g.setColour (over || down ? col::paper : col::ink);
        g.strokePath (p, PathStrokeType (2.2f, PathStrokeType::curved, PathStrokeType::rounded));
    }
};

// ============================================================================= Formats et préréglages
std::function<String (double)> fmtPlain()         { return [] (double v) { return num (v, 1); }; }
std::function<String (double)> fmtMs (int dec)    { return [dec] (double v) { return num (v, dec) + " ms"; }; }
std::function<String (double)> fmtPct()           { return [] (double v) { return num (v, 0) + " %"; }; }

struct Preset { const char* name; std::vector<std::pair<const char*, float>> values; };

const std::vector<Preset>& presets()
{
    static const std::vector<Preset> list {
        { "Kick \xe2\x86\x92 808 / Basse", { { ids::scGain, 0 }, { ids::compOn, 1 }, { ids::compInt, 40 },
                                        { ids::specOn, 1 }, { ids::specDepth, 5 }, { ids::specSharp, 70 }, { ids::specRel, 40 },
                                        { ids::specLow, 25 }, { ids::specHigh, 400 }, { ids::shOn, 1 }, { ids::shDepth, 100 } } },
        { "Kick + Basse \xe2\x86\x92 Pads", { { ids::scGain, 0 }, { ids::compOn, 1 }, { ids::compInt, 52 },
                                        { ids::specOn, 1 }, { ids::specDepth, 5.5f }, { ids::specSharp, 40 }, { ids::specRel, 140 },
                                        { ids::specLow, 30 }, { ids::specHigh, 600 }, { ids::shOn, 1 }, { ids::shDepth, 70 } } },
        { "Kick \xe2\x86\x92 Synth\xc3\xa9s", { { ids::scGain, 0 }, { ids::compOn, 1 }, { ids::compInt, 44 },
                                        { ids::specOn, 1 }, { ids::specDepth, 5 }, { ids::specSharp, 75 }, { ids::specRel, 40 },
                                        { ids::specLow, 40 }, { ids::specHigh, 300 }, { ids::shOn, 1 }, { ids::shDepth, 100 } } },
    };
    return list;
}

// Formes du shaper pour une courbe de 1/8 (x : fraction de la croche, y : gain, c : arrondi)
struct Shape { const char* name; const char* tip; std::vector<triduck::CurvePoint> pts; };
const std::vector<Shape>& shapeList()
{
    static const std::vector<Shape> list {
        { "s\xc3\xa8" "che", "S\xc3\xa8" "che : la basse s'efface le temps de l'attaque du kick, puis revient aussit\xc3\xb4t",
          { { 0.0f, 1.0f, 0.0f }, { 0.002f, 0.0f, 0.0f }, { 0.008f, 0.0f, 0.0f }, { 0.06f, 1.0f, -0.3f }, { 1.0f, 1.0f, 0.0f } } },
        { "courte", "Courte (d\xc3\xa9" "faut) : coupe nette, retour en 34 ms \xc3\xa0 120 BPM", triduck::defaultCurveEighth() },
        { "longue", "Longue : la basse revient doucement, sur tout le corps du kick",
          { { 0.0f, 1.0f, 0.0f }, { 0.003f, 0.0f, 0.0f }, { 0.03f, 0.0f, 0.0f }, { 0.32f, 1.0f, 0.4f }, { 1.0f, 1.0f, 0.0f } } },
        { "pompe", "Pompe : le pompage classique, sur toute la croche",
          { { 0.0f, 1.0f, 0.0f }, { 0.005f, 0.0f, 0.0f }, { 0.85f, 1.0f, 0.6f }, { 1.0f, 1.0f, 0.0f } } },
    };
    return list;
}

// Maintien d'une crête ~0,7 s puis retombée lente (lisible à 120 BPM)
void holdPeak (float& held, int& frames, float v, float fall)
{
    if (v >= held) { held = v; frames = 40; }
    else if (frames > 0) --frames;
    else held = jmax (v, held - fall);
}

} // namespace

// ============================================================================= Contenu : 1200 × 800 au minimum (1516 avec le tiroir), fluide au-delà
// marges 28 / 26 ; en-tête de 54 px ; colonne du comp de 300 px ; spectral et shaper se partagent la hauteur ; écart 16
struct TriDuckEditor::Content : public Component
{
    static constexpr float kDrawerW = 300.0f;

    explicit Content (TriDuckAudioProcessor& p)
        : proc (p), st (p.apvts),
          compToggle ("1", "Comp", col::comp),
          specToggle ("2", "Spectral", col::spec),
          shToggle   ("3", "Shaper", col::shaper),
          specView (st),
          kInt (st, ids::compInt,   fr ("Intensité"), col::comp,   fmtPct()),
          kDep (st, ids::specDepth, "Profondeur",     col::spec,   fmtPlain()),
          kShp (st, ids::specSharp, fr ("Détail"),    col::spec,   fmtPct()),
          kRel (st, ids::specRel,   "Release",        col::spec,   fmtMs (0)),
          kShD (st, ids::shDepth,   "Profondeur",     col::shaper, fmtPct()),
          fGain (st, ids::scGain,   "Gain SC",        [] (double v) { return (v > 0.05 ? "+" : "") + num (v, 0) + " dB"; })
    {
        setLookAndFeel (&look);
        setOpaque (true);

        for (auto* c : std::initializer_list<Component*> { &compToggle, &specToggle, &shToggle, &compView, &specView, &shaper, &shapes,
                                                           &spectro, &kInt, &kDep, &kShp, &kRel, &kShD, &fGain, &preset, &modeLin,
                                                           &modeLive, &osBox, &delta, &bypass, &pencil, &calTest, &arrow })
            addAndMakeVisible (c);
        spectro.setVisible (false);
        calTest.setVisible (false);

        preset.getProperties().set ("dark", true);        // le préréglage : pastille pleine
        preset.setColour (ComboBox::textColourId, col::paper);
        osBox.getProperties().set ("mono", true);
        osBox.setJustificationType (Justification::centred);
        aComp = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (st, ids::compOn, compToggle);
        aSpec = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (st, ids::specOn, specToggle);
        aSh   = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (st, ids::shOn, shToggle);

        // En-tête : préréglage, Linéaire / Live, suréchantillonnage, gain SC, Delta, Bypass
        int i = 1;
        for (auto& pr : presets()) preset.addItem (fr (pr.name), i++);
        preset.setTextWhenNothingSelected (fr ("Personnalisé"));
        preset.onChange = [this]
        {
            const int k = preset.getSelectedId() - 1;
            if (k >= 0 && k < (int) presets().size()) apply (presets()[(size_t) k]);
        };
        modeLin.setTooltip (fr ("Linéaire, comme soothe : filtres à phase linéaire, aucune rotation de phase sur la basse. "
                                "≈ 80 ms de latence, compensée par la DAW."));
        modeLive.setTooltip (fr ("Live : aucune latence, pour jouer en direct (spectral par cloches, sans anticipation)."));
        modeLin.onClick  = [this] { setLive (false); };
        modeLive.onClick = [this] { setLive (true); };
        i = 1;
        for (const char* o : { "x1", "x2", "x4", "x8", "x16" }) osBox.addItem (o, i++);
        osBox.setTooltip (fr ("Suréchantillonnage de l'étage de gain : évite le repliement des baisses très rapides"));
        aOs = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment> (st, ids::os, osBox);
        for (auto* b : { &bypass, &delta })
        {
            b->setClickingTogglesState (true);
            b->getProperties().set ("warn", true);       // allumé : pastille brique, ce qu'on entend change
        }
        bypass.setTooltip (fr ("Bypass : la basse d'origine, sans traitement (même latence, sans clic). "
                               "C'est aussi le bouton marche / arrêt de la DAW."));
        delta.setTooltip (fr ("Delta : n'écoute que ce que Duduck retire de la basse"));
        aBypass = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (st, ids::ab, bypass);
        aDelta  = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (st, ids::delta, delta);
        fGain.setTooltip (fr ("Gain de la clé : monte-le si le kick est trop faible pour déclencher"));

        // Shaper : crayon, formes dessinées
        pencil.setClickingTogglesState (true);
        pencil.setTooltip (fr ("Crayon : dessine la courbe d'un geste, Duduck la simplifie en quelques points"));
        pencil.onClick = [this] { shaper.pencil = pencil.getToggleState(); shaper.repaint(); };
        shaper.onChange = [this] (const std::vector<triduck::CurvePoint>& pts)
        {
            proc.setCurve (pts);
            shapes.current = pts;
            shapes.repaint();
        };
        shaper.setPoints (proc.getCurve());
        shapes.current = proc.getCurve();
        for (auto& sh : shapeList()) shapes.items.push_back ({ fr (sh.name), fr (sh.tip), sh.pts });
        shapes.items.push_back ({ "auto", fr ("Auto : calée sur ce qui reste de la basse après le comp et le spectral "
                                              "(mesuré sur les derniers kicks)"), autoCurve() });
        shapes.onPick = [this] (int k) { pickShape (k); };
        lastCurveVersion = proc.getCurveVersion();

        // Tiroir : la flèche, le test de calage
        arrow.onClick = [this] { if (onDrawer) onDrawer (! drawerOpen); };
        calTest.setClickingTogglesState (true);
        calTest.setTooltip (fr ("Mesure l'écart entre le kick du sidechain et une copie du kick posée sur cette piste"));
        calTest.onClick = [this]
        {
            proc.getTelemetry().calibWanted.store (calTest.getToggleState());
            repaint (calArea());
        };

        const String fine = fr (" · Maj : réglage fin · double-clic : défaut");
        kInt.slider.setTooltip (fr ("Plus haut : le comp attrape le kick plus tôt et le tient plus longtemps (seuil 0 → −50 dB). "
                                    "Mix fixé à 50 % : 6 dB de baisse au plus") + fine);
        kDep.slider.setTooltip (fr ("Seuil du mode Hard : plus haut, plus de résonances du kick le dépassent et sont coupées") + fine);
        kShp.slider.setTooltip (fr ("Bas : coupes larges et douces. Haut : seulement les résonances nettes, coupes étroites") + fine);
        kRel.slider.setTooltip (fr ("Vitesse de retour après le kick (à 50 Hz ; plus rapide dans l'aigu). L'attaque est au plus rapide.") + fine);
        kShD.slider.setTooltip (fr ("Profondeur de la courbe : 100 % = la courbe telle quelle, 0 % = rien") + fine);

        proc.getTelemetry().displayWanted.store (true);     // le moteur calcule ce qui est affiché
        intParam    = st.getRawParameterValue (ids::compInt);
        compOnParam = st.getRawParameterValue (ids::compOn);
        specOnParam = st.getRawParameterValue (ids::specOn);
        shOnParam   = st.getRawParameterValue (ids::shOn);
        liveParam   = st.getRawParameterValue (ids::live);
        lowParam    = st.getRawParameterValue (ids::specLow);
        highParam   = st.getRawParameterValue (ids::specHigh);
        syncControls();
    }

    ~Content() override
    {
        auto& t = proc.getTelemetry();
        t.displayWanted.store (false);
        t.calibWanted.store (false);
        setLookAndFeel (nullptr);
    }

    std::function<void (bool)> onDrawer;

    void setDrawerOpen (bool open)
    {
        drawerOpen = open;
        arrow.open = open;
        spectro.setVisible (open);
        calTest.setVisible (open);
        if (! open && calTest.getToggleState())
        {
            calTest.setToggleState (false, dontSendNotification);
            proc.getTelemetry().calibWanted.store (false);
        }
        resized();
        repaint();
    }

    // --- disposition -----------------------------------------------------------------------
    void resized() override
    {
        const float cw = (float) getWidth(), ch = (float) getHeight();
        const float right = cw - 28.0f;
        const float mainRight = drawerOpen ? right - kDrawerW - 16.0f : right;
        const float hp = std::floor ((ch - 98.0f - 26.0f - 16.0f) * 0.5f);
        rComp   = { 28.0f, 98.0f, 300.0f, ch - 98.0f - 26.0f };
        rSpec   = { 344.0f, 98.0f, mainRight - 344.0f, hp };
        rSh     = { 344.0f, 98.0f + hp + 16.0f, mainRight - 344.0f, ch - 26.0f - (98.0f + hp + 16.0f) };
        rDrawer = { right - kDrawerW, 98.0f, kDrawerW, ch - 98.0f - 26.0f };

        const auto pf = sans (14.0f, W::semibold), mf = mono (14.0f, true);
        auto pillW = [] (const Font& f, const String& s) { return (int) std::ceil (textWidth (f, s)) + 36; };   // 16 + 2 de chaque côté

        // en-tête, aligné à droite : Bypass, Delta, gain SC, x1, Linéaire / Live, préréglage (écart 14, 6 entre les modes)
        int x = (int) right - (int) std::ceil (textWidth (mf, "88 ms"));
        auto place = [&] (Component& c, int w) { x -= 14 + w; c.setBounds (x, 34, w, 38); };
        place (bypass, pillW (pf, "Bypass"));
        place (delta, pillW (pf, "Delta"));
        place (fGain, pillW (mf, fr ("SC −24 dB")));
        place (osBox, pillW (mf, "x16"));
        x -= 14;
        const int wLive = pillW (pf, "Live"), wLin = pillW (pf, fr ("Linéaire"));
        x -= wLive;     modeLive.setBounds (x, 34, wLive, 38);
        x -= 6 + wLin;  modeLin.setBounds (x, 34, wLin, 38);
        float presetText = textWidth (pf, fr ("Personnalisé"));
        for (auto& pr : presets()) presetText = jmax (presetText, textWidth (pf, fr (pr.name)));
        const int wPre = (int) std::ceil (presetText) + 60;
        x -= 14 + wPre;
        preset.setBounds (x, 34, wPre, 38);

        // 1 — comp : la vue verticale remplit la colonne, le potard en bas
        const int kH = Knob::heightFor (56);
        compToggle.setBounds (50, 120, (int) std::ceil (compToggle.idealWidth()), 40);
        const int kTop = (int) rComp.getBottom() - 20 - kH;
        compView.setBounds (50, 300, 256, kTop - 14 - 300);
        kInt.setDiameter (56);
        { const int w = kInt.idealWidth() + 28; kInt.setBounds (178 - w / 2, kTop, w, kH); }

        // 2 — spectral : trois potards sous le grand chiffre, le spectre à droite
        specToggle.setBounds (366, 118, (int) std::ceil (specToggle.idealWidth()), 40);
        const int k52 = Knob::heightFor (52);
        layoutRow ({ &kDep, &kShp, &kRel }, 366, 620, (int) rSpec.getBottom() - 20 - k52, 52);
        specView.setBounds (634, 118, (int) rSpec.getRight() - 22 - 634, (int) rSpec.getBottom() - 22 - 118);

        // 3 — shaper : le graphe, les formes dessinées dessous, la profondeur à droite
        const int ys = (int) rSh.getY(), bottom = (int) rSh.getBottom() - 22;
        shToggle.setBounds (366, ys + 33, (int) std::ceil (shToggle.idealWidth()), 40);
        shCapX = 366 + (int) std::ceil (shToggle.idealWidth()) + 16;
        const int gx1 = (int) rSh.getRight() - 22 - 112 - 18;
        const int wPen = pillW (pf, "Crayon");
        pencil.setBounds (gx1 - wPen, ys + 34, wPen, 38);
        const int thumbs = 46;
        shapes.setBounds (366, bottom - thumbs, gx1 - 366, thumbs);
        shaper.setBounds (366, ys + 89, gx1 - 366, bottom - thumbs - 12 - (ys + 89));
        kShD.setDiameter (56);
        {
            const int w = kShD.idealWidth() + 28, cx = gx1 + 18 + 56, cy = (ys + 89 + bottom) / 2;
            kShD.setBounds (cx - w / 2, cy - kH / 2, w, kH);
        }

        // tiroir : le relief en 3:4, la légende, le test de calage
        {
            const int dx = (int) rDrawer.getX() + 22, vw = (int) rDrawer.getWidth() - 44;
            spectro.setBounds (dx, 196, vw, roundToInt ((float) vw * 4.0f / 3.0f));
            calTop = spectro.getBottom() + 44;
            const int wT = pillW (pf, "Tester");
            calTest.setBounds (dx + vw - wT, calTop, wT, 34);
        }
        arrow.setBounds ((int) cw - 28, (int) (rSpec.getBottom() + 8.0f) - 14, 28, 28);
    }

    // une rangée de potards répartis comme « justify-content: space-between » ; marge de 14 px pour les valeurs larges
    void layoutRow (std::initializer_list<Knob*> knobs, int x0, int x1, int y, int d)
    {
        std::vector<int> w;
        int total = 0;
        for (auto* k : knobs) { k->setDiameter (d); w.push_back (k->idealWidth()); total += w.back(); }
        const float gap = knobs.size() > 1 ? (float) (x1 - x0 - total) / (float) (knobs.size() - 1) : 0.0f;
        float x = (float) x0;
        size_t i = 0;
        for (auto* k : knobs)
        {
            const int wi = w[i++];
            k->setBounds (roundToInt (x) - 14, y, wi + 28, Knob::heightFor (d));
            x += (float) wi + gap;
        }
    }

    Rectangle<int> calArea() const
    {
        return Rectangle<float> (rDrawer.getX(), (float) calTop, rDrawer.getWidth(), rDrawer.getBottom() - (float) calTop).toNearestInt();
    }

    // --- le cadre : aplats, nom, grands chiffres, sous-titres, latence, tiroir -------------
    void paint (Graphics& g) override
    {
        g.fillAll (col::paper);
        const bool compOn = compOnParam->load() > 0.5f, specOn = specOnParam->load() > 0.5f, shOn = shOnParam->load() > 0.5f;
        auto block = [&] (Rectangle<float> r, Colour c, bool on)
        {
            g.setColour (on ? c : c.interpolatedWith (col::paper, 0.6f));
            g.fillRoundedRectangle (r, 22.0f);
        };
        block (rComp, col::comp, compOn);
        block (rSpec, col::spec, specOn);
        block (rSh, col::shaper, shOn);
        if (drawerOpen) block (rDrawer, col::drawer, true);

        // le nom, la version (et l'alerte si la clé n'arrive pas), la latence
        const auto mk = markFont (54.0f);
        g.setColour (col::ink);
        g.setFont (mk);
        g.drawSingleLineText ("duduck", 28, 71);
        const int vx = 28 + roundToInt (textWidth (mk, "duduck")) + 14;
        g.setColour (col::muted);
        g.setFont (mono (12.0f));
        g.drawSingleLineText ("v0.11", vx, 71);
        if (noSignal)
        {
            g.setColour (col::warn);
            g.setFont (mono (12.0f, true));
            g.drawSingleLineText (fr ("· clé muette"), vx + roundToInt (textWidth (mono (12.0f), "v0.11")) + 8, 71);
        }
        const String lat = latencyMs < 0.05 ? String ("0 ms") : num (latencyMs, latencyMs < 10.0 ? 1 : 0) + " ms";
        g.setColour (col::ink);
        g.setFont (mono (14.0f, true));
        g.drawSingleLineText (lat, getWidth() - 28, 58, Justification::right);

        // un grand chiffre et son unité, sur la même ligne de base
        auto hero = [&] (int x, int baseline, float size, float unit, int gap, const String& v, const String& u, bool on)
        {
            const auto hf = heroFont (size);
            g.setColour (on ? col::ink : col::ink.withAlpha (0.35f));
            g.setFont (hf);
            g.drawSingleLineText (v, x, baseline);
            g.setFont (sans (unit, W::bold));
            g.drawSingleLineText (u, x + roundToInt (textWidth (hf, v)) + gap, baseline);
        };

        // 1 — comp
        const bool continuousDuck = compOn && duckNowMs > 1000.0f;           // baisse continue : on montre la baisse en cours
        hero (50, 244, 76.0f, 20.0f, 8, num (-(continuousDuck ? compHold : duckDb), 1), "dB", compOn);
        g.setFont (mono (13.0f));
        if (continuousDuck)
        {
            g.setColour (col::warn);
            g.drawSingleLineText (fr ("baisse continue · moins d'intensité"), 50, 279);
        }
        else
        {
            g.setColour (compOn ? col::ink : col::ink.withAlpha (0.45f));
            g.drawSingleLineText (fr ("baisse sur ") + num (duckMs, 0) + fr (" ms · mix 50 %"), 50, 279);
        }

        // 2 — spectral
        hero (366, 231, 64.0f, 18.0f, 6, num (-specHold, 1), "dB", specOn);
        g.setFont (mono (13.0f));
        g.setColour (specOn ? col::ink : col::ink.withAlpha (0.45f));
        {
            const String at = specHold > 0.05f ? fr ("à ") + num (specHz, 0) + fr (" Hz · ") : String();
            g.drawSingleLineText (at + num (lowParam->load(), 0) + fr ("–") + num (highParam->load(), 0) + " Hz", 366, 255);
        }

        // 3 — shaper : la longueur, fixe
        g.setFont (mono (13.0f, true));
        g.setColour (shOn ? col::ink : col::ink.withAlpha (0.45f));
        g.drawText (fr ("1/8 · ") + num (shaper.lengthMs, 0) + " ms", Rectangle<int> (shCapX, (int) rSh.getY() + 33, 220, 40), Justification::centredLeft, false);

        if (drawerOpen) paintDrawer (g);
    }

    void paintDrawer (Graphics& g)
    {
        const float dx = rDrawer.getX() + 22.0f, dw = rDrawer.getWidth() - 44.0f;
        g.setColour (col::ink);
        g.setFont (titleFont (26.0f));
        g.drawText (fr ("Basse restante"), Rectangle<float> (dx, 118.0f, dw, 40.0f), Justification::centredLeft, false);
        g.setFont (mono (13.0f));
        g.drawSingleLineText (fr ("pendant le kick · 30–300 Hz"), (int) dx, 182);

        // légende : trait plein, pointillé, pastille orange
        const auto lf = mono (11.0f);
        const float ly = (float) spectro.getBottom() + 24.0f;
        float x = dx;
        g.setFont (lf);
        {
            Path p;
            p.startNewSubPath (x, ly - 4.0f);
            p.lineTo (x + 16.0f, ly - 4.0f);
            g.strokePath (p, PathStrokeType (2.4f, PathStrokeType::curved, PathStrokeType::rounded));
            g.drawSingleLineText (fr ("basse après Duduck"), roundToInt (x + 21.0f), (int) ly);
            x += 21.0f + textWidth (lf, fr ("basse après Duduck")) + 14.0f;
        }
        {
            g.setColour (col::hot);
            g.fillEllipse (x, ly - 9.0f, 10.0f, 10.0f);
            g.setColour (col::ink);
            g.drawEllipse (x, ly - 9.0f, 10.0f, 10.0f, 1.5f);
            g.drawSingleLineText (fr ("sous le kick"), roundToInt (x + 15.0f), (int) ly);
        }

        // test de calage
        const int base = calTop + 23;
        g.setFont (sans (15.0f, W::bold));
        g.drawSingleLineText (fr ("Calage du sidechain"), (int) dx, base);
        const auto mf = mono (12.0f);
        auto lines = [&] (std::initializer_list<String> ls, int y0, Colour c)
        {
            g.setColour (c);
            g.setFont (mf);
            for (auto& l : ls) { g.drawSingleLineText (l, (int) dx, y0); y0 += 18; }
        };
        if (! calTest.getToggleState())
        {
            lines ({ fr ("Pose une copie du kick sur cette"), fr ("piste, puis « Tester » : Duduck"),
                     fr ("mesure l'écart entre les deux.") }, base + 30, col::ink);
            return;
        }
        const bool any = calMatches > 0;
        const String v = any ? (calOff > 0.05f ? "+" : "") + num (calOff, 1) : fr ("—");
        const auto hf = heroFont (40.0f);
        g.setColour (col::ink);
        g.setFont (hf);
        g.drawSingleLineText (v, (int) dx, base + 50);
        g.setFont (sans (16.0f, W::bold));
        g.drawSingleLineText ("ms", (int) dx + roundToInt (textWidth (hf, v)) + 6, base + 50);
        if (! any && calMainHits == 0)
            lines ({ fr ("Aucun kick sur cette piste :"), fr ("copie un clip du kick ici.") }, base + 76, col::ink);
        else if (! any)
            lines ({ fr ("J'écoute…") }, base + 76, col::ink);
        else if (std::abs (calOff) <= 0.5f)
            lines ({ fr ("Calé ✓ · sur ") + String (calMatches) + " kicks", fr ("écart ± ") + num (calSpread, 1) + " ms" }, base + 76, col::ink);
        else if (calOff > 0.0f)
            lines ({ fr ("La clé arrive en retard :"), fr ("prends-la sur un kick sans plugins.") }, base + 76, col::warn);
        else
            lines ({ fr ("La clé arrive en avance :"), fr ("la basse baisse un peu tôt.") }, base + 76, col::warn);
    }

    // --- paramètres ------------------------------------------------------------------------
    void setLive (bool on)
    {
        if (auto* prm = st.getParameter (ids::live))
        {
            prm->beginChangeGesture();
            prm->setValueNotifyingHost (on ? 1.0f : 0.0f);
            prm->endChangeGesture();
        }
        syncControls();
    }

    void syncControls()
    {
        const bool live = liveParam->load() > 0.5f;
        modeLive.setToggleState (live, dontSendNotification);
        modeLin.setToggleState (! live, dontSendNotification);
        if (pencil.getToggleState() != shaper.pencil) pencil.setToggleState (shaper.pencil, dontSendNotification);
    }

    // --- préréglages -----------------------------------------------------------------
    void apply (const Preset& pr)
    {
        for (auto& [id, v] : pr.values)
            if (auto* prm = st.getParameter (id))
            {
                prm->beginChangeGesture();
                prm->setValueNotifyingHost (prm->convertTo0to1 (v));
                prm->endChangeGesture();
            }
        syncPreset();
    }

    bool matches (const Preset& pr) const
    {
        for (auto& [id, v] : pr.values)
            if (auto* prm = st.getParameter (id))
            {
                const auto& r = prm->getNormalisableRange();
                const float cur = prm->convertFrom0to1 (prm->getValue());
                if (std::abs (cur - v) > jmax (0.05f, 0.005f * (r.end - r.start))) return false;
            }
        return true;
    }

    void syncPreset()
    {
        int id = 0;
        for (size_t k = 0; k < presets().size(); ++k)
            if (matches (presets()[k])) { id = (int) k + 1; break; }
        if (preset.getSelectedId() != id)
            preset.setSelectedId (id, dontSendNotification);
    }

    // --- formes de courbe ---------------------------------------------------------------
    void pickShape (int k)
    {
        if (k < 0 || k >= (int) shapes.items.size()) return;
        const bool isAuto = k == (int) shapes.items.size() - 1;
        if (isAuto) shapes.items[(size_t) k].pts = autoCurve();
        const auto pts = shapes.items[(size_t) k].pts;
        shaper.setPoints (pts);
        proc.setCurve (pts);
        shapes.current = pts;
        shapes.repaint();
    }

    // Courbe calée sur la mesure, milliseconde par milliseconde, de ce que comp + spectral laissent passer
    std::vector<triduck::CurvePoint> autoCurve()
    {
        auto& t = proc.getTelemetry();
        auto gain = [&t] (int ms) { return (double) t.capChainGainDb[(size_t) jlimit (0, Telemetry::kSlices - 1, ms + (int) Telemetry::kCapPreMs)].load(); };
        double gMin = 0.0;
        for (int ms = 0; ms < 50; ++ms) gMin = jmin (gMin, gain (ms));
        double closeMs = 8.0, relMs = 45.0;
        if (gMin <= -6.0)
        {
            const double target = jmax (gMin + 3.0, -12.0);
            for (int ms = 0; ms < 40; ++ms)
                if (gain (ms) <= target && gain (ms + 1) <= target + 1.5) { closeMs = ms; break; }
            relMs = jlimit (8.0, 80.0, 2.0 * closeMs + 10.0);
        }
        const double L = jmax (10.0, (double) t.cycLenMs.load());
        const float x1 = (float) jlimit (0.002, 0.2, 0.6 / L);
        const float x2 = (float) jlimit ((double) x1 + 0.002, 0.8, (closeMs + 0.6) / L);
        const float x3 = (float) jlimit ((double) x2 + 0.002, 0.999, (closeMs + 0.6 + relMs) / L);
        return { { 0.0f, 1.0f, 0.0f }, { x1, 0.0f, 0.0f }, { x2, 0.0f, 0.0f }, { x3, 1.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
    }

    // --- relecture de la télémétrie (60 Hz) ---------------------------------------------
    void refresh()
    {
        auto& t = proc.getTelemetry();

        // Comp
        const int w = t.histWrite.load (std::memory_order_acquire);
        float keyEnv = -100.0f;
        for (int k = 0; k < Telemetry::kHist; ++k)
        {
            const auto idx = (size_t) ((w + k) % Telemetry::kHist);
            compView.gr[(size_t) k] = t.histGrDb[idx].load (std::memory_order_relaxed);
            keyEnv = jmax (t.histKeyDb[idx].load (std::memory_order_relaxed), keyEnv - 0.8f);
            compView.key[(size_t) k] = keyEnv;
        }
        const bool compOn = compOnParam->load() > 0.5f, specOn = specOnParam->load() > 0.5f, shOn = shOnParam->load() > 0.5f;
        compView.thresholdDb = TriDuckAudioProcessor::compThresholdFor (intParam->load());
        compView.enabled = compOn;
        duckMs = t.compDuckMs.load(); duckDb = t.compDuckDb.load(); duckNowMs = t.compDuckNowMs.load();

        // Spectral
        specView.push (t);
        specView.enabled = specOn;

        // Shaper : la forme d'onde du kick sur le cycle
        {
            std::array<float, Telemetry::kCyc> mn {}, mx {};
            float kPk = 0.0f;
            for (int c = 0; c < Telemetry::kCyc; ++c)
            {
                const auto s = (size_t) c;
                mn[s] = t.cycKeyMin[s].load (std::memory_order_relaxed);
                mx[s] = t.cycKeyMax[s].load (std::memory_order_relaxed);
                kPk = jmax (kPk, std::abs (mn[s]), std::abs (mx[s]));
            }
            keyPeak = jmax (1.0e-4f, kPk, keyPeak * 0.985f);
            for (size_t s = 0; s < (size_t) Telemetry::kCyc; ++s)
            {
                shaper.kMin[s] = mn[s] / keyPeak;
                shaper.kMax[s] = mx[s] / keyPeak;
            }
            shaper.hasData = kPk > 1.0e-5f;
            shaper.playhead = t.cycPhase.load();
            shaper.lengthMs = t.cycLenMs.load();
            shaper.enabled = shOn;
        }
        if (proc.getCurveVersion() != lastCurveVersion)
        {
            lastCurveVersion = proc.getCurveVersion();
            shaper.setPoints (proc.getCurve());
            shapes.current = proc.getCurve();
            shapes.repaint();
        }
        {
            const int caps = t.capCount.load();
            auto& autoItem = shapes.items.back();
            if (caps != lastCaps && ! ShapeStrip::same (autoItem.pts, shapes.current))   // la forme « auto » suit la mesure
            {
                lastCaps = caps;
                autoItem.pts = autoCurve();
                shapes.repaint();
            }
            if (shapes.enabled != shOn) { shapes.enabled = shOn; shapes.repaint(); }
        }

        // Tiroir : un relief de plus à chaque kick ; le test de calage
        if (drawerOpen)
        {
            const int c = t.tfCount.load (std::memory_order_acquire);
            if (c != lastTf && spectro.analyze (t, c)) lastTf = c;
            calOff = t.calibOffsetMs.load(); calSpread = t.calibSpreadMs.load();
            calMatches = t.calibMatches.load(); calMainHits = t.calibMainHits.load();
        }

        // Couleurs des potards : grisés quand le module est coupé
        kInt.setAccent (compOn ? col::ink : col::ink.withAlpha (0.3f));
        for (auto* kn : { &kDep, &kShp, &kRel }) kn->setAccent (specOn ? col::ink : col::ink.withAlpha (0.3f));
        kShD.setAccent (shOn ? col::ink : col::ink.withAlpha (0.3f));
        if (compOn != lastOn[0] || specOn != lastOn[1] || shOn != lastOn[2])   // un module allumé / coupé : tout le cadre change
        {
            lastOn = { compOn, specOn, shOn };
            repaint();
        }

        // Clé : absence de signal (seulement si la piste elle-même joue)
        const float kp = t.keyPeak.exchange (0.0f);
        const float mp = t.mainPeak.exchange (0.0f);
        quietKey  = kp > 1.0e-4f ? 0 : quietKey + 1;
        mainAlive = mp > 1.0e-4f ? 30 : jmax (0, mainAlive - 1);
        noSignal = quietKey > 90 && mainAlive > 0;

        holdPeak (compHold, compFrames, t.compGrPeakDb.exchange (0.0f), 0.4f);
        const float sc = t.specMaxCutDb.load();
        const float before = specHold;
        holdPeak (specHold, specFrames, sc, 0.25f);
        if (sc >= before && sc > 0.5f) specHz = t.specMaxCutHz.load();

        const double sr = proc.getSampleRate();
        latencyMs = sr > 0.0 ? 1000.0 * proc.getLatencySamples() / sr : 0.0;

        syncPreset();
        syncControls();

        compView.repaint(); specView.repaint(); shaper.repaint();
        repaint (Rectangle<int> (200, 44, 320, 34));                     // version, alerte « clé muette »
        repaint (Rectangle<int> (getWidth() - 110, 40, 90, 26));         // latence
        repaint (Rectangle<int> (50, 176, 256, 110));                     // comp : grand chiffre, sous-titre
        repaint (Rectangle<int> (366, 164, 266, 100));                    // spectral : grand chiffre, sous-titre
        repaint (Rectangle<int> (shCapX, (int) rSh.getY() + 33, 220, 40)); // shaper : longueur
        if (drawerOpen) repaint (calArea());
    }

    SharedResourcePointer<Faces> faces;    // garde les polices chargées tant que l'éditeur existe
    TriDuckAudioProcessor& proc;
    AudioProcessorValueTreeState& st;
    Look look;
    TooltipWindow tooltips { this, 600 };

    ModuleToggle compToggle, specToggle, shToggle;
    CompView compView;
    SpectrumView specView;
    ShaperView shaper;
    ShapeStrip shapes;
    Spectro3D spectro;
    Knob kInt, kDep, kShp, kRel, kShD;
    Field fGain;
    ComboBox preset, osBox;
    TextButton modeLin { fr ("Linéaire") }, modeLive { "Live" }, delta { "Delta" }, bypass { "Bypass" },
               pencil { "Crayon" }, calTest { "Tester" };
    DrawerArrow arrow;
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> aComp, aSpec, aSh, aBypass, aDelta;
    std::unique_ptr<AudioProcessorValueTreeState::ComboBoxAttachment> aOs;
    std::atomic<float>* intParam = nullptr;
    std::atomic<float>* compOnParam = nullptr;
    std::atomic<float>* specOnParam = nullptr;
    std::atomic<float>* shOnParam = nullptr;
    std::atomic<float>* liveParam = nullptr;
    std::atomic<float>* lowParam = nullptr;
    std::atomic<float>* highParam = nullptr;

    Rectangle<float> rComp, rSpec, rSh, rDrawer;
    bool drawerOpen = false;
    int shCapX = 560, calTop = 580;
    int quietKey = 0, mainAlive = 0, lastCurveVersion = 0, lastCaps = -1, lastTf = -1;
    int compFrames = 0, specFrames = 0, calMatches = 0, calMainHits = 0;
    bool noSignal = false;
    std::array<bool, 3> lastOn { true, true, true };
    float compHold = 0.0f, specHold = 0.0f, specHz = 0.0f, calOff = 0.0f, calSpread = 0.0f;
    float duckMs = 0.0f, duckDb = 0.0f, duckNowMs = 0.0f, keyPeak = 1.0e-4f;
    double latencyMs = 0.0;
};

// ============================================================================= Éditeur
// La fenêtre s'étire librement (coin, bord droit, bord bas) : le contenu garde l'échelle qui tient dans les deux sens
// et s'élargit ou s'allonge pour remplir le reste. Taille et tiroir sont gardés avec le projet.
TriDuckEditor::TriDuckEditor (TriDuckAudioProcessor& p)
    : AudioProcessorEditor (p), proc (p), content (std::make_unique<Content> (p))
{
    setLookAndFeel (&content->look);
    addAndMakeVisible (*content);
    auto& state = proc.apvts.state;
    drawer = (bool) state.getProperty ("uiDrawer", false);
    content->setDrawerOpen (drawer);
    content->onDrawer = [this] (bool open) { setDrawer (open); };

    setResizable (true, true);
    updateLimits();
    rightEdge  = std::make_unique<juce::ResizableEdgeComponent> (this, getConstrainer(), juce::ResizableEdgeComponent::rightEdge);
    bottomEdge = std::make_unique<juce::ResizableEdgeComponent> (this, getConstrainer(), juce::ResizableEdgeComponent::bottomEdge);
    for (auto* e : { rightEdge.get(), bottomEdge.get() })
    {
        addAndMakeVisible (e);
        e->setAlwaysOnTop (true);
    }
    const int w = (int) state.getProperty ("uiW", roundToInt ((float) baseWidth() * 0.9f));
    const int h = (int) state.getProperty ("uiH", roundToInt ((float) kBaseHeight * 0.9f));
    setSize (jlimit (minW(), maxW(), w), jlimit (480, 2000, h));
    startTimerHz (60);
}

TriDuckEditor::~TriDuckEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

int TriDuckEditor::baseWidth() const { return kBaseWidth + (drawer ? kDrawerWidth : 0); }
int TriDuckEditor::minW() const      { return roundToInt ((float) baseWidth() * 0.6f); }
int TriDuckEditor::maxW() const      { return roundToInt ((float) baseWidth() * 2.4f); }

void TriDuckEditor::updateLimits() { setResizeLimits (minW(), 480, maxW(), 2000); }

void TriDuckEditor::setDrawer (bool open)
{
    if (open == drawer) return;
    const float s = jmin ((float) getWidth() / (float) baseWidth(), (float) getHeight() / (float) kBaseHeight);
    drawer = open;
    proc.apvts.state.setProperty ("uiDrawer", open, nullptr);
    content->setDrawerOpen (open);
    updateLimits();
    const int dw = roundToInt ((float) kDrawerWidth * s);
    setSize (jlimit (minW(), maxW(), getWidth() + (open ? dw : -dw)), getHeight());
    resized();
}

void TriDuckEditor::paint (juce::Graphics& g) { g.fillAll (col::bg); }

void TriDuckEditor::resized()
{
    const float w = (float) getWidth(), h = (float) getHeight();
    const float s = jmax (0.1f, jmin (w / (float) baseWidth(), h / (float) kBaseHeight));
    content->setTransform (juce::AffineTransform::scale (s));
    content->setBounds (0, 0, (int) std::ceil (w / s), (int) std::ceil (h / s));
    if (rightEdge != nullptr)  rightEdge->setBounds (getWidth() - 6, 0, 6, getHeight() - 18);
    if (bottomEdge != nullptr) bottomEdge->setBounds (0, getHeight() - 6, getWidth() - 18, 6);
    auto& state = proc.apvts.state;
    state.setProperty ("uiW", getWidth(), nullptr);
    state.setProperty ("uiH", getHeight(), nullptr);
}

void TriDuckEditor::refreshNow() { content->refresh(); }

void TriDuckEditor::setDrawerForTests (bool open) { setDrawer (open); }
