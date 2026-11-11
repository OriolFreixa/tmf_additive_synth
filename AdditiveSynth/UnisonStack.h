#pragma once

#include "AdditiveWavetableMath.h"
#include "tmf_intercept_synth/modulation/NormalizedModulation.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <juce_data_structures/juce_data_structures.h>
#include <string>
#include <vector>

namespace tmf::unisonStack
{
    inline constexpr int maxReaders = 4;
    inline constexpr int defaultVoices = 1;
    inline constexpr float minimumDetuneCents = 0.0f;
    inline constexpr float maximumDetuneCents = 50.0f;
    inline constexpr const char* voicesParameterId = "STACK_VOICES";
    inline constexpr const char* detuneParameterId = "STACK_DETUNE";

    /// Host range for `STACK_DETUNE`. Example: `detuneRange().convertFrom0to1 (1.0f)` is 50 cents.
    inline juce::NormalisableRange<float> detuneRange()
    {
        return { minimumDetuneCents, maximumDetuneCents, 0.01f };
    }

    inline int clampVoiceCount (int voices)
    {
        return juce::jlimit (1, maxReaders, voices);
    }

    inline int clampVoiceCount (float voices)
    {
        return clampVoiceCount (juce::roundToInt (voices));
    }

    inline float clampDetune (float cents)
    {
        return juce::jlimit (minimumDetuneCents, maximumDetuneCents, cents);
    }

    struct UnisonReader
    {
        float cents = 0.0f;
        float phase = 0.0f;
        float gain = 1.0f;
    };

    struct UnisonLayout
    {
        std::array<UnisonReader, maxReaders> readers {};
        int count = defaultVoices;
    };

    /// Places readers from -detune to +detune. One reader stays at 0 cents.
    /// Example: `layoutReaders (3, 10.0f).readers[2].cents` is +10.
    inline UnisonLayout layoutReaders (int voices, float detuneCents)
    {
        UnisonLayout layout;
        layout.count = clampVoiceCount (voices);
        const auto detune = clampDetune (detuneCents);
        const auto gain = 1.0f / std::sqrt (static_cast<float> (layout.count));
        for (int index = 0; index < layout.count; ++index)
        {
            const auto span = static_cast<float> (layout.count - 1);
            const auto position = layout.count == 1 ? 0.0f
                                                    : 2.0f * static_cast<float> (index) / span - 1.0f;
            auto& reader = layout.readers[static_cast<size_t> (index)];
            reader.cents = position * detune;
            reader.phase = juce::MathConstants<float>::twoPi * static_cast<float> (index) / static_cast<float> (layout.count);
            reader.gain = gain;
        }
        return layout;
    }

    inline constexpr size_t parameterCount = 2;

    /// Host ids appended after the stereo parameters. Example: `parameterIds().back()` is `STACK_DETUNE`.
    inline std::vector<std::string> parameterIds()
    {
        return { voicesParameterId, detuneParameterId };
    }

    inline void appendMissingDefault (juce::ValueTree& state, const char* id, float value)
    {
        const juce::String parameterId { id };
        if (state.getChildWithProperty ("id", parameterId).isValid())
            return;

        juce::ValueTree parameter { "PARAM" };
        parameter.setProperty ("id", parameterId, nullptr);
        parameter.setProperty ("value", value, nullptr);
        state.appendChild (parameter, nullptr);
    }

    /// Fills absent stack settings so an older preset cannot inherit the previous patch.
    /// Example: `replaceState (apvts, withDefaults (savedState))`.
    inline juce::ValueTree withDefaults (const juce::ValueTree& state)
    {
        auto restored = state.createCopy();
        if (!restored.isValid())
            return restored;

        appendMissingDefault (restored, voicesParameterId, static_cast<float> (defaultVoices));
        appendMissingDefault (restored, detuneParameterId, minimumDetuneCents);
        return restored;
    }

    /// Readers that share one stereo table. Playback gains are equal on both channels.
    class UnisonPlayback
    {
    public:
        bool setHosted (int voices, float detuneCents)
        {
            const auto clampedVoices = clampVoiceCount (voices);
            const auto clampedDetune = clampDetune (detuneCents);
            if (clampedVoices == hostedVoices && sameFloat (clampedDetune, hostedDetune))
                return false;

            hostedVoices = clampedVoices;
            hostedDetune = clampedDetune;
            return applyLayout();
        }

        bool setDetuneOffset (float normalizedOffset)
        {
            if (sameFloat (normalizedOffset, detuneOffset))
                return false;

            detuneOffset = normalizedOffset;
            return applyLayout();
        }

        bool retune (float newCentreFrequency, float newSampleRate)
        {
            centreFrequency = newCentreFrequency;
            cutoffCentre = newCentreFrequency;
            sampleRate = newSampleRate;
            return updateTuning();
        }

        /// Reserves harmonics for a centre the slice may reach. Playback frequency stays put.
        /// Example: reserving the glide destination rebuilds the table before the slide gets there.
        bool adoptSharpestCentre (float centreHz)
        {
            cutoffCentre = centreHz;
            const auto nextCutoff = harmonicCutoff (centreHz * readerSpread());
            const auto changed = nextCutoff != cutoffHarmonic;
            cutoffHarmonic = nextCutoff;
            return changed;
        }

        /// Updates phase increments for the audible centre without touching the reserved cutoff.
        void setPlaybackCentre (float centreHz)
        {
            centreFrequency = centreHz;
            writeIncrements();
        }

        float centreFrequencyHz() const noexcept { return centreFrequency; }

