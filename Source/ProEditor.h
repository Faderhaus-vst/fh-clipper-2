#pragma once

// FH Clipper 2 im Look der FH Profi-Linie (kit/FhPro.h, profi-linie-handoff/HANDOFF.md). Inhalt 960 x 520 Design-Pixel:
//
//   oben    Verlauf (14..600): Eingang nach Drive grau, was über dem Ceiling lag in Akzent, Ausgang als Akzentlinie;
//           Ceiling als gestrichelte Linien mit Chip, senkrecht ziehbar (Mausrad = Ceiling). Rollt nach links.
//           Kennlinie (616..880): aktuelle Form Eingang -> Ausgang (normiert, Ceiling = 1), Spur der letzten Samples,
//           5 Kurvenpunkte zum Ziehen (bei einer festen Form wird sie beim ersten Zug als eigene Kurve übernommen),
//           Doppelklick = Punkt zurücksetzen, Mausrad = Drive. Rechts der CLIP-Balken (Begrenzung in dB).
//   unten   Form als 6 Kacheln, Drive als Ring (Segmentring = Begrenzung), Ceiling, Knee, Bias, Mix, Output
//   Fuß     Oversampling, Auto Gain, Delta

#include "FhPro.h"
#include "Clipper2Dsp.h"
#include <deque>
#include <functional>
#include <vector>

namespace clip2ui
{
    namespace pro = pb::pro;
    using juce::Colour;
    using juce::Point;
    using juce::Rectangle;

    /** Akzent FH Clipper 2: Signalgelb (OKLCH-Farbton ~86°, zwischen Amber und Gold; FH Clipper ist Orange).
        Dunkel #E7B63B (L 0,80), hell #926F06 (4,0 : 1 auf #ECEEF1), Schrift hell #856500 (4,7 : 1 auf #ECEEF1). */
    inline pro::Accent accent()   { return { Colour (0xffe7b63b), Colour (0xff926f06), Colour (0xff856500) }; }

    inline juce::String pointId (int i, char axis)   { return "p" + juce::String (i + 1) + juce::String::charToString ((juce::juce_wchar) axis); }

    inline float get (juce::AudioProcessorValueTreeState& p, const juce::String& id)
    {
        auto* v = p.getRawParameterValue (id);
        return v != nullptr ? v->load() : 0.0f;
    }

    inline juce::String shapeKey (int shape)
    {
        static const char* keys[] { "choice.shape.hard", "choice.shape.soft", "choice.shape.cubic", "choice.shape.tube",
                                    "choice.shape.fold", "choice.shape.curve" };
        return keys[juce::jlimit (0, (int) Clipper2Dsp::numShapes - 1, shape)];
    }

