#pragma once

#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

/**
    DSP von FH Clipper 2: Clipper mit formbarer Kennlinie (Wave Shaping).

      Eingang -> Drive -> / Ceiling (normiert: 1 = Ceiling) -> Kennlinie (optional 2x/4x/8x Oversampling)
              -> DC-Sperre (nur bei unsymmetrischen Formen) -> harte Grenze bei 1 -> * Ceiling
              -> Auto Gain (- Drive) -> Mix mit dem trockenen Signal (bzw. Delta = nass - trocken) -> Output

    Kennlinien f(u) auf dem normierten Pegel u (Ceiling = 1), alle mit Steigung 1 im Nullpunkt und |f| <= 1:
      Hard   bis 1 linear, darüber 1; Knee rundet quadratisch über [1-k, 1+k] (k = Knee * 0,5)
      Soft   tanh(u)
      Cubic  t = u * 2/3, f = 1,5 t - 0,5 t^3 bis t = 1, darüber 1
      Tube   unsymmetrisch: positiv 1 - e^(-u), negativ -0,85 tanh(|u| / 0,85) (gerade Obertöne, DC wird gesperrt)
      Fold   Dreieck: bis 1 linear, darüber zurückgefaltet (Periode 4)
      Curve  eigene Kurve aus 5 ziehbaren Punkten (0..2 x 0..1), monoton-kubisch (PCHIP) interpoliert,
             punktsymmetrisch; nach dem letzten Punkt waagerecht
    Bias verschiebt den Arbeitspunkt: f(u + b) - f(b) (unsymmetrisch, DC wird gesperrt).

    Detail Preserve (frequenzabhängiges Clippen): der normierte Eingang wird mit einem Zustandsvariablen-Tiefpass
    (TPT-SVF, 12 dB/Okt., Q 0,707, auf der Oversampling-Rate, keine Latenz) bei Focus in Tiefen L und Höhen H = u - L
    geteilt - die Summe ist exakt wieder u. Nur die Tiefen laufen durch die Kennlinie, die Höhen (Transienten-Spitzen,
    Obertöne, Luft) laufen daran vorbei:  y = (1 - a) f(u) + a (f(L) + H),  a = Amount. Amount 0 ist damit exakt der
    normale Clip. Was über dem Ceiling übrig bleibt, nimmt danach die harte Grenze - das Ceiling bleibt garantiert.

    Schnappschuss (Anzeige "Statisch"): Kanal 1 von Eingang (nach Drive), normalem Clip und Ausgang je Takt
    (Host-Tempo, bei stehendem Transport 2 s), lock-free über einen Dreifachpuffer an die Oberfläche.

    Latenz: Oversampling Aus = 0 Samples. 2x/4x/8x: linearphasige FIR-Halbbandfilter, ganzzahlige Latenz
    (latencyFor). Das trockene Signal wird für Mix und Delta um dieselbe Latenz verzögert.
*/
class Clipper2Dsp
{
public:
    enum Shape { hard, soft, cubic, tube, fold, curve, numShapes };
    static constexpr int numPoints = 5;
    static constexpr float maxInput = 2.0f;   // Kurve: Eingang 0 .. 2 (normiert, +6 dB über dem Ceiling)

    struct Settings
    {
        int shape = hard;
        float driveDb = 0.0f;     // 0..24
        float ceilingDb = 0.0f;   // -24..0
        float knee = 0.0f;        // 0..1 (nur Hard)
        float bias = 0.0f;        // -1..1
        float mix = 1.0f;         // 0..1
        float outputDb = 0.0f;    // -24..24
        int oversampling = 0;     // 0 Aus, 1 = 2x, 2 = 4x, 3 = 8x
        bool autoGain = false;    // Level Match: nass um -Drive
        bool delta = false;       // Ausgang = (nass - trocken) * Mix
        float preserve = 0.0f;    // Detail Preserve 0..1
        float focusHz = 3000.0f;  // Trennfrequenz Detail Preserve (500..12000)

        // Takt für den Schnappschuss (Processor aus dem Host-Tempo)
        bool hasTempo = false;
        double barSamples = 0.0;  // Länge eines Takts in Samples
        int barStartOffset = -1;  // Sample im Block, an dem ein neuer Takt beginnt (-1 = keiner)
        int barNumber = 0;        // Nummer dieses neuen Takts (1 = erster)
        std::array<float, numPoints> px { 0.25f, 0.5f, 0.8f, 1.2f, 2.0f };
        std::array<float, numPoints> py { 0.25f, 0.5f, 0.75f, 0.93f, 1.0f };
    };

    /** Eigene Kurve: PCHIP durch (0,0) und die Punkte (nach x sortiert), als Tabelle über 0..maxInput. */
    class Curve
    {
    public:
        Curve() { build ({ 0.25f, 0.5f, 0.8f, 1.2f, 2.0f }, { 0.25f, 0.5f, 0.75f, 0.93f, 1.0f }); }
        void build (const std::array<float, numPoints>& px, const std::array<float, numPoints>& py);
        /** Wert für einen positiven Eingang (0..). */
        float eval (float u) const noexcept;

        /** Interpolation direkt (ohne Tabelle) - für Tests und Anzeige. */
        static float interpolate (const std::array<float, numPoints>& px, const std::array<float, numPoints>& py, float u);

