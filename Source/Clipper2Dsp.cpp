#include "Clipper2Dsp.h"

using namespace juce;

//==============================================================================
// Eigene Kurve

float Clipper2Dsp::Curve::interpolate (const std::array<float, numPoints>& px, const std::array<float, numPoints>& py, float u)
{
    // Punkte: (0,0) plus die 5 Punkte nach x sortiert, mindestens 0,02 auseinander
    std::array<std::pair<float, float>, numPoints> sorted {};
    for (int i = 0; i < numPoints; ++i)
        sorted[(size_t) i] = { jlimit (0.02f, maxInput, std::isfinite (px[(size_t) i]) ? px[(size_t) i] : 1.0f),
                               jlimit (0.0f, 1.0f, std::isfinite (py[(size_t) i]) ? py[(size_t) i] : 1.0f) };
    std::sort (sorted.begin(), sorted.end(), [] (auto& a, auto& b) { return a.first < b.first; });

    constexpr int n = numPoints + 1;
    float x[n], y[n];
    x[0] = 0.0f;
    y[0] = 0.0f;
    for (int i = 0; i < numPoints; ++i)
    {
        x[i + 1] = jmax (sorted[(size_t) i].first, x[i] + 0.02f);
        y[i + 1] = sorted[(size_t) i].second;
    }

    if (u <= 0.0f)
        return 0.0f;
    if (u >= x[n - 1])
        return y[n - 1];

    // Steigungen (PCHIP, Fritsch-Carlson); am Ende 0, damit die Kurve weich in die Waagerechte läuft
    float h[n - 1], delta[n - 1], d[n];
    for (int k = 0; k < n - 1; ++k)
    {
        h[k] = x[k + 1] - x[k];
        delta[k] = (y[k + 1] - y[k]) / h[k];
    }
    {
        float d0 = ((2.0f * h[0] + h[1]) * delta[0] - h[0] * delta[1]) / (h[0] + h[1]);
        if (d0 * delta[0] <= 0.0f)
            d0 = 0.0f;
        else if (delta[0] * delta[1] <= 0.0f && std::abs (d0) > 3.0f * std::abs (delta[0]))
            d0 = 3.0f * delta[0];
        d[0] = d0;
    }
    for (int k = 1; k < n - 1; ++k)
    {
        if (delta[k - 1] * delta[k] <= 0.0f)
            d[k] = 0.0f;
        else
        {
            const float w1 = 2.0f * h[k] + h[k - 1], w2 = h[k] + 2.0f * h[k - 1];
            d[k] = (w1 + w2) / (w1 / delta[k - 1] + w2 / delta[k]);
        }
    }
    d[n - 1] = 0.0f;

    int k = 0;
    while (k < n - 2 && u > x[k + 1])
        ++k;
    const float t = (u - x[k]) / h[k], t2 = t * t, t3 = t2 * t;
    const float v = (2.0f * t3 - 3.0f * t2 + 1.0f) * y[k] + (t3 - 2.0f * t2 + t) * h[k] * d[k]
                  + (-2.0f * t3 + 3.0f * t2) * y[k + 1] + (t3 - t2) * h[k] * d[k + 1];
    return jlimit (0.0f, 1.0f, v);
}

void Clipper2Dsp::Curve::build (const std::array<float, numPoints>& px, const std::array<float, numPoints>& py)
{
    for (int i = 0; i <= tableSize; ++i)
        table[(size_t) i] = interpolate (px, py, maxInput * (float) i / (float) tableSize);
    table[tableSize + 1] = table[tableSize];
}

float Clipper2Dsp::Curve::eval (float u) const noexcept
{
    if (! (u > 0.0f))
        return 0.0f;
    if (u >= maxInput)
        return table[tableSize];
    const float pos = u * (float) tableSize / maxInput;
    const int i = (int) pos;
    const float f = pos - (float) i;
    return table[(size_t) i] + f * (table[(size_t) i + 1] - table[(size_t) i]);
}

//==============================================================================
// Kennlinien

