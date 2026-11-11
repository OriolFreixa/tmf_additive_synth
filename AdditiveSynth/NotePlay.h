#pragma once

#include "TuneOffset.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <juce_data_structures/juce_data_structures.h>
#include <string>
#include <vector>

namespace tmf::play
{
    inline constexpr float minimumGlideSeconds = 0.0f;
    inline constexpr float maximumGlideSeconds = 2.0f;
    inline constexpr float defaultGlideSeconds = 0.0f;
    inline constexpr float minimumDriftCents = 0.0f;
    inline constexpr float maximumDriftCents = 10.0f;
    inline constexpr float defaultDriftCents = 0.0f;
    inline constexpr float driftRateHz = 0.25f;
    inline constexpr int minimumBendSemitones = 0;
    inline constexpr int maximumBendSemitones = 12;
    inline constexpr int defaultBendSemitones = 2;
    inline constexpr float centsPerSemitone = 100.0f;
    inline constexpr size_t parameterCount = 3;
    inline constexpr const char* glideParameterId = "PLAY_GLIDE";
    inline constexpr const char* driftParameterId = "PLAY_DRIFT";
    inline constexpr const char* bendParameterId = "PLAY_BEND";

    /// Host range for `PLAY_GLIDE`. Example: `glideRange().convertFrom0to1 (1.0f)` is 2 seconds.
    inline juce::NormalisableRange<float> glideRange()
    {
        return { minimumGlideSeconds, maximumGlideSeconds, 0.01f };
    }

    /// Host range for `PLAY_DRIFT`. Example: `driftRange().convertFrom0to1 (1.0f)` is 10 cents.
    inline juce::NormalisableRange<float> driftRange()
    {
        return { minimumDriftCents, maximumDriftCents, 0.01f };
    }

    inline float clampGlide (float seconds)
    {
        return juce::jlimit (minimumGlideSeconds, maximumGlideSeconds, seconds);
    }

    inline float clampDrift (float cents)
    {
        return juce::jlimit (minimumDriftCents, maximumDriftCents, cents);
    }

    inline int clampBend (int semitones)
    {
        return juce::jlimit (minimumBendSemitones, maximumBendSemitones, semitones);
    }

    inline int clampBend (float semitones)
    {
        return clampBend (juce::roundToInt (semitones));
    }

    /// Bit-reversed voice phase, matching the wavetable stagger. Example: voice 2 returns 0.25.
    inline float voicePhaseTurns (size_t voiceIndex)
    {
        double fraction = 0.0;
        double place = 0.5;
        for (auto index = voiceIndex; index != 0; index >>= 1, place *= 0.5)
            fraction += static_cast<double> (index & 1u) * place;
        return static_cast<float> (fraction);
    }

