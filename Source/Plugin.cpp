#include "PbPlugin.h"
#include "Clipper2Dsp.h"
#include "ProEditor.h"

using namespace juce;

namespace
{
    constexpr int numPoints = Clipper2Dsp::numPoints;
    const float defaultPx[numPoints] { 0.25f, 0.5f, 0.8f, 1.2f, 2.0f };
    const float defaultPy[numPoints] { 0.25f, 0.5f, 0.75f, 0.93f, 1.0f };
}

/** FH Clipper 2: Clipper mit formbarer Kennlinie (Hard, Soft, Cubic, Tube, Fold, eigene Kurve), Drive, Ceiling, Knee,
    Bias, Mix, Output, Oversampling 2x/4x/8x, Auto Gain und Delta. Ohne Oversampling keine Latenz. */
class Clipper2Processor : public pb::Processor
{
public:
    Clipper2Processor() : pb::Processor (createLayout())
    {
        const char* ids[] { "shape", "drive", "ceiling", "knee", "bias", "mix", "output", "os", "autogain", "delta", "preserve", "focus" };
        for (size_t k = 0; k < raw.size(); ++k)
            raw[k] = params.getRawParameterValue (ids[k]);
        for (int i = 0; i < numPoints; ++i)
        {
            pointX[(size_t) i] = params.getRawParameterValue (clip2ui::pointId (i, 'x'));
            pointY[(size_t) i] = params.getRawParameterValue (clip2ui::pointId (i, 'y'));
        }
    }

    static pb::Layout createLayout()
    {
        pb::Layout layout;
        layout.add (pb::choiceParam ("shape", "param.shape", { "choice.shape.hard", "choice.shape.soft", "choice.shape.cubic",
                                                               "choice.shape.tube", "choice.shape.fold", "choice.shape.curve" }, 0));
        layout.add (pb::dbParam ("drive", "param.drive", 0.0f, 24.0f, 0.0f));
        layout.add (pb::dbParam ("ceiling", "param.ceiling", -24.0f, 0.0f, 0.0f));
        layout.add (pb::percentParam ("knee", "param.knee", 0.0f));
        layout.add (pb::floatParam ("bias", "param.bias", -100.0f, 100.0f, 0.0f, {}, 0.0f, 0));
        layout.add (pb::percentParam ("mix", "param.mix", 1.0f));
        layout.add (pb::dbParam ("output", "param.output", -24.0f, 24.0f, 0.0f));
        layout.add (pb::choiceParam ("os", "param.os", { "choice.os.off", "2x", "4x", "8x" }, 0));
        layout.add (pb::boolParam ("autogain", "param.autogain", false));
        layout.add (pb::boolParam ("delta", "param.delta", false));
        layout.add (pb::percentParam ("preserve", "param.preserve", 0.0f));
        layout.add (pb::hzParam ("focus", "param.focus", 500.0f, 12000.0f, 3000.0f));
        for (int i = 0; i < numPoints; ++i)
        {
            layout.add (pb::floatParam (clip2ui::pointId (i, 'x'), "param." + clip2ui::pointId (i, 'x'), 0.02f, Clipper2Dsp::maxInput, defaultPx[i], {}, 0.0f, 2));
            layout.add (pb::floatParam (clip2ui::pointId (i, 'y'), "param." + clip2ui::pointId (i, 'y'), 0.0f, 1.0f, defaultPy[i], {}, 0.0f, 2));
        }
        return layout;
    }

    StringArray getEditorParameters() const override { return {}; }   // eigener Editor (createEditor)

    Colour getPluginColour() const override { return clip2ui::accent().dark; }