    private:
        static constexpr int tableSize = 1024;
        std::array<float, tableSize + 2> table {};
    };

    /** Kennlinie für einen normierten Eingang (signiert). curveTable nur für Shape::curve. */
    static float shapeValue (int shape, float u, float knee, const Curve* curveTable) noexcept;

    /** Mit Bias: f(u + b) - f(b), b = bias * 0,5. */
    static float shapeWithBias (int shape, float u, float knee, float bias, const Curve* curveTable) noexcept
    {
        if (std::abs (bias) < 1.0e-4f)
            return shapeValue (shape, u, knee, curveTable);
        const float b = bias * 0.5f;
        return shapeValue (shape, u + b, knee, curveTable) - shapeValue (shape, b, knee, curveTable);
    }

    /** Asymmetrische Formen erzeugen Gleichanteil - dann läuft die DC-Sperre (5 Hz). */
    static bool needsDcBlock (int shape, float bias) noexcept   { return shape == tube || std::abs (bias) >= 1.0e-4f; }

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();
    void process (juce::AudioBuffer<float>&, const Settings&);

    int latencyFor (int oversampling) const noexcept;
    int getLatency() const noexcept   { return latencyFor (activeMode); }

    //==============================================================================
    // Anzeige (Audio-Thread schreibt, Message-Thread liest)

    /** Eine Spalte des Verlaufs: Spitzen vor der Kennlinie (nach Drive) und danach (vor Auto Gain/Mix/Output),
        linear, absolut. reduction = stärkste Begrenzung in dB. */
    struct Frame
    {
        float inMin = 0, inMax = 0, outMin = 0, outMax = 0, plainMin = 0, plainMax = 0, ceiling = 1, reduction = 0;
    };

    /** Holt die nächste Spalte (false = keine neue). */
    bool popFrame (Frame&);

    /** Letzte Wertepaare (Eingang u, Ausgang f(u)) normiert, für die Spur auf der Kennlinie. */
    static constexpr int numPairs = 384;
    int copyPairs (std::array<float, numPairs>& in, std::array<float, numPairs>& out) const;

    /** Stärkste Begrenzung (dB) seit dem letzten Abruf. */
    float getAndResetReductionDb() noexcept   { return reductionDb.exchange (0.0f); }

    /** Schnappschuss eines Takts (Kanal 1, absolut): Eingang nach Drive, normaler Clip, Ausgang (vor Auto Gain/Mix). */
    struct Snapshot
    {
        std::vector<float> in, plain, out;
        int length = 0, bar = 0;   // bar 0 = ohne Tempo (fester Zeitraum)
        float ceiling = 1.0f;
        double sampleRate = 48000.0;
    };

    /** Neuer Schnappschuss fertig? Dann liegt er danach in snapshot() (nur Message-Thread). */
    bool takeSnapshot();
    const Snapshot& snapshot() const   { return snaps[(size_t) snapRead]; }
    static constexpr double fixedSnapshotSeconds = 2.0, maxSnapshotSeconds = 4.5;

    /** Spalten je Sekunde im Verlauf. */
    static constexpr double framesPerSecond = 60.0;

private:
    void pushFrame();
    void publishSnapshot();

    double sampleRate = 48000.0;
    int maxBlock = 512, channels = 2, activeMode = 0, dcShape = -1;
    bool first = true, dcActive = false;
    std::unique_ptr<juce::dsp::Oversampling<float>> os[3];   // 2x, 4x, 8x

    // Glättung (Grundrate)
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> drive { 1.0f }, ceiling { 1.0f }, outGain { 1.0f }, autoGainValue { 1.0f };
    juce::SmoothedValue<float> mix { 1.0f }, knee { 0.0f }, bias { 0.0f };
    std::vector<float> driveRun, ceilingRun, kneeRun, biasRun, inLoRun, inHiRun, preserveRun, plainLoRun, plainHiRun, in0Run, plain0Run;
    juce::SmoothedValue<float> preserve { 0.0f };

    // Detail Preserve: SVF-Tiefpass je Kanal (läuft immer mit, damit Einschalten nicht knackt)
    std::array<float, 2> svf1 {}, svf2 {};
    int svfMode = -1;

    // Schnappschuss: Dreifachpuffer (schreiben / fertig / lesen), Bit 4 = neu
    std::array<Snapshot, 3> snaps;
    int snapWrite = 0, snapRead = 2, snapPos = 0, snapTarget = 0, snapBar = 0;
    bool snapWaiting = false, snapHadTempo = false;
    std::atomic<int> snapReady { 1 };

    // Trocken (verzögert um die Latenz)
    juce::AudioBuffer<float> dry, delayLine;
    int delayWrite = 0;

    // DC-Sperre
    float dcCoeff = 0.9995f;
    std::array<float, 2> dcX1 {}, dcY1 {};

    // Eigene Kurve
    Curve curveTable;
    std::array<float, numPoints> builtPx {}, builtPy {};

    // Anzeige
    Frame current;
    int frameCount = 0, frameLength = 800;
    juce::AbstractFifo fifo { 512 };
    std::array<Frame, 512> frames {};
    std::array<std::atomic<float>, numPairs> pairIn {}, pairOut {};
    std::atomic<int> pairWrite { 0 };
    int pairCounter = 0;
    std::atomic<float> reductionDb { 0.0f };
};
