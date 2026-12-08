// Messprogramm für FH Clipper 2 - läuft im Release-CI, Release nur wenn alles grün ist.
#include "Clipper2Dsp.h"
#include "PbTest.h"
#include <functional>
#include <memory>

namespace
{
    constexpr double sr = 48000.0;
    constexpr int block = 512;
    using Settings = Clipper2Dsp::Settings;
    const char* shapeNames[] { "Hard", "Soft", "Cubic", "Tube", "Fold", "Curve" };

    std::unique_ptr<Clipper2Dsp> makeDsp (int channels = 2)
    {
        auto d = std::make_unique<Clipper2Dsp>();
        d->prepare (sr, block, channels);
        return d;
    }

    void run (Clipper2Dsp& d, pbtest::Buffer& x, Settings& s, std::function<void (int, Settings&)> onBlock = {})
    {
        for (int start = 0, index = 0; start < x.getNumSamples(); start += block, ++index)
        {
            if (onBlock)
                onBlock (index, s);
            const int n = juce::jmin (block, x.getNumSamples() - start);
            pbtest::Buffer view (x.getArrayOfWritePointers(), x.getNumChannels(), start, n);
            d.process (view, s);
        }
    }

    float maxAbsDiff (const pbtest::Buffer& a, const pbtest::Buffer& b, int offset)
    {
        float m = 0.0f;
        for (int ch = 0; ch < a.getNumChannels(); ++ch)
            for (int i = offset; i < a.getNumSamples(); ++i)
                m = juce::jmax (m, std::abs (a.getSample (ch, i) - b.getSample (ch, i - offset)));
        return m;
    }

    float mean (const pbtest::Buffer& b, int start)
    {
        double s = 0.0;
        for (int i = start; i < b.getNumSamples(); ++i)
            s += b.getSample (0, i);
        return (float) (s / juce::jmax (1, b.getNumSamples() - start));
    }

    pbtest::Buffer drums (double seconds, float amplitude)
    {
        auto x = pbtest::noise (seconds, sr, amplitude * 0.3f, 2, 3);
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            const double t = (i % 12000) / sr;
            const float hit = amplitude * (float) (std::exp (-t * 12.0) * std::sin (juce::MathConstants<double>::twoPi * 70.0 * t));
            for (int ch = 0; ch < 2; ++ch)
                x.setSample (ch, i, x.getSample (ch, i) * (float) std::exp (-t * 20.0) + hit);
        }
        return x;
    }
}