    // Editor der FH Profi-Linie. Editor-Bild ohne Host (PB_DEMO): eigene Kurve, ein Drum-Loop durch einen zweiten DSP.
    AudioProcessorEditor* createEditor() override
    {
        if (SystemStats::getEnvironmentVariable ("PB_DEMO", {}).isNotEmpty())
        {
            const auto view = SystemStats::getEnvironmentVariable ("PB_DEMO_VIEW", "curve");
            const float shape = view == "tube" ? (float) Clipper2Dsp::tube : view == "hard" ? (float) Clipper2Dsp::hard : (float) Clipper2Dsp::curve;
            const std::pair<const char*, float> demo[] { { "shape", shape }, { "drive", 9.0f }, { "ceiling", -1.0f }, { "os", 2.0f },
                                                         { "autogain", 1.0f }, { "mix", 1.0f }, { "knee", 0.3f }, { "preserve", 0.8f }, { "focus", 2000.0f },
                                                         { "p1x", 0.3f }, { "p1y", 0.38f }, { "p2x", 0.6f }, { "p2y", 0.62f },
                                                         { "p3x", 0.9f }, { "p3y", 0.78f }, { "p4x", 1.3f }, { "p4y", 0.9f },
                                                         { "p5x", 1.9f }, { "p5y", 0.97f } };
            for (auto& [id, v] : demo)
                if (auto* prm = params.getParameter (id))
                    prm->setValueNotifyingHost (prm->convertTo0to1 (v));

            demoDsp = std::make_unique<Clipper2Dsp>();
            constexpr double sr = 48000.0;
            demoDsp->prepare (sr, 512, 2);
            AudioBuffer<float> loop (2, (int) (sr * 4.9));
            fillDemoLoop (loop, sr);
            // 120 BPM, 4/4: Takt = 2 s; Takte beginnen bei 0, 2 s, 4 s
            auto s = settings();
            s.hasTempo = true;
            s.barSamples = sr * 2.0;
            for (int start = 0; start < loop.getNumSamples(); start += 512)
            {
                const int len = jmin (512, loop.getNumSamples() - start);
                const int barStart = (int) (std::ceil (start / s.barSamples) * s.barSamples);
                s.barStartOffset = barStart < start + len ? barStart - start : -1;
                s.barNumber = (int) (barStart / s.barSamples) + 1;
                AudioBuffer<float> view512 (loop.getArrayOfWritePointers(), 2, start, len);
                demoDsp->process (view512, s);
            }
            auto* editor = new clip2ui::Editor (*this, *demoDsp, true, SystemStats::getEnvironmentVariable ("PB_DEMO_VIEW", {}) == "static");
            // Editor-Bild in anderer Fenstergröße (z. B. PB_DEMO_WIDTH=720 für das kleinste Fenster)
            if (const int w = SystemStats::getEnvironmentVariable ("PB_DEMO_WIDTH", {}).getIntValue(); w > 0)
                editor->setSize (w, w * 5 / 8);
            return editor;
        }
        return new clip2ui::Editor (*this, dsp, false, false);
    }

    // Werks-Presets: je Kategorie von sanft bis extrem. Nur Abweichungen vom Standard (Hard, Drive 0, Ceiling 0,
    // Knee 0, Mix 100 %, Oversampling Aus). shape: 0 Hard, 1 Soft, 2 Cubic, 3 Tube, 4 Fold, 5 Curve. os: 0 Aus, 1 2x, 2 4x, 3 8x.
    std::vector<pb::Preset> getFactoryPresets() const override
    {
        return {
            { "Drums",   "Transienten kappen", { { "drive", 4 },  { "ceiling", -1 },   { "knee", 20 }, { "os", 1 } } },
            { "Drums",   "Drumbus dicht",      { { "shape", 1 },  { "drive", 8 },  { "ceiling", -1 }, { "autogain", 1 }, { "mix", 80 }, { "preserve", 50 }, { "os", 1 } } },
            { "Drums",   "Snare Knall",        { { "shape", 2 },  { "drive", 10 }, { "ceiling", -2 }, { "autogain", 1 }, { "os", 2 } } },

            { "Bass",    "Bass Röhre",         { { "shape", 3 },  { "drive", 9 },  { "ceiling", -3 }, { "autogain", 1 }, { "os", 1 } } },
            { "Bass",    "808 Biss",           { { "shape", 2 },  { "drive", 12 }, { "ceiling", -2 }, { "autogain", 1 }, { "mix", 70 }, { "os", 2 } } },

            { "Gesang",  "Gesang Spitzen",     { { "shape", 1 },  { "drive", 3 },  { "ceiling", -2 }, { "mix", 60 }, { "os", 1 } } },

            { "Master",  "Master sauber",      { { "drive", 2 },  { "ceiling", -0.3f }, { "knee", 30 }, { "os", 3 } } },
            { "Master",  "Master laut",        { { "shape", 5 },  { "drive", 5 },  { "ceiling", -0.3f }, { "os", 3 }, { "preserve", 40 }, { "focus", 4000 },
                                                 { "p1x", 0.5f }, { "p1y", 0.5f }, { "p2x", 0.8f }, { "p2y", 0.78f }, { "p3x", 1.0f }, { "p3y", 0.9f },
                                                 { "p4x", 1.3f }, { "p4y", 0.98f }, { "p5x", 1.8f }, { "p5y", 1.0f } } },

            { "Kreativ", "Faltung",            { { "shape", 4 },  { "drive", 14 }, { "ceiling", -3 }, { "mix", 70 }, { "os", 3 } } },
            { "Kreativ", "Halbwelle",          { { "shape", 3 },  { "drive", 10 }, { "bias", 60 },    { "ceiling", -3 }, { "autogain", 1 }, { "os", 2 } } },
            { "Kreativ", "Stufenkurve",        { { "shape", 5 },  { "drive", 8 },  { "ceiling", -2 }, { "os", 3 },
                                                 { "p1x", 0.3f }, { "p1y", 0.4f }, { "p2x", 0.6f }, { "p2y", 0.42f }, { "p3x", 0.9f }, { "p3y", 0.75f },
                                                 { "p4x", 1.2f }, { "p4y", 0.78f }, { "p5x", 1.6f }, { "p5y", 1.0f } } },
        };
    }