        float effectiveDetune() const noexcept
        {
            return NormalizedModulation::applyClampedToRange (hostedDetune, detuneOffset, detuneRange());
        }

        int readerCount() const noexcept { return activeReaders; }

        float readerCents (int index) const noexcept
        {
            if (index < 0 || index >= activeReaders)
                return 0.0f;
            return readers[static_cast<size_t> (index)].cents;
        }

        float readerPhase (int index) const noexcept
        {
            if (index < 0 || index >= activeReaders)
                return 0.0f;
            return readers[static_cast<size_t> (index)].phase;
        }

        /// Highest frequency the reserved cutoff must cover, including a glide still ahead.
        /// Example: one reader at the playback centre returns that centre.
        float sharpestFrequency() const
        {
            return std::max (centreFrequency, cutoffCentre) * readerSpread();
        }

        void addSamples (float* const* output,
            int channels,
            int numSamples,
            const float* const* target,
            const float* const* source,
            int& transitionSample,
            int transitionLength)
        {
            for (int sample = 0; sample < numSamples; ++sample)
                addFrame (output, channels, sample, target, source, transitionSample, transitionLength);
        }

    private:
        struct ActiveReader
        {
            float cents = 0.0f;
            float phase = 0.0f;
            float phaseIncrement = 0.0f;
            float gain = 1.0f;
        };

        bool applyLayout()
        {
            const auto layout = layoutReaders (hostedVoices, effectiveDetune());
            const auto previousCount = activeReaders;
            activeReaders = layout.count;
            for (int index = 0; index < activeReaders; ++index)
            {
                auto& reader = readers[static_cast<size_t> (index)];
                const auto& planned = layout.readers[static_cast<size_t> (index)];
                reader.cents = planned.cents;
                reader.gain = planned.gain;
                // Readers that are already sounding keep their phase. New ones start at the seed.
                if (index >= previousCount)
                    reader.phase = planned.phase;
            }
            return updateTuning();
        }

        bool updateTuning()
        {
            writeIncrements();
            const auto nextCutoff = harmonicCutoff (sharpestFrequency());
            const auto changed = nextCutoff != cutoffHarmonic;
            cutoffHarmonic = nextCutoff;
            return changed;
        }

        float readerSpread() const
        {
            auto maxCents = 0.0f;
            for (int index = 0; index < activeReaders; ++index)
                maxCents = std::max (maxCents, readers[static_cast<size_t> (index)].cents);
            return std::pow (2.0f, maxCents / 1200.0f);
        }

        void writeIncrements()
        {
            if (!(sampleRate > 0.0f))
                return;

            for (int index = 0; index < activeReaders; ++index)
            {
                auto& reader = readers[static_cast<size_t> (index)];
                const auto frequency = centreFrequency * std::pow (2.0f, reader.cents / 1200.0f);
                reader.phaseIncrement = juce::MathConstants<float>::twoPi * frequency / sampleRate;
            }
        }

        int harmonicCutoff (float frequency) const
        {
            if (!(frequency > 0.0f) || !(sampleRate > 0.0f))
                return 0;

            const auto nyquistFrequency = static_cast<int> (sampleRate / 2.0f);
            return static_cast<int> (static_cast<float> (nyquistFrequency) / frequency);
        }

        void addFrame (float* const* output,
            int channels,
            int sample,
            const float* const* target,
            const float* const* source,
            int& transitionSample,
            int transitionLength)
        {
            const bool fading = transitionSample < transitionLength;
            const float blend = fading ? static_cast<float> (transitionSample) / static_cast<float> (transitionLength) : 1.0f;
            for (int index = 0; index < activeReaders; ++index)
                addReaderSample (readers[static_cast<size_t> (index)], output, channels, sample, target, source, fading, blend);
            if (fading)
                ++transitionSample;
        }

        static void addReaderSample (ActiveReader& reader,
            float* const* output,
            int channels,
            int sample,
            const float* const* target,
            const float* const* source,
            bool fading,
            float blend)
        {
            const double position = static_cast<double> (reader.phase) / radiantsPerSample;
            const int first = static_cast<int> (position);
            const int second = (first + 1) % waveTableSize;
            const double fraction = position - static_cast<double> (first);
            jassert (first >= 0 && first < waveTableSize);
            for (int channel = 0; channel < channels; ++channel)
            {
                const float next = interpolated (target[channel], first, second, fraction);
                const float previous = fading ? interpolated (source[channel], first, second, fraction) : next;
                const float mixed = fading ? previous + blend * (next - previous) : next;
                output[channel][sample] += mixed * reader.gain;
            }
            reader.phase += reader.phaseIncrement;
            if (reader.phase >= juce::MathConstants<float>::twoPi)
                reader.phase -= juce::MathConstants<float>::twoPi;
        }

        static bool sameFloat (float left, float right)
        {
            return std::bit_cast<std::uint32_t> (left) == std::bit_cast<std::uint32_t> (right);
        }

        static float interpolated (const float* table, int first, int second, double fraction)
        {
            return static_cast<float> (table[first] * (1.0 - fraction) + table[second] * fraction);
        }

        std::array<ActiveReader, maxReaders> readers {};
        int activeReaders = defaultVoices;
        int hostedVoices = defaultVoices;
        float hostedDetune = minimumDetuneCents;
        float detuneOffset = 0.0f;
        float centreFrequency = 0.0f;
        float cutoffCentre = 0.0f;
        float sampleRate = 0.0f;
        int cutoffHarmonic = 0;
    };
}