int main()
{
    pbtest::Report r ("FH Clipper 2");
    using D = Clipper2Dsp;

    //--- Kennlinien -----------------------------------------------------------------------
    {
        D::Curve curve;
        bool bounded = true, finite = true, unitySlope = true;
        for (int s = 0; s < D::numShapes; ++s)
        {
            for (float u = -40.0f; u <= 40.0f; u += 0.01f)
            {
                const float y = D::shapeValue (s, u, 0.5f, &curve);
                finite = finite && std::isfinite (y);
                bounded = bounded && std::abs (y) <= 1.0f + 1.0e-6f;
            }
            if (s != D::curve)
            {
                const float slope = (D::shapeValue (s, 1.0e-3f, 0.0f, &curve) - D::shapeValue (s, -1.0e-3f, 0.0f, &curve)) / 2.0e-3f;
                unitySlope = unitySlope && pbtest::near (slope, 1.0f, 0.01f);
            }
        }
        r.check (finite, "Kennlinien: alle Werte endlich (-40..40)");
        r.check (bounded, "Kennlinien: |f(u)| <= 1 (Ausgang nie über dem Ceiling)");
        r.check (unitySlope, "feste Formen: Steigung 1 im Nullpunkt (leise Signale unverändert)");

        r.check (D::shapeValue (D::hard, 0.5f, 0.0f, nullptr) == 0.5f && D::shapeValue (D::hard, 3.0f, 0.0f, nullptr) == 1.0f
                 && D::shapeValue (D::hard, -3.0f, 0.0f, nullptr) == -1.0f, "Hard: linear bis Ceiling, darüber flach");
        {
            // Knee 100 %: k = 0,5, stetig und monoton, an 0,5 linear, ab 1,5 flach
            bool mono = true;
            float prev = 0.0f;
            for (float u = 0.001f; u <= 2.0f; u += 0.001f)
            {
                const float y = D::shapeValue (D::hard, u, 1.0f, nullptr);
                mono = mono && y >= prev - 1.0e-6f && y - prev < 0.0011f;
                prev = y;
            }
            r.check (mono && D::shapeValue (D::hard, 0.5f, 1.0f, nullptr) == 0.5f && pbtest::near (D::shapeValue (D::hard, 1.5f, 1.0f, nullptr), 1.0f, 1.0e-6f),
                     "Hard mit Knee: stetig, monoton, 0,5 -> 0,5, 1,5 -> 1");
        }
        r.check (pbtest::near (D::shapeValue (D::soft, 0.7f, 0.0f, nullptr), std::tanh (0.7f), 1.0e-6f), "Soft = tanh");
        r.check (pbtest::near (D::shapeValue (D::cubic, 1.5f, 0.0f, nullptr), 1.0f, 1.0e-6f)
                 && pbtest::near (D::shapeValue (D::cubic, 0.75f, 0.0f, nullptr), 0.6875f, 1.0e-5f), "Cubic: 1,5 t - 0,5 t^3, 1 ab 1,5");
        r.check (D::shapeValue (D::tube, 2.0f, 0.0f, nullptr) > std::abs (D::shapeValue (D::tube, -2.0f, 0.0f, nullptr)) + 0.01f,
                 "Tube: unsymmetrisch (positiv weiter als negativ)");
        r.check (pbtest::near (D::shapeValue (D::fold, 1.0f, 0.0f, nullptr), 1.0f, 1.0e-6f) && pbtest::near (D::shapeValue (D::fold, 2.0f, 0.0f, nullptr), 0.0f, 1.0e-6f)
                 && pbtest::near (D::shapeValue (D::fold, 3.0f, 0.0f, nullptr), -1.0f, 1.0e-6f)
                 && pbtest::near (D::shapeValue (D::fold, -1.5f, 0.0f, nullptr), -0.5f, 1.0e-6f), "Fold: Dreieck 1 -> 1, 2 -> 0, 3 -> -1, punktsymmetrisch");
    }

    //--- Eigene Kurve ----------------------------------------------------------------------
    {
        const std::array<float, 5> px { 0.25f, 0.5f, 0.8f, 1.2f, 2.0f }, py { 0.25f, 0.5f, 0.75f, 0.93f, 1.0f };
        bool through = true;
        for (int i = 0; i < 5; ++i)
            through = through && pbtest::near (D::Curve::interpolate (px, py, px[(size_t) i]), py[(size_t) i], 1.0e-5f);
        r.check (through, "Kurve: läuft genau durch die 5 Punkte");

        bool mono = true;
        float prev = 0.0f;
        for (float u = 0.0f; u <= 2.5f; u += 0.002f)
        {
            const float y = D::Curve::interpolate (px, py, u);
            mono = mono && y >= prev - 1.0e-6f;
            prev = y;
        }
        r.check (mono, "Kurve: monotone Punkte ergeben eine monotone Kurve (kein Überschwingen)");

        // Unsortierte, nicht monotone Punkte: bleibt in 0..1, endlich
        const std::array<float, 5> qx { 1.9f, 0.1f, 0.7f, 0.7f, 1.2f }, qy { 0.2f, 1.0f, 0.0f, 1.0f, 0.6f };
        bool inRange = true;
        for (float u = -1.0f; u <= 3.0f; u += 0.003f)
        {
            const float y = D::Curve::interpolate (qx, qy, u);
            inRange = inRange && std::isfinite (y) && y >= 0.0f && y <= 1.0f;
        }
        r.check (inRange, "Kurve: unsortierte, gleiche und gezackte Punkte bleiben in 0..1");

        D::Curve table;
        table.build (px, py);
        float err = 0.0f;
        for (float u = 0.0f; u <= 2.0f; u += 0.0007f)
            err = juce::jmax (err, std::abs (table.eval (u) - D::Curve::interpolate (px, py, u)));
        r.check (err < 1.0e-3f, "Kurve: Tabelle weicht < 0,001 von der Interpolation ab (" + pbtest::fmt (err, 5) + ")");
    }

    //--- Latenz ------------------------------------------------------------------------------
    {
        auto d = makeDsp();
        r.check (d->latencyFor (0) == 0, "Oversampling Aus: Latenz 0");
        bool grows = true;
        for (int m = 1; m <= 3; ++m)
            grows = grows && d->latencyFor (m) > 0;
        r.check (grows, "Oversampling 2x/4x/8x: Latenz gemeldet (" + juce::String (d->latencyFor (1)) + " / "
                 + juce::String (d->latencyFor (2)) + " / " + juce::String (d->latencyFor (3)) + " Samples)");

        for (int m = 0; m <= 3; ++m)
        {
            // Impuls unter dem Ceiling, Hard: Spitze genau bei der gemeldeten Latenz
            auto x = pbtest::impulse (4096, 100);
            x.applyGain (0.25f);
            Settings s;
            s.oversampling = m;
            run (*d, x, s);
            const int at = pbtest::indexOfPeak (x) - 100;
            r.check (at == d->getLatency() && d->getLatency() == d->latencyFor (m),
                     "Impuls kommt nach der gemeldeten Latenz (Modus " + juce::String (m) + ": " + juce::String (at) + " Samples)");
        }
    }

    //--- Null-Test: Mix 0 = Eingang (verzögert um die Latenz) ---------------------------------
    for (int m = 0; m <= 3; ++m)
    {
        auto d = makeDsp();
        auto in = drums (1.0, 0.9f);
        auto x = in;
        Settings s;
        s.shape = D::fold;
        s.driveDb = 18.0f;
        s.ceilingDb = -6.0f;
        s.mix = 0.0f;
        s.oversampling = m;
        run (*d, x, s);
        const float diff = maxAbsDiff (x, in, d->latencyFor (m));
        r.check (diff == 0.0f, "Null-Test Mix 0, Modus " + juce::String (m) + ": Ausgang = Eingang (Abweichung " + pbtest::fmt (diff, 8) + ")");
    }

    //--- Ceiling wird nie überschritten, keine NaN --------------------------------------------
    {
        bool allOk = true;
        juce::String worst;
        for (int shape = 0; shape < D::numShapes; ++shape)
            for (int m = 0; m <= 3; ++m)
            {
                auto d = makeDsp();
                auto x = drums (0.8f, 1.0f);
                Settings s;
                s.shape = shape;
                s.driveDb = 24.0f;
                s.ceilingDb = -3.0f;
                s.bias = shape == D::tube ? 0.0f : 0.4f;
                s.oversampling = m;
                run (*d, x, s);
                const float peakDb = pbtest::peakDb (x);
                const bool ok = pbtest::allFinite (x) && peakDb <= -3.0f + 0.001f;
                if (! ok)
                    worst << shapeNames[shape] << "/" << m << " " << pbtest::fmt (peakDb) << " dB  ";
                allOk = allOk && ok;
            }
        r.check (allOk, "alle Formen und Oversampling-Stufen: Spitze <= Ceiling -3 dB, endlich " + worst);

        // Wilde Automation: Parameter je Block zufällig, extreme Pegel, Stille, winzige Werte
        auto d = makeDsp();
        auto x = pbtest::noise (3.0, sr, 1.0f, 2, 9);
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            const float scale = (i / 4096) % 3 == 0 ? 1000.0f : (i / 4096) % 3 == 1 ? 1.0e-30f : 0.0f;
            x.setSample (0, i, x.getSample (0, i) * scale);
            x.setSample (1, i, x.getSample (1, i) * scale);
        }
        juce::Random rng (5);
        Settings s;
        run (*d, x, s, [&] (int, Settings& st)
        {
            st.shape = rng.nextInt (D::numShapes);
            st.driveDb = rng.nextFloat() * 24.0f;
            st.ceilingDb = -rng.nextFloat() * 24.0f;
            st.knee = rng.nextFloat();
            st.bias = rng.nextFloat() * 2.0f - 1.0f;
            st.mix = rng.nextFloat();
            st.outputDb = rng.nextFloat() * 48.0f - 24.0f;
            st.oversampling = rng.nextInt (4);
            st.autoGain = rng.nextBool();
            st.delta = rng.nextBool();
            for (int k = 0; k < D::numPoints; ++k)
            {
                st.px[(size_t) k] = rng.nextFloat() * 2.2f - 0.1f;
                st.py[(size_t) k] = rng.nextFloat() * 1.2f - 0.1f;
            }
        });
        r.check (pbtest::allFinite (x), "zufällige Automation, extreme Pegel, Stille: keine NaN/Inf");
    }

    //--- Transparent unter dem Ceiling, Auto Gain, Delta ---------------------------------------
    {
        auto d = makeDsp();
        auto in = pbtest::sine (440.0, 0.5, sr, 0.5f);
        auto x = in;
        Settings s;
        run (*d, x, s);
        r.check (maxAbsDiff (x, in, 0) < 1.0e-6f, "Hard ohne Oversampling unter dem Ceiling: unverändert, 0 Latenz");

        auto d2 = makeDsp();
        auto in2 = pbtest::sine (440.0, 0.5, sr, 0.03f);   // -30 dBFS, +12 dB Drive bleibt unter dem Ceiling
        auto x2 = in2;
        Settings s2;
        s2.driveDb = 12.0f;
        s2.autoGain = true;
        run (*d2, x2, s2);
        r.check (maxAbsDiff (x2, in2, 0) < 1.0e-5f, "Auto Gain: Drive wird ausgeglichen (Pegel gleich, solange nichts kappt)");

        auto d3 = makeDsp();
        auto x3 = in2;
        s2.delta = true;
        run (*d3, x3, s2);
        r.check (pbtest::peak (x3) < 1.0e-5f, "Delta ohne Kappen: Stille");

        auto d4 = makeDsp();
        auto x4 = pbtest::sine (440.0, 0.5, sr, 1.0f);
        Settings s4;
        s4.driveDb = 6.0f;
        s4.delta = true;
        run (*d4, x4, s4);
        r.check (pbtest::peakDb (x4, 4800) > -8.0f, "Delta mit Kappen: zeigt, was abgeschnitten wird");
    }

    //--- Klang: Obertöne, DC, eigene Kurve, Ausgang/Mix ----------------------------------------
    {
        const auto harmonics = [] (int shape, float bias, float driveDb)
        {
            auto d = makeDsp();
            auto x = pbtest::sine (500.0, 1.0, sr, 0.5f);
            Settings s;
            s.shape = shape;
            s.bias = bias;
            s.driveDb = driveDb;
            run (*d, x, s);
            const int start = 12000, len = 24000;
            return std::make_pair (pbtest::toDb (pbtest::magnitudeAt (x, 1000.0, sr, 0, start, len)) - pbtest::toDb (pbtest::magnitudeAt (x, 500.0, sr, 0, start, len)),
                                   pbtest::toDb (pbtest::magnitudeAt (x, 1500.0, sr, 0, start, len)) - pbtest::toDb (pbtest::magnitudeAt (x, 500.0, sr, 0, start, len)));
        };
        const auto hardH = harmonics (D::hard, 0.0f, 12.0f), tubeH = harmonics (D::tube, 0.0f, 12.0f), biasH = harmonics (D::soft, 0.6f, 12.0f);
        r.check (hardH.first < -60.0f && hardH.second > -20.0f, "Hard symmetrisch: nur ungerade Obertöne (H2 " + pbtest::fmt (hardH.first, 1)
                 + " dB, H3 " + pbtest::fmt (hardH.second, 1) + " dB)");
        r.check (tubeH.first > -40.0f, "Tube: gerade Obertöne (H2 " + pbtest::fmt (tubeH.first, 1) + " dB)");
        r.check (biasH.first > -30.0f, "Bias: gerade Obertöne (H2 " + pbtest::fmt (biasH.first, 1) + " dB)");

        auto d = makeDsp();
        auto x = pbtest::sine (200.0, 3.0, sr, 0.8f);
        Settings s;
        s.shape = D::tube;
        s.driveDb = 12.0f;
        run (*d, x, s);
        r.check (std::abs (mean (x, (int) (2.0 * sr))) < 0.002f, "Tube: Gleichanteil wird gesperrt (Mittelwert " + pbtest::fmt (mean (x, (int) (2.0 * sr)), 5) + ")");

        auto d2 = makeDsp();
        auto x2 = pbtest::sine (200.0, 0.5, sr, 1.0f);
        Settings s2;
        s2.shape = D::curve;
        s2.driveDb = 12.0f;
        s2.py = { 0.3f, 0.4f, 0.5f, 0.5f, 0.5f };
        run (*d2, x2, s2);
        r.check (pbtest::near (pbtest::peakDb (x2, 4800), pbtest::toDb (0.5f), 0.05f), "eigene Kurve wird benutzt (flach bei 0,5 -> Spitze -6 dB)");

        auto d3 = makeDsp();
        auto x3 = pbtest::sine (200.0, 0.5, sr, 0.25f);
        Settings s3;
        s3.outputDb = -6.0f;
        run (*d3, x3, s3);
        r.check (pbtest::near (pbtest::peakDb (x3, 4800), pbtest::toDb (0.25f) - 6.0f, 0.02f), "Output -6 dB");
    }

    //--- Anzeige-Daten ---------------------------------------------------------------------------
    {
        auto d = makeDsp();
        auto x = pbtest::sine (200.0, 1.0, sr, 1.0f);
        Settings s;
        s.driveDb = 6.0f;
        s.ceilingDb = -6.0f;
        run (*d, x, s);
        D::Frame f;
        int count = 0;
        float red = 0.0f, outMax = 0.0f;
        while (d->popFrame (f))
        {
            ++count;
            red = juce::jmax (red, f.reduction);
            outMax = juce::jmax (outMax, f.outMax);
        }
        r.check (count >= 55 && count <= 62, "Verlauf: ~60 Spalten je Sekunde (" + juce::String (count) + ")");
        r.check (pbtest::near (red, 12.0f, 0.2f), "Verlauf: Begrenzung 12 dB gemessen (" + pbtest::fmt (red, 2) + ")");
        r.check (outMax <= juce::Decibels::decibelsToGain (-6.0f) + 1.0e-6f, "Verlauf: Ausgang nie über dem Ceiling");
        std::array<float, D::numPairs> pi {}, po {};
        d->copyPairs (pi, po);
        bool onCurve = true;
        for (int i = 0; i < D::numPairs; ++i)
            onCurve = onCurve && pbtest::near (po[(size_t) i], D::shapeValue (D::hard, pi[(size_t) i], 0.0f, nullptr), 1.0e-5f);
        r.check (onCurve, "Spur: Wertepaare liegen auf der Kennlinie");
    }

    //--- Detail Preserve -----------------------------------------------------------------------
    {
        // Amount 0 = normaler Clip (Fokus egal), bitgenau
        auto d1 = makeDsp(), d2 = makeDsp();
        auto x1 = drums (1.0, 1.0f), x2 = x1;
        Settings s1, s2;
        s1.driveDb = s2.driveDb = 12.0f;
        s1.shape = s2.shape = D::soft;
        s2.preserve = 0.0f;
        s2.focusHz = 9000.0f;
        run (*d1, x1, s1);
        run (*d2, x2, s2);
        r.check (maxAbsDiff (x1, x2, 0) == 0.0f, "Detail Preserve 0 %: identisch zum normalen Clip");

        // Ceiling bleibt, keine NaN - alle Formen, alle Oversampling-Stufen, Amount 100 %
        bool ok = true;
        juce::String worst;
        for (int shape = 0; shape < D::numShapes; ++shape)
            for (int m = 0; m <= 3; ++m)
            {
                auto d = makeDsp();
                auto x = drums (0.6, 1.0f);
                Settings s;
                s.shape = shape;
                s.driveDb = 20.0f;
                s.ceilingDb = -2.0f;
                s.preserve = 1.0f;
                s.focusHz = 1000.0f;
                s.oversampling = m;
                run (*d, x, s);
                const bool fine = pbtest::allFinite (x) && pbtest::peakDb (x) <= -2.0f + 0.001f;
                if (! fine)
                    worst << shapeNames[shape] << "/" << m << " " << pbtest::fmt (pbtest::peakDb (x)) << " dB  ";
                ok = ok && fine;
            }
        r.check (ok, "Detail Preserve 100 %: Spitze <= Ceiling, endlich (alle Formen/Stufen) " + worst);

        // Höhen bleiben eher erhalten: 100 Hz laut + 8 kHz leise, Hard mit 12 dB Drive
        const auto highAfter = [] (float amount)
        {
            auto d = makeDsp();
            auto x = pbtest::sine (100.0, 1.0, sr, 0.9f);
            auto hf = pbtest::sine (8000.0, 1.0, sr, 0.05f);
            for (int ch = 0; ch < 2; ++ch)
                x.addFrom (ch, 0, hf, ch, 0, x.getNumSamples());
            Settings s;
            s.driveDb = 12.0f;
            s.preserve = amount;
            s.focusHz = 3000.0f;
            s.oversampling = 2;
            run (*d, x, s);
            return pbtest::toDb (pbtest::magnitudeAt (x, 8000.0, sr, 0, 12000, 24000));
        };
        const float plain = highAfter (0.0f), kept = highAfter (1.0f);
        r.check (kept > plain + 6.0f, "Detail Preserve erhält Höhen: 8 kHz " + pbtest::fmt (plain, 1) + " -> " + pbtest::fmt (kept, 1) + " dB");

        // Zufällige Automation inkl. Preserve/Fokus: keine NaN
        auto d = makeDsp();
        auto x = pbtest::noise (2.0, sr, 4.0f, 2, 11);
        juce::Random rng (3);
        Settings s;
        run (*d, x, s, [&] (int, Settings& st)
        {
            st.shape = rng.nextInt (D::numShapes);
            st.driveDb = rng.nextFloat() * 24.0f;
            st.preserve = rng.nextFloat();
            st.focusHz = 500.0f + rng.nextFloat() * 11500.0f;
            st.oversampling = rng.nextInt (4);
        });
        r.check (pbtest::allFinite (x), "Detail Preserve mit Automation: keine NaN/Inf");
    }

    //--- Schnappschuss (Anzeige Statisch) -------------------------------------------------------
    {
        // ohne Tempo: 2 s
        auto d = makeDsp();
        auto x = pbtest::sine (200.0, 2.5, sr, 1.0f);
        Settings s;
        s.driveDb = 6.0f;
        s.ceilingDb = -6.0f;
        run (*d, x, s);
        r.check (d->takeSnapshot() && d->snapshot().length == (int) (2.0 * sr) && d->snapshot().bar == 0,
                 "Schnappschuss ohne Tempo: 2 s");
        float outMax = 0.0f, inMax = 0.0f;
        for (int i = 0; i < d->snapshot().length; ++i)
        {
            outMax = juce::jmax (outMax, std::abs (d->snapshot().out[(size_t) i]));
            inMax = juce::jmax (inMax, std::abs (d->snapshot().in[(size_t) i]));
        }
        r.check (outMax <= juce::Decibels::decibelsToGain (-6.0f) + 1.0e-6f && inMax > 1.9f, "Schnappschuss: Eingang nach Drive, Ausgang <= Ceiling");
        r.check (! d->takeSnapshot(), "Schnappschuss: nur einmal abholbar");

        // mit Tempo: Takt 0,5 s, Takte beginnen bei 0,25 s, 0,75 s ...
        auto d2 = makeDsp();
        auto x2 = pbtest::sine (200.0, 1.6, sr, 0.5f);
        Settings s2;
        s2.hasTempo = true;
        s2.barSamples = 0.5 * sr;
        int bar = 1;
        run (*d2, x2, s2, [&] (int index, Settings& st)
        {
            const int start = index * block;
            const int next = (int) (0.25 * sr + (bar - 1) * 0.5 * sr);
            st.barStartOffset = next >= start && next < start + block ? next - start : -1;
            st.barNumber = bar;
            if (st.barStartOffset >= 0)
                ++bar;
        });
        const bool got = d2->takeSnapshot();
        r.check (got && d2->snapshot().length == (int) (0.5 * sr) && d2->snapshot().bar >= 1,
                 "Schnappschuss mit Tempo: genau ein Takt (" + juce::String (got ? d2->snapshot().length : 0) + " Samples, Takt "
                 + juce::String (got ? d2->snapshot().bar : 0) + ")");
    }

    return r.finish();
}