float Clipper2Dsp::shapeValue (int shape, float u, float knee, const Curve* curveTable) noexcept
{
    if (! std::isfinite (u))
        return 0.0f;
    const float a = std::abs (u), sign = u < 0.0f ? -1.0f : 1.0f;
    float y = 0.0f;
    switch (shape)
    {
        case soft:
            return std::tanh (u);
        case cubic:
        {
            const float t = a * (2.0f / 3.0f);
            y = t >= 1.0f ? 1.0f : 1.5f * t - 0.5f * t * t * t;
            break;
        }
        case tube:
            return u >= 0.0f ? 1.0f - std::exp (-u) : -0.85f * std::tanh (a / 0.85f);
        case fold:
            y = 1.0f - std::abs (std::fmod (a + 1.0f, 4.0f) - 2.0f);
            break;
        case curve:
            y = curveTable != nullptr ? curveTable->eval (a) : jmin (a, 1.0f);
            break;
        case hard:
        default:
        {
            const float k = jlimit (0.0f, 0.5f, knee * 0.5f);
            if (k < 1.0e-4f)          y = jmin (a, 1.0f);
            else if (a <= 1.0f - k)   y = a;
            else if (a >= 1.0f + k)   y = 1.0f;
            else
            {
                const float d = a - (1.0f - k);
                y = a - d * d / (4.0f * k);
            }
            break;
        }
    }
    return sign * y;
}

//==============================================================================

void Clipper2Dsp::prepare (double sr, int maxBlockSize, int numChannels)
{
    sampleRate = sr;
    maxBlock = jmax (1, maxBlockSize);
    channels = jlimit (1, 2, numChannels);

    int maxLatency = 0;
    for (int k = 0; k < 3; ++k)
    {
        os[k] = std::make_unique<dsp::Oversampling<float>> ((size_t) channels, (size_t) (k + 1),
                                                           dsp::Oversampling<float>::filterHalfBandFIREquiripple, false, true);
        os[k]->initProcessing ((size_t) maxBlock);
        maxLatency = jmax (maxLatency, (int) std::lround (os[k]->getLatencyInSamples()));
    }

    for (auto* v : { &driveRun, &ceilingRun, &kneeRun, &biasRun, &inLoRun, &inHiRun, &preserveRun, &plainLoRun, &plainHiRun, &in0Run, &plain0Run })
        v->assign ((size_t) maxBlock, 0.0f);
    dry.setSize (channels, maxBlock);
    delayLine.setSize (channels, maxLatency + 1);

    for (auto* v : { &drive, &ceiling, &outGain, &autoGainValue })
        v->reset (sr, 0.02);
    for (auto* v : { &mix, &knee, &bias, &preserve })
        v->reset (sr, 0.02);

    const int snapCap = (int) std::ceil (sr * maxSnapshotSeconds);
    for (auto& sn : snaps)
    {
        for (auto* v : { &sn.in, &sn.plain, &sn.out })
            v->assign ((size_t) snapCap, 0.0f);
        sn.length = 0;
        sn.sampleRate = sr;
    }

    dcCoeff = (float) std::exp (-MathConstants<double>::twoPi * 5.0 / sr);
    frameLength = jmax (1, (int) std::lround (sr / framesPerSecond));
    reset();
}

void Clipper2Dsp::reset()
{
    for (auto& o : os)
        if (o != nullptr)
            o->reset();
    delayLine.clear();
    delayWrite = 0;
    dcX1 = {};
    dcY1 = {};
    current = {};
    frameCount = 0;
    svf1 = {};
    svf2 = {};
    snapPos = 0;
    snapWaiting = false;
    first = true;
}

void Clipper2Dsp::publishSnapshot()
{
    auto& sn = snaps[(size_t) snapWrite];
    // letzte Ausgangswerte (noch in der Latenz): normaler Clip als Näherung
    for (int k = jmax (0, snapPos - latencyFor (activeMode)); k < snapPos; ++k)
        sn.out[(size_t) k] = sn.plain[(size_t) k];
    sn.length = snapPos;
    sn.bar = snapBar;
    sn.sampleRate = sampleRate;
    snapWrite = snapReady.exchange (snapWrite | 4) & 3;
    snapPos = 0;
}

bool Clipper2Dsp::takeSnapshot()
{
    if ((snapReady.load() & 4) == 0)
        return false;
    snapRead = snapReady.exchange (snapRead) & 3;
    return true;
}