    /// Note frequency plus an extra cents offset. Example: `playedCentreHz (69, 0.0f)` is A4.
    inline float playedCentreHz (int midiNote, float extraCents)
    {
        const auto base = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (midiNote));
        return base * std::pow (2.0f, extraCents / tune::centsPerOctave);
    }

    /// Host ids appended after the tune parameters. Example: `parameterIds().back()` is `PLAY_BEND`.
    inline std::vector<std::string> parameterIds()
    {
        return { glideParameterId, driftParameterId, bendParameterId };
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

    /// Fills absent play settings so an older preset stays snapped, still, and bent by ±2.
    /// Example: `replaceState (apvts, withDefaults (savedState))`.
    inline juce::ValueTree withDefaults (const juce::ValueTree& state)
    {
        auto restored = state.createCopy();
        if (!restored.isValid())
            return restored;

        appendMissingDefault (restored, glideParameterId, defaultGlideSeconds);
        appendMissingDefault (restored, driftParameterId, defaultDriftCents);
        appendMissingDefault (restored, bendParameterId, static_cast<float> (defaultBendSemitones));
        return restored;
    }

    /// Per-voice note slide and drift. Glide is the note interval only; bend and tune stay outside it.
    class PlayState
    {
    public:
        /// Stores the hosted knobs. Drift and bend retune a sounding note; glide waits for the next one.
        /// Example: `setHosted (0.5f, 4.0f, 12)` glides for half a second with a ±12 semitone wheel.
        bool setHosted (float glideSeconds, float driftCents, int bendSemitones = defaultBendSemitones)
        {
            const auto glide = clampGlide (glideSeconds);
            const auto drift = clampDrift (driftCents);
            const auto bend = clampBend (bendSemitones);
            const auto pitchChanged = !sameFloat (drift, hostedDrift) || bend != hostedBend;
            hostedGlide = glide;
            hostedDrift = drift;
            hostedBend = bend;
            return pitchChanged;
        }

        bool setGlideOffset (float normalizedOffset)
        {
            if (sameFloat (normalizedOffset, glideOffset))
                return false;

            glideOffset = normalizedOffset;
            return true;
        }

        bool setDriftOffset (float normalizedOffset)
        {
            if (sameFloat (normalizedOffset, driftOffset))
                return false;

            driftOffset = normalizedOffset;
            return true;
        }

        void setVoiceIndex (size_t index) noexcept { voiceIndex = index; }

        void setSampleRate (float newSampleRate) noexcept { sampleRate = newSampleRate; }

        bool hasPlayedNote() const noexcept { return played; }

        float effectiveGlide() const noexcept
        {
            return NormalizedModulation::applyClampedToRange (hostedGlide, glideOffset, glideRange());
        }

        float effectiveDrift() const noexcept
        {
            return NormalizedModulation::applyClampedToRange (hostedDrift, driftOffset, driftRange());
        }

        /// Wheel range in semitones either side of the note. Example: the default is 2.
        int bendSemitones() const noexcept { return hostedBend; }

        /// Starts a slide from the pitch already reached. The first note snaps.
        /// Example: arming MIDI 72 after MIDI 60 with a 1 second glide leaves the fraction at 0.
        void armNote (int midiNote)
        {
            const auto target = static_cast<float> (midiNote) * centsPerSemitone;
            const auto origin = played ? glideCentsAt (0) : target;
            played = true;
            targetCents = target;
            if (!(effectiveGlide() > 0.0f) || !(sampleRate > 0.0f) || sameFloat (origin, target))
            {
                finishGlide (target);
                return;
            }

            originCents = origin;
            glideSample = 0;
            glideLength = std::max (1, juce::roundToInt (effectiveGlide() * sampleRate));
            gliding = true;
        }

        void advance (int samples) noexcept
        {
            renderedSamples += samples;
            if (!gliding)
                return;

            glideSample += samples;
            if (glideSample >= glideLength)
                gliding = false;
        }

        /// 0 at the start of a slide and 1 once the target is reached. Example: halfway through returns 0.5.
        float glideFraction() const noexcept
        {
            if (!gliding || glideLength <= 0)
                return 1.0f;
            return juce::jlimit (0.0f, 1.0f, static_cast<float> (glideSample) / static_cast<float> (glideLength));
        }

        /// Playhead centre. `sampleOffset` looks ahead inside the current render.
        /// Example: offset 0 after half the glide samples is the midpoint note.
        float centreHz (int pitchWheelValue, float tuneCents, int sampleOffset) const
        {
            const auto extra = glideCentsAt (sampleOffset) - targetCents + tune::bendCents (pitchWheelValue, hostedBend) + tuneCents + driftCents (sampleOffset);
            return playedCentreHz (targetNote(), extra);
        }

        /// Highest centre the upcoming samples can reach, including full drift depth.
        /// Example: a rising one-octave glide reserves the destination plus the drift depth.
        float sharpestCentreHz (int pitchWheelValue, float tuneCents, int upcomingSamples) const
        {
            const auto glide = std::max (glideCentsAt (0), glideCentsAt (std::max (0, upcomingSamples)));
            const auto extra = glide - targetCents + tune::bendCents (pitchWheelValue, hostedBend) + tuneCents + std::abs (effectiveDrift());
            return playedCentreHz (targetNote(), extra);
        }

    private:
        static bool sameFloat (float left, float right)
        {
            return std::bit_cast<std::uint32_t> (left) == std::bit_cast<std::uint32_t> (right);
        }

        void finishGlide (float cents)
        {
            gliding = false;
            originCents = cents;
            targetCents = cents;
            glideSample = 0;
            glideLength = 1;
        }

        int targetNote() const
        {
            return juce::roundToInt (targetCents / centsPerSemitone);
        }

        float glideCentsAt (int sampleOffset) const
        {
            if (!gliding || glideLength <= 0)
                return targetCents;

            const auto sample = glideSample + sampleOffset;
            const auto fraction = juce::jlimit (0.0f, 1.0f, static_cast<float> (sample) / static_cast<float> (glideLength));
            return originCents + (targetCents - originCents) * fraction;
        }

        float driftCents (int sampleOffset) const
        {
            const auto depth = effectiveDrift();
            if (sameFloat (depth, 0.0f) || !(sampleRate > 0.0f))
                return 0.0f;

            const auto elapsed = static_cast<float> (renderedSamples + sampleOffset) / sampleRate;
            const auto turns = driftRateHz * elapsed + voicePhaseTurns (voiceIndex);
            return depth * std::sin (juce::MathConstants<float>::twoPi * turns);
        }

        float hostedGlide = defaultGlideSeconds;
        float hostedDrift = defaultDriftCents;
        int hostedBend = defaultBendSemitones;
        float glideOffset = 0.0f;
        float driftOffset = 0.0f;
        float sampleRate = 0.0f;
        float originCents = 0.0f;
        float targetCents = 0.0f;
        size_t voiceIndex = 0;
        int glideSample = 0;
        int glideLength = 1;
        int renderedSamples = 0;
        bool played = false;
        bool gliding = false;
    };

    /// Renders each sample at its own glide and drift centre, then parks the playhead.
    /// Example: a 1 second glide rendered for half its samples leaves the centre halfway.
    template <typename Unison, typename Table>
    void renderPlayedSpan (Unison& unison,
        PlayState& state,
        int pitchWheelValue,
        float tuneCents,
        float* const* output,
        int channels,
        int numSamples,
        Table target,
        Table source,
        int& transitionSample,
        int transitionLength)
    {
        for (int index = 0; index < numSamples; ++index)
        {
            unison.setPlaybackCentre (state.centreHz (pitchWheelValue, tuneCents, index));
            float* frame[2] { channels > 0 ? output[0] + index : nullptr,
                channels > 1 ? output[1] + index : nullptr };
            unison.addSamples (frame, channels, 1, target, source, transitionSample, transitionLength);
        }

        state.advance (numSamples);
        unison.setPlaybackCentre (state.centreHz (pitchWheelValue, tuneCents, 0));
    }
}