    void prepareDsp (double newSampleRate, int maxBlockSize, int numChannels) override
    {
        dsp.prepare (newSampleRate, maxBlockSize, numChannels);
        setDspLatency (dsp.latencyFor ((int) raw[OS]->load()));
    }

    void resetDsp() override { dsp.reset(); }

    void processDsp (AudioBuffer<float>& buffer) override
    {
        auto s = settings();
        readTransport (s, buffer.getNumSamples());
        dsp.process (buffer, s);
        setDspLatency (dsp.getLatency());
    }

    Clipper2Dsp dsp;

private:
    Clipper2Dsp::Settings settings()
    {
        Clipper2Dsp::Settings s;
        s.shape = (int) raw[SHAPE]->load();
        s.driveDb = raw[DRIVE]->load();
        s.ceilingDb = raw[CEILING]->load();
        s.knee = raw[KNEE]->load();
        s.bias = raw[BIAS]->load() / 100.0f;
        s.mix = raw[MIX]->load();
        s.outputDb = raw[OUTPUT]->load();
        s.oversampling = (int) raw[OS]->load();
        s.autoGain = raw[AUTOGAIN]->load() > 0.5f;
        s.delta = raw[DELTA]->load() > 0.5f;
        s.preserve = raw[PRESERVE]->load();
        s.focusHz = raw[FOCUS]->load();
        for (int i = 0; i < numPoints; ++i)
        {
            s.px[(size_t) i] = pointX[(size_t) i]->load();
            s.py[(size_t) i] = pointY[(size_t) i]->load();
        }
        return s;
    }

    /** Takt aus dem Host-Tempo für den Schnappschuss (nur bei laufendem Transport mit Tempo und Position). */
    void readTransport (Clipper2Dsp::Settings& s, int numSamples)
    {
        auto* head = getPlayHead();
        if (head == nullptr)
            return;
        const auto pos = head->getPosition();
        if (! pos.hasValue() || ! pos->getIsPlaying())
            return;
        const auto bpm = pos->getBpm();
        const auto ppq = pos->getPpqPosition();
        if (! bpm.hasValue() || ! ppq.hasValue() || *bpm <= 1.0)
            return;
        const auto sig = pos->getTimeSignature().orFallback (AudioPlayHead::TimeSignature {});
        const double beatsPerBar = jmax (0.25, sig.numerator * 4.0 / jmax (1, sig.denominator));
        const double sr = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
        s.hasTempo = true;
        s.barSamples = beatsPerBar * 60.0 / *bpm * sr;
        const double barPos = jmax (0.0, *ppq) / beatsPerBar;
        const double next = std::ceil (barPos - 1.0e-9);
        const double toNext = (next - barPos) * s.barSamples;
        if (toNext < (double) numSamples)
        {
            s.barStartOffset = jlimit (0, numSamples - 1, (int) std::floor (toNext));
            s.barNumber = (int) next + 1;
        }
    }

    /** Drum-Loop für das Editor-Bild: Kick, Snare, Hi-Hats, Bass, 120 BPM. */
    static void fillDemoLoop (AudioBuffer<float>& b, double sr)
    {
        b.clear();
        Random rng (7);
        const int beat = (int) (sr * 0.5);
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            const int inBeat = i % beat, beatNo = i / beat;
            const double t = inBeat / sr;
            float v = 0.0f;
            if (beatNo % 2 == 0)   // Kick
                v += 0.95f * (float) (std::exp (-t * 9.0) * std::sin (MathConstants<double>::twoPi * (48.0 * t + 90.0 * (1.0 - std::exp (-t * 30.0)) / 30.0)));
            else                   // Snare
                v += (float) std::exp (-t * 16.0) * (0.55f * (rng.nextFloat() * 2.0f - 1.0f)
                                                     + 0.35f * (float) std::sin (MathConstants<double>::twoPi * 190.0 * t));
            const double th = (i % (beat / 2)) / sr;   // Hi-Hats auf Achteln
            v += 0.22f * (float) std::exp (-th * 60.0) * (rng.nextFloat() * 2.0f - 1.0f);
            v += 0.22f * (float) std::sin (MathConstants<double>::twoPi * 55.0 * i / sr);   // Bass
            const float swell = 0.8f + 0.3f * (float) std::sin (MathConstants<double>::twoPi * 0.21 * i / sr);
            b.setSample (0, i, v * swell * 0.62f);
            b.setSample (1, i, v * swell * 0.6f);
        }
    }

    enum { SHAPE, DRIVE, CEILING, KNEE, BIAS, MIX, OUTPUT, OS, AUTOGAIN, DELTA, PRESERVE, FOCUS, NUM_RAW };
    std::array<std::atomic<float>*, NUM_RAW> raw {};
    std::array<std::atomic<float>*, numPoints> pointX {}, pointY {};
    std::unique_ptr<Clipper2Dsp> demoDsp;
};

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Clipper2Processor(); }