int Clipper2Dsp::latencyFor (int mode) const noexcept
{
    if (mode <= 0 || os[0] == nullptr)
        return 0;
    return (int) std::lround (os[jmin (mode, 3) - 1]->getLatencyInSamples());
}

bool Clipper2Dsp::popFrame (Frame& f)
{
    const auto scope = fifo.read (1);
    if (scope.blockSize1 > 0)
    {
        f = frames[(size_t) scope.startIndex1];
        return true;
    }
    return false;
}

int Clipper2Dsp::copyPairs (std::array<float, numPairs>& in, std::array<float, numPairs>& out) const
{
    const int w = pairWrite.load();
    for (int i = 0; i < numPairs; ++i)
    {
        const int idx = (w + i) % numPairs;   // älteste zuerst
        in[(size_t) i] = pairIn[(size_t) idx].load (std::memory_order_relaxed);
        out[(size_t) i] = pairOut[(size_t) idx].load (std::memory_order_relaxed);
    }
    return numPairs;
}

void Clipper2Dsp::pushFrame()
{
    const float inPeak = jmax (std::abs (current.inMin), std::abs (current.inMax));
    const float outPeak = jmax (std::abs (current.outMin), std::abs (current.outMax));
    current.reduction = inPeak > 1.0e-6f
        ? jmax (0.0f, Decibels::gainToDecibels (inPeak) - Decibels::gainToDecibels (jmax (outPeak, 1.0e-9f)))
        : 0.0f;
    if (current.reduction > reductionDb.load())
        reductionDb.store (current.reduction);

    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
        frames[(size_t) scope.startIndex1] = current;
    current = {};
}