    inline void strokeRound (juce::Graphics& g, const juce::Path& p, float w)
    {
        g.strokePath (p, juce::PathStrokeType (w, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    inline void dashedLine (juce::Graphics& g, Point<float> a, Point<float> b, float width, float dash, float gap)
    {
        juce::Path line, dashed;
        line.startNewSubPath (a);
        line.lineTo (b);
        const float pattern[] { dash, gap };
        juce::PathStrokeType (width).createDashedStroke (dashed, line, pattern, 2);
        g.fillPath (dashed);
    }

    /** Aktuelle Kennlinie aus den Parametern (für Anzeige und Punkte). */
    struct CurveState
    {
        int shape = 0;
        float knee = 0, bias = 0;
        std::array<float, Clipper2Dsp::numPoints> px {}, py {};
        Clipper2Dsp::Curve table;

        void read (juce::AudioProcessorValueTreeState& p)
        {
            shape = (int) get (p, "shape");
            knee = get (p, "knee");
            bias = get (p, "bias") / 100.0f;
            std::array<float, Clipper2Dsp::numPoints> x {}, y {};
            for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
            {
                x[(size_t) i] = get (p, pointId (i, 'x'));
                y[(size_t) i] = get (p, pointId (i, 'y'));
            }
            if (x != px || y != py)
            {
                px = x;
                py = y;
                table.build (px, py);
            }
        }

        float value (float u) const    { return Clipper2Dsp::shapeWithBias (shape, u, knee, bias, &table); }
        /** Höhe eines Punktes: eigene Kurve = Punkt selbst, sonst die feste Form an seiner Stelle (ohne Bias). */
        float pointY (int i) const
        {
            return shape == Clipper2Dsp::curve ? py[(size_t) i]
                                               : juce::jlimit (0.0f, 1.0f, Clipper2Dsp::shapeValue (shape, px[(size_t) i], knee, &table));
        }
    };

    //==============================================================================
    /** Farbe des Detail-Preserve-Anteils (eigene Farbe neben dem Akzent): kühles Türkis, hell 4,7 : 1 auf Weiß. */
    inline Colour detailColour (const pro::Look& look)
    {
        const auto c = look.dark ? Colour (0xff7fd3e6) : Colour (0xff1b7a8c);
        return look.bypassed ? c.withMultipliedSaturation (0.2f) : c;
    }

    //==============================================================================
    /** Wellenansicht mit zwei Modi:
          Live      Spalten rollen nach links (−48 .. +6 dBFS gespiegelt): Eingang nach Drive grau, über dem Ceiling
                    Akzent, Ausgang als Akzentlinie, Detail-Preserve-Anteil (Unterschied normaler Clip -> Ausgang) türkis.
          Statisch  ein Takt (Host-Tempo, sonst 2 s) als Schnappschuss, linear; Mausrad = Zoom um die Maus, Ziehen =
                    Verschieben, Doppelklick = alles. Freeze hält den Takt, Next bar holt genau den nächsten.
        Ceiling in beiden Modi als gestrichelte Linie mit Chip, senkrecht ziehbar. */
    class WaveView : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        explicit WaveView (juce::AudioProcessorValueTreeState& p) : ceiling (p, "ceiling"), preserve (p, "preserve") {}

        static constexpr int columnW = 2;
        bool staticMode = false, frozen = false, wantNext = false;
        float reductionDb = 0.0f;   // für den Chip (geglättet vom Editor)

        void push (const Clipper2Dsp::Frame& f)
        {
            frames.push_back (f);
            while ((int) frames.size() > maxColumns())
                frames.pop_front();
        }

        /** Neuen Schnappschuss übernehmen (Message-Thread, Kopie). */
        void setSnapshot (const Clipper2Dsp::Snapshot& s)
        {
            const auto n = (size_t) juce::jmax (0, s.length);
            snapIn.assign (s.in.begin(), s.in.begin() + (std::ptrdiff_t) n);
            snapPlain.assign (s.plain.begin(), s.plain.begin() + (std::ptrdiff_t) n);
            snapOut.assign (s.out.begin(), s.out.begin() + (std::ptrdiff_t) n);
            snapBar = s.bar;
            snapRate = s.sampleRate;
            float m = 0.0f;
            for (auto v : snapIn)
                m = juce::jmax (m, std::abs (v));
            snapRange = juce::jlimit (0.05f, 20.0f, juce::jmax (m * 1.08f, s.ceiling * 1.3f));
            if (viewLen <= 0.0 || viewStart + viewLen > (double) n)
                fit();
            repaint();
        }

        bool hasSnapshot() const          { return ! snapIn.empty(); }
        void fit()                        { viewStart = 0.0; viewLen = (double) snapIn.size(); }
        void zoomTo (double startSeconds, double lengthSeconds)
        {
            viewStart = juce::jlimit (0.0, juce::jmax (0.0, (double) snapIn.size() - 32.0), startSeconds * snapRate);
            viewLen = juce::jlimit (32.0, juce::jmax (32.0, (double) snapIn.size() - viewStart), lengthSeconds * snapRate);
        }

        void paint (juce::Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const auto area = getLocalBounds().toFloat();
            pro::drawPanel (g, area, look, 12.0f);
            {
                juce::Graphics::ScopedSaveState state (g);
                g.reduceClipRegion (plotArea().expanded (2.0f, 4.0f).toNearestInt());
                if (staticMode) paintStatic (g, look); else paintLive (g, look);
                paintCeiling (g, look);
            }

            // Kopf: Live/Statisch, im Statisch-Modus Freeze und Next bar; rechts Takt bzw. Begrenzung
            pro::Pills::draw (g, modeArea(), modeItems(), staticMode ? 1 : 0, 22, 10, 11.0f, 2.0f, look);
            if (staticMode)
            {
                pro::Pills::draw (g, freezeArea(), { pb::tr ("label.freeze") }, frozen ? 0 : -1, 22, 10, 11.0f, 2.0f, look);
                pro::Pills::draw (g, nextArea(), { pb::tr ("label.nextbar") }, wantNext ? 0 : -1, 22, 10, 11.0f, 2.0f, look);
            }
            const auto info = staticMode ? snapshotText()
                                         : pb::tr ("label.clip") + " " + (reductionDb > 0.05f ? pro::fmt::db (-reductionDb) : pro::fmt::db (0.0f));
            const auto ib = pro::chipBounds ({ 0.0f, 0.0f }, info, pro::ChipStyle::plain, 22.0f);
            pro::drawChip (g, { area.getRight() - ib.getWidth() - 12.0f, area.getY() + 9.0f }, info, look, pro::ChipStyle::plain, 22.0f);

            // Legende unten links
            const auto lf = pro::font (10.0f, pro::Weight::bold, 0.13f);
            float lx = plotArea().getX() + 2.0f;
            const float ly = area.getBottom() - 19.0f;
            const auto legend = [&] (Colour c, const juce::String& text)
            {
                g.setColour (c);
                g.fillRoundedRectangle ({ lx, ly + 3.0f, 10.0f, 6.0f }, 2.0f);
                const auto t = pro::upper (text);
                pro::drawText (g, t, { lx + 14.0f, ly, pro::textWidth (lf, t) + 2.0f, 12.0f }, lf, T.muted, juce::Justification::centredLeft);
                lx += 14.0f + pro::textWidth (lf, t) + 14.0f;
            };
            legend (inputColour (look), pb::tr ("label.input"));
            legend (look.A (0.6f), pb::tr ("label.clipped"));
            legend (detailColour (look), pb::tr ("label.detail"));
            legend (look.lineColour(), pb::tr ("label.output"));
            if (staticMode && hasSnapshot())
            {
                const auto tf = pro::font (10.0f, pro::Weight::semiBold, 0.0f, true);
                const auto t = timeText (viewStart) + juce::String::fromUTF8 (" \xe2\x80\x93 ") + timeText (viewStart + viewLen);
                pro::drawText (g, t, { area.getRight() - 212.0f, ly, 200.0f, 12.0f }, tf, T.faint, juce::Justification::centredRight);
            }
        }

        //--- Maus ---------------------------------------------------------------------
        void mouseMove (const juce::MouseEvent& e) override
        {
            const bool over = onCeiling (e.position);
            const bool button = headerHit (e.position) >= 0;
            setMouseCursor (over ? juce::MouseCursor::UpDownResizeCursor
                                 : button ? juce::MouseCursor::PointingHandCursor
                                          : staticMode && inPlot (e.position) ? juce::MouseCursor::DraggingHandCursor
                                                                              : juce::MouseCursor::NormalCursor);
            if (over != hoverCeiling) { hoverCeiling = over; repaint(); }
        }
        void mouseExit (const juce::MouseEvent&) override   { hoverCeiling = false; repaint(); }

        void mouseDown (const juce::MouseEvent& e) override
        {
            panning = false;
            if (const int b = headerHit (e.position); b >= 0)
            {
                if (b == 0 || b == 1)  { staticMode = b == 1; repaint(); }
                if (b == 2)            frozen = ! frozen;
                if (b == 3)            wantNext = true;
                repaint();
                return;
            }
            draggingCeiling = onCeiling (e.position);
            if (draggingCeiling)
            {
                upper = e.position.y < plotArea().getCentreY();
                startAmp = ceilingAmp();
                ceiling.begin();
                return;
            }
            if (staticMode && inPlot (e.position) && hasSnapshot())
            {
                panning = true;
                panStart = viewStart;
            }
        }

        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (draggingCeiling)
            {
                const float fine = e.mods.isShiftDown() ? pro::interact::fineFactor : 1.0f;
                const float half = plotArea().getHeight() * 0.5f;
                const float dy = (float) e.getDistanceFromDragStartY() * fine / half * (upper ? -1.0f : 1.0f);
                if (staticMode)
                    ceiling.setPlain (juce::jlimit (-24.0f, 0.0f, juce::Decibels::gainToDecibels (juce::jmax (1.0e-4f, startAmp + dy * snapRange))));
                else
                    ceiling.setPlain (juce::jlimit (-24.0f, 0.0f, unwarp (warp (juce::Decibels::gainToDecibels (startAmp)) + dy)));
                repaint();
            }
            else if (panning)
            {
                const double perPx = viewLen / plotArea().getWidth();
                viewStart = juce::jlimit (0.0, juce::jmax (0.0, (double) snapIn.size() - viewLen), panStart - e.getDistanceFromDragStartX() * perPx);
                repaint();
            }
        }

        void mouseUp (const juce::MouseEvent&) override
        {
            if (draggingCeiling)
                ceiling.end();
            draggingCeiling = panning = false;
            repaint();
        }

        void mouseDoubleClick (const juce::MouseEvent& e) override
        {
            if (onCeiling (e.position))
                ceiling.reset();
            else if (staticMode && inPlot (e.position))
            {
                fit();
                repaint();
            }
        }

        void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
        {
            if (staticMode && hasSnapshot())
            {
                // Zoom um die Mausposition
                const auto plot = plotArea();
                const double at = viewStart + (double) ((e.position.x - plot.getX()) / plot.getWidth()) * viewLen;
                const double factor = std::pow (1.25, -(double) w.deltaY / 0.23);
                const double len = juce::jlimit (32.0, (double) snapIn.size(), viewLen * factor);
                viewStart = juce::jlimit (0.0, juce::jmax (0.0, (double) snapIn.size() - len), at - (at - viewStart) * len / viewLen);
                viewLen = len;
                repaint();
                return;
            }
            ceiling.setOnce01 (ceiling.value01() + pro::interact::wheelDelta (w, e.mods.isShiftDown()));
        }

        juce::String getTooltip() override
        {
            const auto p = getMouseXYRelative().toFloat();
            const int b = headerHit (p);
            if (b == 0 || b == 1)  return pb::tr ("tip.viewmode");
            if (b == 2)            return pb::tr ("tip.freeze");
            if (b == 3)            return pb::tr ("tip.nextbar");
            if (onCeiling (p))     return pb::tr ("tip.ceilingline");
            return pb::tr (staticMode ? "tip.static" : "tip.history");
        }

    private:
        static constexpr float lowDb = -48.0f, highDb = 6.0f;
        static float warp (float db)            { return juce::jlimit (0.0f, 1.0f, (db - lowDb) / (highDb - lowDb)); }
        static float unwarp (float w)           { return lowDb + w * (highDb - lowDb); }
        static float warpGain (float g)         { return warp (juce::Decibels::gainToDecibels (std::abs (g), -100.0f)); }
        static float signedWarp (float v)       { return (v < 0.0f ? -1.0f : 1.0f) * warpGain (v); }
        static Colour inputColour (const pro::Look& look)
        {
            return look.dark ? juce::Colours::white.withAlpha (0.3f) : Colour (0xff14181e).withAlpha (0.3f);
        }

        int maxColumns() const                  { return juce::jmax (1, (int) plotArea().getWidth() / columnW); }
        Rectangle<float> plotArea() const       { return getLocalBounds().toFloat().withTrimmedTop (40.0f).withTrimmedBottom (26.0f).reduced (12.0f, 0.0f).withTrimmedRight (26.0f); }
        bool inPlot (Point<float> p) const      { return plotArea().contains (p); }
        float ceilingAmp() const                { return juce::Decibels::decibelsToGain (ceiling.plain()); }

        /** y eines Werts (signiert, absolut) im aktuellen Modus. */
        float yFor (float v) const
        {
            const auto plot = plotArea();
            const float half = plot.getHeight() * 0.5f;
            return plot.getCentreY() - (staticMode ? juce::jlimit (-1.0f, 1.0f, v / snapRange) : signedWarp (v)) * half;
        }

        juce::StringArray modeItems() const     { return { pb::tr ("label.live"), pb::tr ("label.static") }; }
        Rectangle<float> modeArea() const
        {
            const auto items = modeItems();
            const float w = pro::Pills::itemWidth (items[0], 10, 11.0f) + pro::Pills::itemWidth (items[1], 10, 11.0f) + 2.0f;
            return { 12.0f, 9.0f, w, 22.0f };
        }
        Rectangle<float> freezeArea() const
        {
            const auto m = modeArea();
            return { m.getRight() + 14.0f, 9.0f, pro::Pills::itemWidth (pb::tr ("label.freeze"), 10, 11.0f), 22.0f };
        }
        Rectangle<float> nextArea() const
        {
            const auto f = freezeArea();
            return { f.getRight() + 4.0f, 9.0f, pro::Pills::itemWidth (pb::tr ("label.nextbar"), 10, 11.0f), 22.0f };
        }

        /** 0 Live, 1 Statisch, 2 Freeze, 3 Next bar, -1 nichts. */
        int headerHit (Point<float> p) const
        {
            const auto m = modeArea();
            if (m.contains (p))
                return p.x < m.getX() + pro::Pills::itemWidth (modeItems()[0], 10, 11.0f) + 1.0f ? 0 : 1;
            if (staticMode && freezeArea().contains (p))  return 2;
            if (staticMode && nextArea().contains (p))    return 3;
            return -1;
        }

        juce::String timeText (double samples) const
        {
            const double secs = samples / juce::jmax (1.0, snapRate);
            return pro::fmt::number (secs, viewLen / snapRate < 0.1 ? 4 : 3) + " s";
        }

        juce::String snapshotText() const
        {
            if (! hasSnapshot())
                return pb::tr ("label.waiting");
            const auto len = pro::fmt::number ((double) snapIn.size() / snapRate, 2) + " s";
            const auto zoom = juce::String::fromUTF8 ("\xc3\x97") + juce::String (juce::roundToInt ((double) snapIn.size() / juce::jmax (1.0, viewLen)));
            return (snapBar > 0 ? pb::tr ("label.bar") + " " + juce::String (snapBar) : pb::tr ("label.notempo")) + juce::String::fromUTF8 (" \xc2\xb7 ")
                 + len + juce::String::fromUTF8 (" \xc2\xb7 ") + zoom;
        }

        void paintGrid (juce::Graphics& g, const pro::Look& look)
        {
            const auto& T = look.tokens();
            const auto plot = plotArea();
            const auto f = pro::font (10.0f, pro::Weight::semiBold, 0.0f, true);
            const auto mark = [&] (float v, const juce::String& label)
            {
                for (float sgn : { 1.0f, -1.0f })
                {
                    g.setColour (T.grid);
                    g.fillRect (Rectangle<float> (plot.getX(), yFor (sgn * v) - 0.5f, plot.getWidth(), 1.0f));
                }
                pro::drawText (g, label, { plot.getRight() + 2.0f, yFor (v) - 6.0f, 24.0f, 12.0f }, f, T.faint, juce::Justification::centredLeft);
            };
            if (staticMode)
            {
                for (float db : { 0.0f, -6.0f, -12.0f })
                    if (juce::Decibels::decibelsToGain (db) < snapRange)
                        mark (juce::Decibels::decibelsToGain (db), pro::fmt::realMinus (juce::String ((int) db)));
            }
            else
            {
                for (float db : { 0.0f, -6.0f, -12.0f, -24.0f })
                    mark (juce::Decibels::decibelsToGain (db), pro::fmt::realMinus (juce::String ((int) db)));
            }
            g.setColour (T.grid2);
            g.fillRect (Rectangle<float> (plot.getX(), plot.getCentreY() - 0.5f, plot.getWidth(), 1.0f));
        }

        void paintLive (juce::Graphics& g, const pro::Look& look)
        {
            paintGrid (g, look);
            const auto plot = plotArea();
            const auto det = detailColour (look);
            const int n = (int) frames.size();
            juce::Path outTop, outBottom;
            for (int k = 0; k < n; ++k)
            {
                const auto& f = frames[(size_t) k];
                const float x = plot.getRight() - (float) ((n - k) * columnW), w = (float) columnW - 0.5f;
                const float inHi = yFor (f.inMax), inLo = yFor (f.inMin);
                const float cHi = yFor (f.ceiling), cLo = yFor (-f.ceiling);
                g.setColour (inputColour (look).withMultipliedAlpha (0.55f));
                g.fillRect (Rectangle<float> (x, inHi, w, juce::jmax (0.5f, inLo - inHi)));
                g.setColour (look.A (look.dark ? 0.42f : 0.36f));
                if (inHi < cHi)  g.fillRect (Rectangle<float> (x, inHi, w, cHi - inHi));
                if (inLo > cLo)  g.fillRect (Rectangle<float> (x, cLo, w, inLo - cLo));

                // Detail Preserve: zwischen normalem Clip und Ausgang
                const float pHi = yFor (f.plainMax), pLo = yFor (f.plainMin), oHi = yFor (f.outMax), oLo = yFor (f.outMin);
                g.setColour (det.withAlpha (0.55f));
                if (std::abs (oHi - pHi) > 0.4f)  g.fillRect (Rectangle<float> (x, juce::jmin (oHi, pHi), w, std::abs (oHi - pHi)));
                if (std::abs (oLo - pLo) > 0.4f)  g.fillRect (Rectangle<float> (x, juce::jmin (oLo, pLo), w, std::abs (oLo - pLo)));

                const float xm = x + columnW * 0.5f;
                if (k == 0) { outTop.startNewSubPath (xm, oHi); outBottom.startNewSubPath (xm, oLo); }
                else        { outTop.lineTo (xm, oHi); outBottom.lineTo (xm, oLo); }
            }
            if (n > 0)
            {
                pro::strokeGlow (g, outTop, look.lineColour(), 1.4f, 4.0f);
                pro::strokeGlow (g, outBottom, look.lineColour(), 1.4f, 4.0f);
            }
        }

        void paintStatic (juce::Graphics& g, const pro::Look& look)
        {
            paintGrid (g, look);
            const auto& T = look.tokens();
            const auto plot = plotArea();
            if (! hasSnapshot())
            {
                pro::drawText (g, pb::tr ("label.waiting"), plot, pro::font (13.0f, pro::Weight::semiBold), T.muted);
                return;
            }
            const auto det = detailColour (look);
            const float c = ceilingAmp();
            const double perPx = viewLen / plot.getWidth();
            const int total = (int) snapIn.size();
            const auto sampleX = [&] (double i) { return plot.getX() + (float) ((i - viewStart) / perPx); };

            if (perPx >= 1.0)
            {
                // je Pixelspalte Minimum/Maximum
                juce::Path outTop, outBottom;
                const int cols = (int) plot.getWidth();
                for (int px = 0; px < cols; ++px)
                {
                    const int s0 = juce::jlimit (0, total - 1, (int) (viewStart + px * perPx));
                    const int s1 = juce::jlimit (s0 + 1, total, (int) (viewStart + (px + 1) * perPx));
                    float iLo = 0, iHi = 0, pLo = 0, pHi = 0, oLo = 0, oHi = 0;
                    bool firstSample = true;
                    for (int i = s0; i < s1; ++i)
                    {
                        const float a = snapIn[(size_t) i], b = snapPlain[(size_t) i], o = snapOut[(size_t) i];
                        if (firstSample) { iLo = iHi = a; pLo = pHi = b; oLo = oHi = o; firstSample = false; continue; }
                        iLo = juce::jmin (iLo, a); iHi = juce::jmax (iHi, a);
                        pLo = juce::jmin (pLo, b); pHi = juce::jmax (pHi, b);
                        oLo = juce::jmin (oLo, o); oHi = juce::jmax (oHi, o);
                    }
                    const float x = plot.getX() + (float) px;
                    g.setColour (inputColour (look).withMultipliedAlpha (0.6f));
                    g.fillRect (Rectangle<float> (x, yFor (iHi), 1.0f, juce::jmax (0.6f, yFor (iLo) - yFor (iHi))));
                    g.setColour (look.A (look.dark ? 0.45f : 0.38f));
                    if (iHi > c)   g.fillRect (Rectangle<float> (x, yFor (iHi), 1.0f, yFor (c) - yFor (iHi)));
                    if (iLo < -c)  g.fillRect (Rectangle<float> (x, yFor (-c), 1.0f, yFor (iLo) - yFor (-c)));
                    g.setColour (det.withAlpha (0.6f));
                    if (std::abs (yFor (oHi) - yFor (pHi)) > 0.4f)  g.fillRect (Rectangle<float> (x, juce::jmin (yFor (oHi), yFor (pHi)), 1.0f, std::abs (yFor (oHi) - yFor (pHi))));
                    if (std::abs (yFor (oLo) - yFor (pLo)) > 0.4f)  g.fillRect (Rectangle<float> (x, juce::jmin (yFor (oLo), yFor (pLo)), 1.0f, std::abs (yFor (oLo) - yFor (pLo))));
                    if (px == 0) { outTop.startNewSubPath (x, yFor (oHi)); outBottom.startNewSubPath (x, yFor (oLo)); }
                    else         { outTop.lineTo (x, yFor (oHi)); outBottom.lineTo (x, yFor (oLo)); }
                }
                pro::strokeGlow (g, outTop, look.lineColour(), 1.2f, 3.5f);
                pro::strokeGlow (g, outBottom, look.lineColour(), 1.2f, 3.5f);
                return;
            }

            // Hineingezoomt: Linien durch die Samples, gekappte Stellen markiert, Detail als Fläche
            const int i0 = juce::jmax (0, (int) std::floor (viewStart) - 1), i1 = juce::jmin (total - 1, (int) std::ceil (viewStart + viewLen) + 1);
            juce::Path in, plain, out, detail;
            for (int i = i0; i <= i1; ++i)
            {
                const float x = sampleX (i);
                const Point<float> pi (x, yFor (snapIn[(size_t) i])), pp (x, yFor (snapPlain[(size_t) i])), po (x, yFor (snapOut[(size_t) i]));
                if (i == i0) { in.startNewSubPath (pi); plain.startNewSubPath (pp); out.startNewSubPath (po); }
                else         { in.lineTo (pi); plain.lineTo (pp); out.lineTo (po); }
                if (std::abs (snapIn[(size_t) i]) > c)
                {
                    g.setColour (look.A (look.dark ? 0.28f : 0.22f));
                    const float half = (float) (0.5 / perPx);
                    g.fillRect (Rectangle<float> (x - half, plot.getY(), 2.0f * half, plot.getHeight()));
                }
            }
            // Fläche zwischen normalem Clip und Ausgang
            detail = out;
            for (int i = i1; i >= i0; --i)
                detail.lineTo (sampleX (i), yFor (snapPlain[(size_t) i]));
            detail.closeSubPath();
            g.setColour (det.withAlpha (0.45f));
            g.fillPath (detail);

            g.setColour (inputColour (look));
            g.strokePath (in, juce::PathStrokeType (1.3f));
            g.setColour (det);
            {
                juce::Path dashed;
                const float pattern[] { 3.0f, 3.0f };
                juce::PathStrokeType (1.4f).createDashedStroke (dashed, plain, pattern, 2);
                g.fillPath (dashed);
            }
            pro::strokeGlow (g, out, look.lineColour(), 1.8f, 5.0f);
            if (1.0 / perPx > 7.0)
                for (int i = i0; i <= i1; ++i)
                {
                    g.setColour (look.lineColour());
                    g.fillEllipse (Rectangle<float> (3.6f, 3.6f).withCentre ({ sampleX (i), yFor (snapOut[(size_t) i]) }));
                }
        }

        void paintCeiling (juce::Graphics& g, const pro::Look& look)
        {
            const auto plot = plotArea();
            const bool hot = draggingCeiling || hoverCeiling;
            for (float sgn : { 1.0f, -1.0f })
            {
                g.setColour (look.acc().withAlpha (hot ? 1.0f : 0.85f));
                dashedLine (g, { plot.getX(), yFor (sgn * ceilingAmp()) }, { plot.getRight(), yFor (sgn * ceilingAmp()) }, hot ? 2.0f : 1.5f, 5.0f, 4.0f);
            }
            pro::drawChip (g, chipTopLeft(), chipText(), look, pro::ChipStyle::accent, 22.0f);
        }

        juce::String chipText() const           { return pb::tr ("param.ceiling") + " " + pro::fmt::db (ceiling.plain()); }
        Point<float> chipTopLeft() const
        {
            const auto plot = plotArea();
            const float w = pro::chipBounds ({ 0.0f, 0.0f }, chipText(), pro::ChipStyle::accent, 22.0f).getWidth();
            const float y = yFor (ceilingAmp());
            return { plot.getRight() - w - 6.0f, y - 26.0f < plot.getY() - 2.0f ? y + 4.0f : y - 26.0f };
        }

        bool onCeiling (Point<float> p) const
        {
            const auto plot = plotArea();
            if (pro::chipBounds (chipTopLeft(), chipText(), pro::ChipStyle::accent, 22.0f).expanded (3.0f).contains (p))
                return true;
            return p.x >= plot.getX() && p.x <= plot.getRight()
                && (std::abs (p.y - yFor (ceilingAmp())) < 6.0f || std::abs (p.y - yFor (-ceilingAmp())) < 6.0f);
        }

        pro::ParamRef ceiling, preserve;
        std::deque<Clipper2Dsp::Frame> frames;
        std::vector<float> snapIn, snapPlain, snapOut;
        int snapBar = 0;
        double snapRate = 48000.0, viewStart = 0.0, viewLen = 0.0, panStart = 0.0;
        float snapRange = 1.3f, startAmp = 1.0f;
        bool draggingCeiling = false, hoverCeiling = false, upper = true, panning = false;
    };

    //==============================================================================
    /** Kennlinie: Eingang −2..+2 (waagerecht), Ausgang −1,2..+1,2 (senkrecht), normiert auf das Ceiling. */
    class TransferView : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        TransferView (juce::AudioProcessorValueTreeState& p, pro::Session& s)
            : params (p), session (s), shape (p, "shape"), drive (p, "drive")
        {
            for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
            {
                xs.emplace_back (p, pointId (i, 'x'));
                ys.emplace_back (p, pointId (i, 'y'));
            }
        }

        std::array<float, Clipper2Dsp::numPairs> pairIn {}, pairOut {};
        float inputPeak = 0.0f;   // normiert (Ceiling = 1)

        void update()
        {
            state.read (params);
            repaint();
        }

        void paint (juce::Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const auto area = getLocalBounds().toFloat();
            pro::drawPanel (g, area, look, 12.0f);
            const auto pl = plot();

            pro::drawText (g, pro::upper (pb::tr ("label.transfer")), { area.getX() + 12.0f, area.getY() + 9.0f, 120.0f, pro::lineHeight (10.0f) },
                           pro::font (10.0f, pro::Weight::bold, 0.14f), T.muted, juce::Justification::centredLeft);
            pro::drawText (g, pb::tr (shapeKey (state.shape)), { area.getRight() - 132.0f, area.getY() + 8.0f, 120.0f, pro::lineHeight (12.0f) },
                           pro::font (12.0f, pro::Weight::bold), look.accText(), juce::Justification::centredRight);

            juce::Graphics::ScopedSaveState s (g);
            g.reduceClipRegion (pl.expanded (8.0f).toNearestInt());

            // Raster: Achsen, Ceiling-Eingang (±1) senkrecht, Ceiling-Ausgang (±1) waagerecht
            g.setColour (T.grid);
            for (float u : { -1.0f, 1.0f })
                g.fillRect (Rectangle<float> (toX (u) - 0.5f, pl.getY(), 1.0f, pl.getHeight()));
            g.setColour (T.grid2);
            g.fillRect (Rectangle<float> (pl.getX(), toY (0.0f) - 0.5f, pl.getWidth(), 1.0f));
            g.fillRect (Rectangle<float> (toX (0.0f) - 0.5f, pl.getY(), 1.0f, pl.getHeight()));
            g.setColour (look.A (0.45f));
            for (float v : { -1.0f, 1.0f })
                dashedLine (g, { pl.getX(), toY (v) }, { pl.getRight(), toY (v) }, 1.0f, 4.0f, 4.0f);
            g.setColour (T.grid2);
            dashedLine (g, { toX (-1.2f), toY (-1.2f) }, { toX (1.2f), toY (1.2f) }, 1.0f, 3.0f, 4.0f);

            // Eingangspegel jetzt: Band bis zur Spitze
            if (inputPeak > 0.001f)
            {
                const float x0 = toX (-juce::jmin (inputPeak, 2.0f)), x1 = toX (juce::jmin (inputPeak, 2.0f));
                g.setColour (look.A (0.07f));
                g.fillRect (Rectangle<float> (x0, pl.getY(), x1 - x0, pl.getHeight()));
                g.setColour (look.A (0.5f));
                g.fillRect (Rectangle<float> (x1 - 0.75f, pl.getY(), 1.5f, pl.getHeight()));
            }

            // Kurve
            juce::Path curve;
            constexpr int steps = 240;
            for (int i = 0; i <= steps; ++i)
            {
                const float u = -2.0f + 4.0f * (float) i / (float) steps;
                const Point<float> pt (toX (u), toY (juce::jlimit (-1.2f, 1.2f, state.value (u))));
                if (i == 0) curve.startNewSubPath (pt); else curve.lineTo (pt);
            }
            pro::strokeGlow (g, curve, look.lineColour(), 2.2f, 7.0f);

            // Spur der letzten Samples (alt = blass)
            for (int i = 0; i < Clipper2Dsp::numPairs; ++i)
            {
                const float u = pairIn[(size_t) i], y = pairOut[(size_t) i];
                if (std::abs (u) < 1.0e-4f || std::abs (u) > 2.0f || ! std::isfinite (y))
                    continue;
                const float age = (float) i / (float) Clipper2Dsp::numPairs;
                g.setColour (look.acc().withAlpha (0.08f + 0.5f * age));
                g.fillEllipse (Rectangle<float> (2.6f, 2.6f).withCentre ({ toX (u), toY (juce::jlimit (-1.2f, 1.2f, y)) }));
            }

            // Punkte: eigene Kurve gefüllt, feste Form hohl (Ziehen übernimmt sie als Kurve); gespiegelt blass
            const bool custom = state.shape == Clipper2Dsp::curve;
            for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
            {
                const auto c = pointPos (i);
                const bool hot = i == hovered || i == dragging;
                const float r = (custom ? 5.0f : 4.0f) * (hot ? pro::interact::hoverGrow : 1.0f);
                g.setColour (look.acc().withAlpha (0.25f));
                g.fillEllipse (Rectangle<float> (4.0f, 4.0f).withCentre ({ toX (-state.px[(size_t) i]), toY (-state.pointY (i)) }));
                if (custom)
                {
                    juce::Path dot;
                    dot.addEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (c));
                    juce::DropShadow (look.A (0.6f), hot ? 10 : 6, {}).drawForPath (g, dot);
                    g.setColour (look.dark ? Colour (0xffe9ecf0) : juce::Colours::white);
                    g.fillPath (dot);
                    g.setColour (look.acc());
                    g.strokePath (dot, juce::PathStrokeType (2.0f));
                }
                else
                {
                    g.setColour (look.dark ? Colour (0xff16181b) : juce::Colours::white);
                    g.fillEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (c));
                    g.setColour (look.acc().withAlpha (hot ? 1.0f : 0.7f));
                    g.drawEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (c), 1.5f);
                }
            }

            // Achsenbeschriftung
            const auto af = pro::font (9.5f, pro::Weight::semiBold, 0.0f, true);
            pro::drawText (g, pb::tr ("label.in"), { pl.getRight() - 40.0f, toY (0.0f) + 3.0f, 38.0f, 11.0f }, af, T.faint, juce::Justification::centredRight);
            pro::drawText (g, pb::tr ("label.out"), { toX (0.0f) + 4.0f, pl.getY() + 1.0f, 40.0f, 11.0f }, af, T.faint, juce::Justification::centredLeft);
            pro::drawText (g, "0 dB", { toX (1.0f) + 3.0f, pl.getBottom() - 12.0f, 40.0f, 11.0f }, af, T.faint, juce::Justification::centredLeft);

            // Chip beim Ziehen
            if (dragging >= 0)
            {
                const auto text = pointText (dragging);
                const auto cb = pro::chipBounds ({ 0.0f, 0.0f }, text, pro::ChipStyle::accent, 22.0f);
                const auto c = pointPos (dragging);
                const float x = juce::jlimit (area.getX() + 6.0f, area.getRight() - cb.getWidth() - 6.0f, c.x - cb.getWidth() * 0.5f);
                const float y = c.y - 34.0f < area.getY() + 6.0f ? c.y + 14.0f : c.y - 34.0f;
                pro::drawChip (g, { x, y }, text, look, pro::ChipStyle::accent, 22.0f);
            }
        }

        //--- Maus ---------------------------------------------------------------------
        void mouseMove (const juce::MouseEvent& e) override
        {
            const int over = pointAt (e.position);
            setMouseCursor (over >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
            if (over != hovered) { hovered = over; repaint(); }
        }
        void mouseExit (const juce::MouseEvent&) override   { hovered = -1; repaint(); }

        void mouseDown (const juce::MouseEvent& e) override
        {
            dragging = pointAt (e.position);
            if (dragging < 0)
                return;
            if (state.shape != Clipper2Dsp::curve)
                adoptAsCurve();
            startPos = { state.px[(size_t) dragging], state.py[(size_t) dragging] };
            xs[(size_t) dragging].begin();
            ys[(size_t) dragging].begin();
        }

        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (dragging < 0)
                return;
            const float fine = e.mods.isShiftDown() ? pro::interact::fineFactor : 1.0f;
            const auto pl = plot();
            const float du = (float) e.getDistanceFromDragStartX() * fine / pl.getWidth() * 4.0f;
            const float dv = -(float) e.getDistanceFromDragStartY() * fine / pl.getHeight() * 2.4f;
            xs[(size_t) dragging].setPlain (juce::jlimit (0.02f, Clipper2Dsp::maxInput, startPos.x + du));
            ys[(size_t) dragging].setPlain (juce::jlimit (0.0f, 1.0f, startPos.y + dv));
            update();
        }

        void mouseUp (const juce::MouseEvent&) override
        {
            if (dragging >= 0)
            {
                xs[(size_t) dragging].end();
                ys[(size_t) dragging].end();
            }
            dragging = -1;
            repaint();
        }

        void mouseDoubleClick (const juce::MouseEvent& e) override
        {
            const int i = pointAt (e.position);
            if (i < 0 || state.shape != Clipper2Dsp::curve)
                return;
            session.perform ([this, i] { xs[(size_t) i].reset(); ys[(size_t) i].reset(); });
            update();
        }

        void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
        {
            drive.setOnce01 (drive.value01() + pro::interact::wheelDelta (w, e.mods.isShiftDown()));
        }

        juce::String getTooltip() override
        {
            return pointAt (getMouseXYRelative().toFloat()) >= 0 ? pb::tr ("tip.point") : pb::tr ("tip.transfer");
        }

    private:
        Rectangle<float> plot() const   { return getLocalBounds().toFloat().reduced (14.0f).withTrimmedTop (16.0f); }
        float toX (float u) const       { const auto p = plot(); return p.getCentreX() + u / 2.0f * p.getWidth() * 0.5f; }
        float toY (float v) const       { const auto p = plot(); return p.getCentreY() - v / 1.2f * p.getHeight() * 0.5f; }

        Point<float> pointPos (int i) const   { return { toX (state.px[(size_t) i]), toY (state.pointY (i)) }; }

        int pointAt (Point<float> p) const
        {
            int best = -1;
            float bestD = 10.0f;
            for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
            {
                const float d = pointPos (i).getDistanceFrom (p);
                if (d < bestD) { bestD = d; best = i; }
            }
            return best;
        }

        juce::String pointText (int i) const
        {
            const auto db = [] (float v) { return pro::fmt::db (juce::Decibels::gainToDecibels (juce::jmax (v, 1.0e-4f), -80.0f)); };
            return pb::tr ("label.in") + " " + db (state.px[(size_t) i]) + juce::String::fromUTF8 (" \xc2\xb7 ")
                 + pb::tr ("label.out") + " " + db (state.pointY (i));
        }

        /** Feste Form als eigene Kurve übernehmen: Punkte auf die Form legen, dann Form = Curve (ein Undo-Schritt). */
        void adoptAsCurve()
        {
            std::array<float, Clipper2Dsp::numPoints> heights {};
            for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
                heights[(size_t) i] = state.pointY (i);
            session.perform ([this, heights]
            {
                for (int i = 0; i < Clipper2Dsp::numPoints; ++i)
                    ys[(size_t) i].setOncePlain (heights[(size_t) i]);
                shape.setOncePlain ((float) Clipper2Dsp::curve);
            });
            state.read (params);
        }

        juce::AudioProcessorValueTreeState& params;
        pro::Session& session;
        pro::ParamRef shape, drive;
        std::vector<pro::ParamRef> xs, ys;
        CurveState state;
        int hovered = -1, dragging = -1;
        Point<float> startPos;
    };

    //==============================================================================
    /** CLIP-Balken: Begrenzung 0..24 dB von oben, Spitze 1 s gehalten. */
    class ClipMeter : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        float db = 0.0f, holdDb = 0.0f;

        void paint (juce::Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const auto area = getLocalBounds().toFloat();
            pro::drawPanel (g, area, look, 12.0f);
            pro::drawText (g, pro::upper (pb::tr ("label.clip")), { area.getX(), area.getY() + 9.0f, area.getWidth(), pro::lineHeight (10.0f) },
                           pro::font (10.0f, pro::Weight::bold, 0.14f), T.muted);
            const auto bar = Rectangle<float> (area.getCentreX() - 5.0f, area.getY() + 30.0f, 10.0f, area.getHeight() - 62.0f);
            g.setColour (T.track);
            g.fillRoundedRectangle (bar, 3.0f);
            const auto frac = [] (float v) { return juce::jlimit (0.0f, 1.0f, v / 24.0f); };
            if (db > 0.01f)
            {
                const auto fill = bar.withHeight (bar.getHeight() * frac (db));
                g.setColour (look.A (0.25f));
                g.fillRoundedRectangle (fill.expanded (2.0f, 0.0f), 4.0f);
                g.setColour (look.acc());
                g.fillRoundedRectangle (fill, 3.0f);
            }
            if (holdDb > 0.01f)
            {
                g.setColour (look.lineColour());
                g.fillRect (Rectangle<float> (bar.getX() - 3.0f, bar.getY() + bar.getHeight() * frac (holdDb) - 1.0f, bar.getWidth() + 6.0f, 2.0f));
            }
            for (float m : { 6.0f, 12.0f, 18.0f })
            {
                g.setColour (T.tick);
                g.fillRect (Rectangle<float> (bar.getRight() + 3.0f, bar.getY() + bar.getHeight() * frac (m) - 0.5f, 4.0f, 1.0f));
            }
            pro::drawText (g, holdDb > 0.05f ? pro::fmt::number (-holdDb, 1) : pro::fmt::number (0.0, 1),
                           { area.getX(), area.getBottom() - 26.0f, area.getWidth(), pro::lineHeight (12.0f) },
                           pro::font (12.0f, pro::Weight::bold, 0.0f, true), holdDb > 0.05f ? look.accText() : T.muted);
        }
    };

    //==============================================================================
    /** Form als 6 Kacheln (3 x 2, je 52 x 36, Abstand 5): Symbol der Kennlinie und Name. */
    class ShapeTiles : public juce::Component,
                       public juce::SettableTooltipClient,
                       private juce::AudioProcessorParameter::Listener,
                       private juce::AsyncUpdater
    {
    public:
        ShapeTiles (juce::AudioProcessorValueTreeState& p) : param (p, "shape")
        {
            if (param.get() != nullptr)
                param.get()->addListener (this);
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        }

        ~ShapeTiles() override
        {
            cancelPendingUpdate();
            if (param.get() != nullptr)
                param.get()->removeListener (this);
        }

        static constexpr int tileW = 52, tileH = 36, gap = 5;
        static constexpr int width = 3 * tileW + 2 * gap, height = 2 * tileH + gap;

        void paint (juce::Graphics& g) override
        {
            static const char* icons[] { "M1 13L13 1H25", "M1 13C8 5 13 1 25 1", "M1 13C10 5 15 1 19 1H25",
                                         "M1 11C6 11 9 2 25 1", "M1 13L9 1L17 9L25 1", "M1 13C5 6 9 8 13 6C17 4 20 1 25 1" };
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const int cur = (int) param.plain();
            const auto mouse = getMouseXYRelative();
            for (int i = 0; i < 6; ++i)
            {
                const auto r = tile (i);
                const bool on = i == cur, hot = isMouseOver() && r.contains (mouse.toFloat());
                g.setColour (on ? look.A (look.dark ? 0.18f : 0.12f) : hot ? T.ctrlHi : T.ctrl);
                g.fillRoundedRectangle (r, 8.0f);
                if (on)
                {
                    g.setColour (look.acc());
                    g.drawRoundedRectangle (r.reduced (0.5f), 7.5f, 1.0f);
                }
                const auto ink = on ? (look.dark ? look.acc() : T.text) : T.muted;
                auto icon = juce::Drawable::parseSVGPath (icons[i]);
                const float lh = pro::lineHeight (8.5f);
                const float top = r.getY() + (tileH - (14.0f + 2.0f + lh)) * 0.5f;
                icon.applyTransform (juce::AffineTransform::translation (r.getCentreX() - 13.0f, top));
                g.setColour (ink);
                g.strokePath (icon, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                pro::drawText (g, pro::upper (pb::tr (shapeKey (i))), { r.getX() + 2.0f, top + 16.0f, r.getWidth() - 4.0f, lh },
                               pro::font (8.5f, pro::Weight::bold, 0.08f), ink);
            }
        }

        void mouseMove (const juce::MouseEvent&) override  { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

        void mouseUp (const juce::MouseEvent& e) override
        {
            if (! e.mouseWasClicked())
                return;
            for (int i = 0; i < 6; ++i)
                if (tile (i).contains (e.position))
                    param.setOncePlain ((float) i);
        }

        juce::String getTooltip() override
        {
            const auto p = getMouseXYRelative().toFloat();
            for (int i = 0; i < 6; ++i)
                if (tile (i).contains (p))
                    return pb::tr (shapeKey (i)) + " - " + pb::tr ("tip." + shapeKey (i).fromLastOccurrenceOf (".", false, false));
            return {};
        }

    private:
        static Rectangle<float> tile (int i)
        {
            return { (float) ((i % 3) * (tileW + gap)), (float) ((i / 3) * (tileH + gap)), (float) tileW, (float) tileH };
        }

        void parameterValueChanged (int, float) override  { triggerAsyncUpdate(); }
        void parameterGestureChanged (int, bool) override {}
        void handleAsyncUpdate() override                  { repaint(); }
        pro::ParamRef param;
    };

    /** Mittellinie der Konsole (Inhalt 293..520): alle Drehregler mit dem Mittelpunkt darauf. Gewählt so, dass der
        Block von der Überschrift "Detail Preserve" (mid - 65) bis zur Wertzeile des Rings (mid + 93) oben und unten
        gleich viel Luft hat (je ~36 px zur Trennlinie bzw. Fußleiste). */
    constexpr int consoleMid = 391;

    /** Waagerecht zwischen Ceiling (sichtbar bis x 416) und Mix (ab x 775) drei gleiche Lücken (~30 px):
        Knee/Bias-Spalte (Bogen 70 breit) mittig bei 481, Gruppe Detail Preserve 546..746 (Überschrift-Linie). */
    constexpr int kneeBiasX = 481, preserveGroupX = 546, preserveGroupW = 200;
    /** Bogenschieber: der Bogen liegt im Bauteil bei y 5..13, Mitte ~10 (kit/FhPro.cpp arcPoint). */
    constexpr int arcLineY = 10;

    //==============================================================================
    class Editor : public pro::Editor
    {
    public:
        /** source: DSP, aus dem Verlauf und Spur kommen (im Editor-Bild ein vorab gelaufener Demo-DSP). */
        Editor (pb::Processor& p, Clipper2Dsp& source, bool demoMode, bool staticView)
            : pro::Editor (p, clip2ui::accent()), params (p.params), dsp (source), demo (demoMode),
              wave (p.params), transfer (p.params, session()), tiles (p.params),
              drive (p.params, "drive"), ceiling (p.params, "ceiling", 64), mix (p.params, "mix", 48), output (p.params, "output", 48),
              knee (p.params, "knee", 70), bias (p.params, "bias", 70),
              preserve (p.params, "preserve", 56), focus (p.params, "focus", 70), shapeParam (p.params, "shape"), decor (shapeParam)
        {
            content().addAndMakeVisible (decor);
            for (juce::Component* c : std::initializer_list<juce::Component*> { &wave, &transfer, &meter, &tiles, &drive, &ceiling,
                                                                                 &knee, &bias, &preserve, &focus, &mix, &output })
                content().addAndMakeVisible (c);

            const std::pair<pro::Control*, const char*> tips[] { { &drive, "tip.drive" }, { &ceiling, "tip.ceiling" }, { &knee, "tip.knee" },
                                                                 { &bias, "tip.bias" }, { &mix, "tip.mix" }, { &output, "tip.output" },
                                                                 { &preserve, "tip.preserve" }, { &focus, "tip.focus" } };
            for (auto& [c, key] : tips)
                c->setTooltipKey (key);
            meter.setTooltip (pb::tr ("tip.clipmeter"));
            bias.setFormatter ([] (float v)
            {
                const int i = juce::roundToInt (v);
                return i == 0 ? juce::String ("0") : (i > 0 ? "+" : pro::fmt::realMinus ("-")) + juce::String (std::abs (i));
            });

            setHintKey ("hint.main");
            setFooterItems ({ { "os", {} }, { "autogain", {}, true }, { "delta", {}, true } });

            preserve.setCaptionKey ("label.amount");
            wave.staticMode = staticView;
            layoutContent();   // vor dem Einlesen: die Spaltenzahl hängt von der Breite ab
            if (demo)
            {
                Clipper2Dsp::Frame f;
                float maxRed = 0.0f;
                if (dsp.takeSnapshot())
                {
                    wave.setSnapshot (dsp.snapshot());
                    wave.zoomTo (0.497, 0.012);   // Editor-Bild: in den Snare-Schlag gezoomt
                }
                while (dsp.popFrame (f))
                {
                    wave.push (f);
                    maxRed = juce::jmax (maxRed, f.reduction);
                    lastInputPeak = juce::jmax (std::abs (f.inMin), std::abs (f.inMax)) / juce::jmax (1.0e-6f, f.ceiling);
                }
                reduction = maxRed * 0.8f;
                hold = maxRed;
            }
            layoutContent();
            tick();
        }

    protected:
        void layoutContent() override
        {
            // Anzeige (oben, 12..276)
            wave.setBounds (14, 12, 588, 264);
            transfer.setBounds (614, 12, 266, 264);
            meter.setBounds (892, 12, 54, 264);

            // Konsole: Mittellinie aller Regler bei y = 384 (Ring 112: Oberkante = Mitte - 56; Knob: Mitte - (Größe + 12) / 2)
            constexpr int mid = consoleMid;
            decor.setBounds (0, 0, designW, contentH);
            tiles.setBounds (18, mid - ShapeTiles::height / 2, ShapeTiles::width, ShapeTiles::height);   // Kacheln mittig
            drive.setTopCentre (268, mid - 56);
            ceiling.setTopCentre (378, mid - 38);
            // Knee und Bias übereinander: Bögen mit gleichem Abstand (34) über und unter der Mittellinie
            knee.setTopCentre (kneeBiasX, mid - 34 - arcLineY);
            bias.setTopCentre (kneeBiasX, mid + 34 - arcLineY);
            // Gruppe Detail Preserve: Amount mit dem Mittelpunkt auf der Linie, Focus-Bogen auf gleicher Höhe
            preserve.setTopCentre (preserveGroupX + 48, mid - 34);
            focus.setTopCentre (preserveGroupX + 152, mid - arcLineY);
            mix.setTopCentre (806, mid - 30);
            output.setTopCentre (898, mid - 30);
        }

        void tick() override
        {
            if (! demo)
            {
                Clipper2Dsp::Frame f;
                int got = 0;
                while (dsp.popFrame (f))
                {
                    wave.push (f);
                    lastInputPeak = juce::jmax (std::abs (f.inMin), std::abs (f.inMax)) / juce::jmax (1.0e-6f, f.ceiling);
                    ++got;
                }
                if (got == 0)
                    lastInputPeak *= 0.9f;
                const float r = dsp.getAndResetReductionDb();
                reduction = r > reduction ? r : juce::jmax (r, reduction - 0.8f);   // schnell hoch, ~300 ms runter
                if (r >= hold) { hold = r; holdTicks = 30; }
                else if (--holdTicks <= 0) hold = juce::jmax (reduction, hold - 0.8f);
            }
            dsp.copyPairs (transfer.pairIn, transfer.pairOut);
            transfer.inputPeak = lastInputPeak;
            transfer.update();

            // Schnappschuss: neuer Takt, außer bei Freeze (Next bar holt genau einen)
            if ((! wave.frozen || wave.wantNext) && dsp.takeSnapshot())
            {
                wave.setSnapshot (dsp.snapshot());
                if (wave.wantNext)
                {
                    wave.wantNext = false;
                    wave.frozen = true;
                }
            }
            wave.reductionDb = reduction;
            wave.repaint();
            meter.db = reduction;
            meter.holdDb = hold;
            meter.repaint();
            drive.setActivityDb (reduction);

            const int shape = (int) shapeParam.plain();
            knee.setActive (shape == Clipper2Dsp::hard);
            focus.setActive (preserveParam.plain() > 0.001f);
            if (shape != lastShape)
            {
                lastShape = shape;
                decor.repaint();
            }
        }

    private:
        /** Trennlinie zur Konsole und Formname unter den Kacheln (nimmt keine Klicks). */
        struct Decor : juce::Component
        {
            explicit Decor (pro::ParamRef& s) : shape (s)   { setInterceptsMouseClicks (false, false); }
            void paint (juce::Graphics& g) override
            {
                const auto& look = pro::lookOf (*this);
                g.setColour (look.tokens().line);
                g.fillRect (Rectangle<float> (0.0f, 292.0f, (float) getWidth(), 1.0f));
                // Gruppe Detail Preserve: Beschriftung mit feiner Linie
                const auto cf = pro::font (10.0f, pro::Weight::bold, 0.14f);
                const auto cap = pro::upper (pb::tr ("label.preserve"));
                const float cw = pro::textWidth (cf, cap);
                // direkt über der Gruppe: ~11 px über den Skalenstrichen des Amount-Reglers (mid - 35)
                const float capY = (float) consoleMid - 58.0f;
                const float gx = (float) preserveGroupX, half = (float) preserveGroupW * 0.5f, cx = gx + half;
                pro::drawText (g, cap, { cx - cw * 0.5f, capY, cw + 2.0f, 12.0f }, cf, look.tokens().muted);
                g.setColour (look.tokens().line);
                g.fillRect (Rectangle<float> (gx, capY + 6.0f, half - cw * 0.5f - 8.0f, 1.0f));
                g.fillRect (Rectangle<float> (cx + cw * 0.5f + 8.0f, capY + 6.0f, half - cw * 0.5f - 8.0f, 1.0f));
                g.setColour (detailColour (look));
                g.fillEllipse (Rectangle<float> (6.0f, 6.0f).withCentre ({ gx, capY + 6.5f }));
                pro::drawText (g, pb::tr (shapeKey ((int) shape.plain())), { 18.0f, (float) (consoleMid + ShapeTiles::height / 2 + 7), (float) ShapeTiles::width, pro::lineHeight (13.0f) },
                               pro::font (13.0f, pro::Weight::bold), look.accText());
            }
            pro::ParamRef& shape;
        };

        juce::AudioProcessorValueTreeState& params;
        Clipper2Dsp& dsp;
        bool demo;
        WaveView wave;
        TransferView transfer;
        ClipMeter meter;
        ShapeTiles tiles;
        pro::RingKnob drive;
        pro::Knob ceiling, mix, output;
        pro::ArcSlider knee, bias;
        pro::Knob preserve;
        pro::ArcSlider focus;
        pro::ParamRef shapeParam, preserveParam { params, "preserve" };
        Decor decor;
        float reduction = 0.0f, hold = 0.0f, lastInputPeak = 0.0f;
        int holdTicks = 0, lastShape = -1;
    };
}
