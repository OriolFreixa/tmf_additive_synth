#pragma once

#include "tmf_intercept_synth/modulation/NormalizedModulation.h"
#include <bit>
#include <cmath>
#include <cstdint>
#include <juce_data_structures/juce_data_structures.h>
#include <string>
#include <vector>

namespace tmf::tune
{
    inline constexpr int minimumOctave = -2;
    inline constexpr int maximumOctave = 2;
    inline constexpr int defaultOctave = 0;
    inline constexpr float minimumFineCents = -100.0f;
    inline constexpr float maximumFineCents = 100.0f;
    inline constexpr float defaultFineCents = 0.0f;
    inline constexpr float centsPerOctave = 1200.0f;
    inline constexpr int bendRangeSemitones = 2;
    inline constexpr size_t parameterCount = 2;
    inline constexpr const char* octaveParameterId = "TUNE_OCTAVE";
    inline constexpr const char* fineParameterId = "TUNE_FINE";

    /// Host range for `TUNE_FINE`. Example: `fineRange().convertFrom0to1 (1.0f)` is +100 cents.
    inline juce::NormalisableRange<float> fineRange()
    {
        return { minimumFineCents, maximumFineCents, 0.01f };
    }

    inline int clampOctave (int octave)
    {
        return juce::jlimit (minimumOctave, maximumOctave, octave);
    }

    inline int clampOctave (float octave)
    {
        return clampOctave (juce::roundToInt (octave));
    }

    inline float clampFine (float cents)
    {
        return juce::jlimit (minimumFineCents, maximumFineCents, cents);
    }

    /// Pitch-wheel contribution in cents for a chosen range. Example: `bendCents (8192, 12)` is 0.
    inline float bendCents (int pitchWheelValue, int rangeSemitones)
    {
        const auto normalized = (static_cast<float> (pitchWheelValue) - 8192.0f) / 8192.0f;
        return normalized * static_cast<float> (rangeSemitones) * 100.0f;
    }

    /// Pitch-wheel contribution at the legacy ±2 semitone range. Example: a centred wheel returns 0.
    inline float bendCents (int pitchWheelValue)
    {
        return bendCents (pitchWheelValue, bendRangeSemitones);
    }

    /// Note frequency after bend and tune. Equal temperament keeps the ±2 semitone
    /// wheel symmetric in cents; linear Hz steps would stretch the two directions apart.
    /// Example: `tunedCentreHz (69, 8192, 1200.0f)` is one octave above A4.
    inline float tunedCentreHz (int midiNoteNumber, int pitchWheelValue, float tuneCents)
    {
        const auto baseFrequency = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (midiNoteNumber));
        const auto cents = bendCents (pitchWheelValue) + tuneCents;
        return baseFrequency * std::pow (2.0f, cents / centsPerOctave);
    }

    /// Host ids appended after the stack parameters. Example: `parameterIds().back()` is `TUNE_FINE`.
    inline std::vector<std::string> parameterIds()
    {
        return { octaveParameterId, fineParameterId };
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

    /// Fills absent tune settings so an older preset stays at concert pitch.
    /// Example: `replaceState (apvts, withDefaults (savedState))`.
    inline juce::ValueTree withDefaults (const juce::ValueTree& state)
    {
        auto restored = state.createCopy();
        if (!restored.isValid())
            return restored;

        appendMissingDefault (restored, octaveParameterId, static_cast<float> (defaultOctave));
        appendMissingDefault (restored, fineParameterId, defaultFineCents);
        return restored;
    }

    /// Hosted octave and fine, plus the fine modulation offset.
    class TuneState
    {
    public:
        bool setHosted (int octave, float fineCents)
        {
            const auto clampedOctave = clampOctave (octave);
            const auto clampedFine = clampFine (fineCents);
            if (clampedOctave == hostedOctave && sameFloat (clampedFine, hostedFine))
                return false;

            hostedOctave = clampedOctave;
            hostedFine = clampedFine;
            return true;
        }

        bool setFineOffset (float normalizedOffset)
        {
            if (sameFloat (normalizedOffset, fineOffset))
                return false;

            fineOffset = normalizedOffset;
            return true;
        }

        int octave() const noexcept { return hostedOctave; }

        float effectiveFine() const noexcept
        {
            return NormalizedModulation::applyClampedToRange (hostedFine, fineOffset, fineRange());
        }

        /// Octave steps plus the modulated fine value. Example: octave 1 and fine 0 is 1200.
        float tuneCents() const noexcept
        {
            return static_cast<float> (hostedOctave) * centsPerOctave + effectiveFine();
        }

    private:
        static bool sameFloat (float left, float right)
        {
            return std::bit_cast<std::uint32_t> (left) == std::bit_cast<std::uint32_t> (right);
        }

        int hostedOctave = defaultOctave;
        float hostedFine = defaultFineCents;
        float fineOffset = 0.0f;
    };
}