void Clipper2Dsp::process (AudioBuffer<float>& buffer, const Settings& s)
{
    const int numChannels = jmin (channels, buffer.getNumChannels());
    const int n = buffer.getNumSamples();
    if (numChannels <= 0 || n <= 0 || os[0] == nullptr)
        return;

    const int mode = jlimit (0, 3, s.oversampling);
    if (mode != activeMode)
    {
        activeMode = mode;
        if (mode > 0)
            os[mode - 1]->reset();
    }
    const int latency = latencyFor (mode);
    const int shape = jlimit (0, (int) numShapes - 1, s.shape);

    if (shape == curve && (s.px != builtPx || s.py != builtPy))
    {
        curveTable.build (s.px, s.py);
        builtPx = s.px;
        builtPy = s.py;
    }

    const bool dc = needsDcBlock (shape, s.bias);
    if (dc && ! dcActive)
    {
        dcX1 = {};
        dcY1 = {};
    }
    dcActive = dc;

    const float driveGain = Decibels::decibelsToGain (jlimit (0.0f, 24.0f, s.driveDb));
    const float ceilingGain = Decibels::decibelsToGain (jlimit (-24.0f, 0.0f, s.ceilingDb));
    const float outputGain = Decibels::decibelsToGain (jlimit (-24.0f, 24.0f, s.outputDb));
    const float agGain = s.autoGain ? 1.0f / driveGain : 1.0f;
    const float mixValue = jlimit (0.0f, 1.0f, s.mix);
    if (first)
    {
        drive.setCurrentAndTargetValue (driveGain);
        ceiling.setCurrentAndTargetValue (ceilingGain);
        outGain.setCurrentAndTargetValue (outputGain);
        autoGainValue.setCurrentAndTargetValue (agGain);
        mix.setCurrentAndTargetValue (mixValue);
        knee.setCurrentAndTargetValue (s.knee);
        bias.setCurrentAndTargetValue (s.bias);
        preserve.setCurrentAndTargetValue (jlimit (0.0f, 1.0f, s.preserve));
        first = false;
    }
    drive.setTargetValue (driveGain);
    ceiling.setTargetValue (ceilingGain);
    outGain.setTargetValue (outputGain);
    autoGainValue.setTargetValue (agGain);
    mix.setTargetValue (mixValue);
    knee.setTargetValue (jlimit (0.0f, 1.0f, s.knee));
    bias.setTargetValue (jlimit (-1.0f, 1.0f, s.bias));
    preserve.setTargetValue (jlimit (0.0f, 1.0f, s.preserve));

    // Detail Preserve: SVF-Koeffizienten für die Rate der Kennlinie
    if (svfMode != mode)
    {
        svf1 = {};
        svf2 = {};
        svfMode = mode;
    }
    const double rate = sampleRate * (double) (1 << mode);
    const float g = (float) std::tan (MathConstants<double>::pi * jlimit (20.0, rate * 0.45, (double) jlimit (500.0f, 12000.0f, s.focusHz)) / rate);
    const float kq = MathConstants<float>::sqrt2;
    const float a1 = 1.0f / (1.0f + g * (g + kq)), a2 = g * a1, a3 = g * a2;

    // Schnappschuss: Länge eines Takts bzw. fester Zeitraum
    const int snapCap = (int) snaps[0].in.size();
    snapTarget = s.hasTempo && s.barSamples > 1.0 ? jmin (snapCap, (int) std::lround (s.barSamples))
                                                  : jmin (snapCap, (int) std::lround (sampleRate * fixedSnapshotSeconds));
    if (s.hasTempo != snapHadTempo)
    {
        snapHadTempo = s.hasTempo;
        snapPos = 0;
        snapWaiting = s.hasTempo;   // mit Tempo erst am nächsten Taktanfang beginnen
        snapBar = 0;
    }

    const int dlSize = delayLine.getNumSamples();

    for (int start = 0; start < n; start += maxBlock)
    {
        const int len = jmin (maxBlock, n - start);
        AudioBuffer<float> part (buffer.getArrayOfWritePointers(), numChannels, start, len);

        // Trocken: um die Latenz verzögert
        int w = delayWrite;
        for (int i = 0; i < len; ++i)
        {
            const int r = ((w - latency) % dlSize + dlSize) % dlSize;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                delayLine.setSample (ch, w, part.getSample (ch, i));
                dry.setSample (ch, i, delayLine.getSample (ch, r));
            }
            w = (w + 1) % dlSize;
        }
        delayWrite = w;

        // Drive, normieren auf das Ceiling
        for (int i = 0; i < len; ++i)
        {
            const float d = drive.getNextValue(), c = ceiling.getNextValue();
            driveRun[(size_t) i] = d;
            ceilingRun[(size_t) i] = c;
            kneeRun[(size_t) i] = knee.getNextValue();
            biasRun[(size_t) i] = bias.getNextValue();
            preserveRun[(size_t) i] = preserve.getNextValue();
            float lo = 0.0f, hi = 0.0f, plo = 0.0f, phi = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const float v = part.getSample (ch, i) * d;
                // normaler Clip ohne Detail Preserve und ohne Oversampling - nur für die Anzeige
                const float plain = jlimit (-1.0f, 1.0f, shapeWithBias (shape, v / c, kneeRun[(size_t) i], biasRun[(size_t) i], &curveTable)) * c;
                lo = jmin (lo, v);
                hi = jmax (hi, v);
                plo = jmin (plo, plain);
                phi = jmax (phi, plain);
                if (ch == 0)
                {
                    in0Run[(size_t) i] = v;
                    plain0Run[(size_t) i] = plain;
                }
                part.setSample (ch, i, v / c);
            }
            inLoRun[(size_t) i] = lo;
            inHiRun[(size_t) i] = hi;
            plainLoRun[(size_t) i] = plo;
            plainHiRun[(size_t) i] = phi;
        }

        // Kennlinie
        const auto shapeBlock = [&] (float* x, int count, int factor, int ch)
        {
            const bool recordPairs = ch == 0;
            const int stride = 16 * factor;
            float ic1 = svf1[(size_t) ch], ic2 = svf2[(size_t) ch];
            for (int i = 0; i < count; ++i)
            {
                const size_t base = (size_t) (i / factor);
                const float u = std::isfinite (x[i]) ? x[i] : 0.0f;
                float y = shapeWithBias (shape, u, kneeRun[base], biasRun[base], &curveTable);

                // Detail Preserve: Tiefen durch die Kennlinie, Höhen daran vorbei
                const float v3 = u - ic2, v1 = a1 * ic1 + a2 * v3, low = ic2 + a2 * ic1 + a3 * v3;
                ic1 = 2.0f * v1 - ic1;
                ic2 = 2.0f * low - ic2;
                const float a = preserveRun[base];
                if (a > 1.0e-6f)
                    y = (1.0f - a) * y + a * (shapeWithBias (shape, low, kneeRun[base], biasRun[base], &curveTable) + (u - low));
                x[i] = y;
                if (recordPairs && ++pairCounter >= stride)
                {
                    pairCounter = 0;
                    const int pw = pairWrite.load (std::memory_order_relaxed);
                    pairIn[(size_t) pw].store (u, std::memory_order_relaxed);
                    pairOut[(size_t) pw].store (y, std::memory_order_relaxed);
                    pairWrite.store ((pw + 1) % numPairs);
                }
            }
            if (! std::isfinite (ic1) || ! std::isfinite (ic2))
                ic1 = ic2 = 0.0f;
            svf1[(size_t) ch] = ic1;
            svf2[(size_t) ch] = ic2;
        };

        if (mode == 0)
        {
            for (int ch = 0; ch < numChannels; ++ch)
                shapeBlock (part.getWritePointer (ch), len, 1, ch);
        }
        else
        {
            dsp::AudioBlock<float> block (part);
            auto up = os[mode - 1]->processSamplesUp (block);
            for (size_t ch = 0; ch < up.getNumChannels(); ++ch)
                shapeBlock (up.getChannelPointer (ch), (int) up.getNumSamples(), 1 << mode, (int) ch);
            os[mode - 1]->processSamplesDown (block);
        }

        // DC-Sperre, harte Grenze, Ceiling, Auto Gain, Mix/Delta, Output
        for (int i = 0; i < len; ++i)
        {
            const float c = ceilingRun[(size_t) i];
            const float ag = autoGainValue.getNextValue(), m = mix.getNextValue(), og = outGain.getNextValue();
            float wet0 = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                float y = part.getSample (ch, i);
                if (dcActive)
                {
                    const float out = y - dcX1[(size_t) ch] + dcCoeff * dcY1[(size_t) ch];
                    dcX1[(size_t) ch] = y;
                    dcY1[(size_t) ch] = out;
                    y = out;
                }
                if (! std::isfinite (y))
                    y = 0.0f;
                const float wet = jlimit (-1.0f, 1.0f, y) * c;
                if (ch == 0)
                    wet0 = wet;
                current.outMin = jmin (current.outMin, wet);
                current.outMax = jmax (current.outMax, wet);

                const float d = dry.getSample (ch, i);
                const float wetLevel = wet * ag;
                const float out = s.delta ? (wetLevel - d) * m : d * (1.0f - m) + wetLevel * m;
                part.setSample (ch, i, out * og);
            }
            // Schnappschuss (Kanal 1): neuer Takt beginnt hier, oder der Zeitraum ist voll
            if (s.hasTempo && start + i == s.barStartOffset)
            {
                if (snapPos > snapTarget / 4 && ! snapWaiting)
                    publishSnapshot();
                snapPos = 0;
                snapWaiting = false;
                snapBar = s.barNumber;
            }
            if (! snapWaiting)
            {
                auto& sn = snaps[(size_t) snapWrite];
                sn.in[(size_t) snapPos] = in0Run[(size_t) i];
                sn.plain[(size_t) snapPos] = plain0Run[(size_t) i];
                // Ausgang kommt um die Latenz später: an die Stelle seines Eingangs schreiben
                if (snapPos >= latency)
                    sn.out[(size_t) (snapPos - latency)] = wet0;
                sn.ceiling = c;
                if (++snapPos >= snapTarget)
                {
                    publishSnapshot();
                    snapWaiting = s.hasTempo;   // mit Tempo: auf den nächsten Taktanfang warten
                }
            }

            current.plainMin = jmin (current.plainMin, plainLoRun[(size_t) i]);
            current.plainMax = jmax (current.plainMax, plainHiRun[(size_t) i]);
            current.inMin = jmin (current.inMin, inLoRun[(size_t) i]);
            current.inMax = jmax (current.inMax, inHiRun[(size_t) i]);
            current.ceiling = c;
            if (++frameCount >= frameLength)
            {
                frameCount = 0;
                pushFrame();
            }
        }
    }
}
