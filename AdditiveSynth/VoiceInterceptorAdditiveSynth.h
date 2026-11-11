/*
  ==============================================================================

    VoiceInterceptorAdditiveSynth.h
    Created: 15/4/2025
    Author:  Oriol Freixa (TeMuFra)

  ==============================================================================
*/

#pragma once
#include "../FFT.h"
#include "AdditiveSynthHarmonicCollector.h"
#include "AdditiveWavetableMath.h"
#include "NotePlay.h"
#include "TuneOffset.h"
#include "UnisonStack.h"
#include "tmf_intercept_synth/tmf_intercept_synth.h"
#include <algorithm>
#include <cmath>

namespace tmf
{
    /// <summary>
    /// Added additive synth module. Additive synth is a generator interceptor.
    /// It works by "collecting" harmonics from harmonic collectors, adding them
    /// together and printing them to the buffer.
    /// A harmonic collector si a class which prints a set of harmonics to the
    /// waveTable (preferebly, it takes in account the contents of the table, printed
    /// by other harmonic collectors)
    /// </summary>
    using namespace std;
    class VoiceInterceptorAdditiveSynth : public tmf::VoiceInterceptorGenerator, public VoiceInterceptorWithModTargets
    {
    public:
        VoiceInterceptorAdditiveSynth()
            : currentNoteNumber (-1),
              sampleRate (0.0f),
              pitchWheelValue (0),
              waveTableBuffer (2, waveTableSize),
              transitionSourceTable (2, waveTableSize),
              generatedWaveTable (2, waveTableSize),
              fourierTransform (waveTableOrder),
              needToRefreshWaveTable (true),
              needToOrderCollectors (true)
        {
            waveTableBuffer.clear();

            waveTableVolumeMultipliers = additiveWavetable::createHarmonicVolumeMultipliers();
        }

        /// Assigns a repeatable refresh phase before preparation. Example: manager voice one uses the half-period slot.
        void setTableRefreshVoiceIndex (size_t voiceIndex)
        {
            tableRefreshVoiceIndex = voiceIndex;
            playing.setVoiceIndex (voiceIndex);
        }

        void addHarmonicCollector (shared_ptr<AdditiveSynthHarmonicCollector> collector)
        {
            jassert (juce::approximatelyEqual (sampleRate, 0.0f)); // Collectors must be created before starting the synth
            harmonicCollectors.push_back (collector);
        }

        void startNote (int midiNoteNumber,
            float,
            int currentPitchWheelPosition) override
        {
            jassert (!juce::approximatelyEqual (sampleRate, 0.0f));
            currentNoteNumber = midiNoteNumber;
            hasPlaybackTable = false;
            tableRefreshCountdown = 0;
            transitionSample = transitionLength;
            playing.armNote (midiNoteNumber);

            pitchWheelMoved (currentPitchWheelPosition);

            needToRefreshWaveTable = true;

            for (auto& collector : harmonicCollectors)
            {
                collector->setCurrentNote (midiNoteNumber);
            }
        }

        void clearCurrentNote() override
        {
            currentNoteNumber = -1;
            hasPlaybackTable = false;
            tableRefreshCountdown = 0;
            transitionSample = transitionLength;
            for (auto& collector : harmonicCollectors)
            {
                collector->setCurrentNote (-1);
            }
        }

        void pitchWheelMoved (int newPitchWheelValue) override
        {
            pitchWheelValue = newPitchWheelValue;
            retuneCentre();
        }

        /// Sets the hosted octave and fine offset. Sounding voices retune immediately.
        /// Example: `voice.setHostedTune (-1, 15.0f)` drops one octave and adds 15 cents.
        void setHostedTune (int octave, float fineCents)
        {
            if (tuning.setHosted (octave, fineCents))
                retuneCentre();
        }

        /// Fine tune after modulation, in cents. Example: a full positive offset from zero returns 100.
        float effectiveTuneFine() const { return tuning.effectiveFine(); }

        /// Stores glide, drift, and bend range. Drift and bend retune sounding voices immediately.
        /// Example: `voice.setHostedPlay (1.0f, 4.0f, 12)` slides the next note with a ±12 semitone wheel.
        void setHostedPlay (float glideSeconds, float driftCents, int bendSemitones = play::defaultBendSemitones)
        {
            if (playing.setHosted (glideSeconds, driftCents, bendSemitones))
                retuneCentre();
        }

        float effectivePlayGlide() const { return playing.effectiveGlide(); }

        float effectivePlayDrift() const { return playing.effectiveDrift(); }

        /// Wheel range in semitones either side of the note. Example: the default is 2.
        int effectivePlayBend() const { return playing.bendSemitones(); }

        /// 0 at a new slide and 1 when the target note has been reached.
        float glideFraction() const { return playing.glideFraction(); }

        /// Centre at the playhead, after glide, bend, tune, and drift, before unison detune.
        float getFrequency() const noexcept { return unison.centreFrequencyHz(); }

        /// Sets the hosted unison count and detune. Readers already sounding keep their phase.
        /// Example: `voice.setHostedUnison (3, 10.0f)` places readers at -10, 0 and +10 cents.
        void setHostedUnison (int voices, float detuneCents)
        {
            if (unison.setHosted (voices, detuneCents))
                requestPitchTableRefresh();
        }

        int unisonReaderCount() const noexcept { return unison.readerCount(); }

        float unisonReaderCents (int index) const noexcept { return unison.readerCents (index); }

        float unisonReaderPhase (int index) const noexcept { return unison.readerPhase (index); }

        /// Detune after modulation, in cents. Example: a full positive offset from zero returns 50.
        float effectiveUnisonDetune() const { return unison.effectiveDetune(); }

        void prepareToPlay (double newSampleRate, int, int numOutputChannels) override
        {
            sampleRate = static_cast<float> (newSampleRate);
            playing.setSampleRate (sampleRate);
            if (unison.retune (unison.centreFrequencyHz(), sampleRate))
                requestPitchTableRefresh();
            retuneCentre();
            transitionLength = std::max (1, static_cast<int> (std::round (newSampleRate * 0.01)));
            transitionSample = transitionLength;
            hasPlaybackTable = false;
            tableRefreshCountdown = 0;
            needToRefreshWaveTable = true;
            for (auto& collector : harmonicCollectors)
            {
                collector->prepareToPlay (newSampleRate, numOutputChannels);
            }
        }

        void processBlock (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) override
        {
            while (numSamples > 0)
            {
                reserveSliceCutoff (numSamples);
                if (needToRefreshWaveTable && (tableRefreshCountdown == 0 || pitchRefreshPending || !hasPlaybackTable))
                    refreshWaveTable();

                // Keep phased clocks advancing while clean, so later automation cannot synchronize every voice.
                if (!needToRefreshWaveTable && tableRefreshCountdown == 0 && tableRefreshVoiceIndex != 0)
                    tableRefreshCountdown = transitionLength;

                const auto sliceSamples = tableRefreshCountdown > 0 ? std::min (numSamples, tableRefreshCountdown) : numSamples;
                renderTableSpan (buffer, startSample, sliceSamples);
                for (auto& collector : harmonicCollectors)
                    collector->advanceSamples (sliceSamples);

                tableRefreshCountdown = std::max (0, tableRefreshCountdown - sliceSamples);
                startSample += sliceSamples;
                numSamples -= sliceSamples;
            }
        }

        void markWavetableAsNeedsRefresh()
        {
            needToRefreshWaveTable = true;
        }

        void refreshWaveTable()
        {
            if (needToOrderCollectors)
                orderCollectors();

            const auto firstTable = !hasPlaybackTable;
            const auto previousCountdown = tableRefreshCountdown;
            auto keepRefreshing = collectHarmonics();
            generateWaveTable();
            installGeneratedWaveTable();
            pitchRefreshPending = false;
            needToRefreshWaveTable = keepRefreshing;
            // Coalesce control ticks while retaining the newest collector targets.
            // A full fade interval bounds FFT work independently of host subdivisions.
            // Urgent pitch rebuilds retain the periodic deadline instead of synchronizing all voices again.
            const auto retainDeadline = tableRefreshVoiceIndex != 0 && previousCountdown > 0;
            const auto initialDelay = initialTableRefreshDelay();
            // A smoothing first table must wait a full interval rather than rebuilding on the next host slice.
            tableRefreshCountdown = firstTable ? (initialDelay == 0 && keepRefreshing ? transitionLength : initialDelay)
                                               : (retainDeadline ? previousCountdown : transitionLength);
        }

        void markCollectorsAsNeedOrder()
        {
            needToOrderCollectors = true;
        }

        void orderCollectors()
        {
            std::sort (
                this->harmonicCollectors.begin(),
                this->harmonicCollectors.end(),
                [] (const shared_ptr<AdditiveSynthHarmonicCollector>& a, const shared_ptr<AdditiveSynthHarmonicCollector>& b) {
                    return a->getOrder() < b->getOrder();
                });

            needToOrderCollectors = false;
        }

        /// Binds a collector once before rendering. Example: matrix ticks call the cached harmonic setter directly.
        ModulationTargetBinding bindModulationTarget (const juce::String& id) override
        {
            if (const auto hostedPitch = bindHostedPitch (id))
                return *hostedPitch;

            for (const auto& collector : harmonicCollectors)
            {
                // Full collector prefixes avoid scanning unrelated harmonics during graph setup.
                if (!id.startsWith (juce::String (collector->getId()) + "_"))
                    continue;
                auto binding = collector->bindModulationTarget (id);
                if (!binding)
                    continue;
                return { [this, collector, binding = *binding] (float value) {
                            const auto previousPosition = binding.position();
                            const auto previousOrder = collector->getOrder();
                            // Retain raw offsets even when clamping hides their audible effect.
                            binding.update (value);
                            if (previousPosition && previousPosition == binding.position())
                                return;
                            if (previousOrder != collector->getOrder())
                                markCollectorsAsNeedOrder();
                            markWavetableAsNeedsRefresh();
                        },
                    binding->position };
            }
            return VoiceInterceptorWithModTargets::bindModulationTarget (id);
        }

        void updateModTargetValue (juce::String id, float value) override
        {
            if (id == juce::String (unisonStack::detuneParameterId))
            {
                applyDetuneModulation (value);
                return;
            }
            if (id == juce::String (tune::fineParameterId))
            {
                applyFineModulation (value);
                return;
            }
            if (updatePlayModulation (id, value))
                return;

            const auto cachedCollector = modParameterToCollector.find (id);
            if (cachedCollector != modParameterToCollector.end())
            {
                applyCollectorModulation (*cachedCollector->second, id, value);
                return;
            }

            for (const auto& collector : harmonicCollectors)
            {
                if (!applyCollectorModulation (*collector, id, value))
                    continue;
                modParameterToCollector[id] = collector;
                return;
            }
        }

        std::optional<float> getEffectiveModulationTargetPosition (
            const juce::String& id) const noexcept override
        {
            if (id == juce::String (unisonStack::detuneParameterId))
                return unisonStack::detuneRange().convertTo0to1 (unison.effectiveDetune());
            if (id == juce::String (tune::fineParameterId))
                return tune::fineRange().convertTo0to1 (tuning.effectiveFine());
            if (id == juce::String (play::glideParameterId))
                return play::glideRange().convertTo0to1 (playing.effectiveGlide());
            if (id == juce::String (play::driftParameterId))
                return play::driftRange().convertTo0to1 (playing.effectiveDrift());

            for (const auto& collector : harmonicCollectors)
                if (const auto position = collector->getEffectiveModulationTargetPosition (id))
                    return position;

            return std::nullopt;
        }

    private:
        void renderTableSpan (juce::AudioBuffer<float>& buffer, int startSample, int numSamples)
        {
            const auto channels = std::min (2, buffer.getNumChannels());
            float* output[2] { channels > 0 ? buffer.getWritePointer (0, startSample) : nullptr,
                channels > 1 ? buffer.getWritePointer (1, startSample) : nullptr };
            const float* target[2] { waveTableBuffer.getReadPointer (0), waveTableBuffer.getReadPointer (1) };
            const float* source[2] { transitionSourceTable.getReadPointer (0), transitionSourceTable.getReadPointer (1) };
            play::renderPlayedSpan (unison, playing, pitchWheelValue, tuning.tuneCents(), output, channels, numSamples, target, source, transitionSample, transitionLength);
        }

        void requestPitchTableRefresh()
        {
            pitchRefreshPending = true;
            markWavetableAsNeedsRefresh();
        }

        /// The packed cutoff is Nyquist / frequency. Rebuild when that integer changes
        /// so a sharper reader cannot keep partials that have crossed Nyquist.
        void retuneCentre()
        {
            if (!playing.hasPlayedNote())
                return;

            const auto playback = playing.centreHz (pitchWheelValue, tuning.tuneCents(), 0);
            const auto sharpest = playing.sharpestCentreHz (pitchWheelValue, tuning.tuneCents(), 0);
            if (unison.adoptSharpestCentre (sharpest))
                requestPitchTableRefresh();
            unison.setPlaybackCentre (playback);
        }

        void reserveSliceCutoff (int upcomingSamples)
        {
            if (!playing.hasPlayedNote())
                return;

            const auto sharpest = playing.sharpestCentreHz (pitchWheelValue, tuning.tuneCents(), upcomingSamples);
            if (unison.adoptSharpestCentre (sharpest))
                requestPitchTableRefresh();
        }

        bool updatePlayModulation (const juce::String& id, float value)
        {
            if (id == juce::String (play::glideParameterId))
            {
                playing.setGlideOffset (value);
                return true;
            }
            if (id == juce::String (play::driftParameterId))
            {
                if (playing.setDriftOffset (value))
                    retuneCentre();
                return true;
            }
            return false;
        }

        void applyDetuneModulation (float normalizedOffset)
        {
            if (unison.setDetuneOffset (normalizedOffset))
                requestPitchTableRefresh();
        }

        void applyFineModulation (float normalizedOffset)
        {
            if (tuning.setFineOffset (normalizedOffset))
                retuneCentre();
        }

        std::optional<ModulationTargetBinding> bindHostedPitch (const juce::String& id)
        {
            if (id == juce::String (unisonStack::detuneParameterId))
                return ModulationTargetBinding {
                    [this] (float value) { applyDetuneModulation (value); },
                    [this] { return getEffectiveModulationTargetPosition (juce::String (unisonStack::detuneParameterId)); }
                };
            if (id == juce::String (tune::fineParameterId))
                return ModulationTargetBinding {
                    [this] (float value) { applyFineModulation (value); },
                    [this] { return getEffectiveModulationTargetPosition (juce::String (tune::fineParameterId)); }
                };
            if (id == juce::String (play::glideParameterId))
                return ModulationTargetBinding {
                    [this] (float value) { playing.setGlideOffset (value); },
                    [this] { return getEffectiveModulationTargetPosition (juce::String (play::glideParameterId)); }
                };
            if (id == juce::String (play::driftParameterId))
                return ModulationTargetBinding {
                    [this] (float value) { updatePlayModulation (juce::String (play::driftParameterId), value); },
                    [this] { return getEffectiveModulationTargetPosition (juce::String (play::driftParameterId)); }
                };
            return std::nullopt;
        }

        int initialTableRefreshDelay() const
        {
            // Bit reversal spreads the first 2, 4, 8, ... voices evenly without requiring a fixed voice count.
            double fraction = 0.0, place = 0.5;
            for (auto index = tableRefreshVoiceIndex; index != 0; index >>= 1, place *= 0.5)
                fraction += static_cast<double> (index & 1u) * place;
            if (tableRefreshVoiceIndex == 0)
                return 0;
            return juce::jlimit (1, transitionLength, static_cast<int> (std::round (fraction * transitionLength)));
        }

        bool applyCollectorModulation (AdditiveSynthHarmonicCollector& collector,
            const juce::String& id,
            float value)
        {
            const auto previousPosition = collector.getEffectiveModulationTargetPosition (id);
            const auto previousOrder = collector.getOrder();
            // Retain the raw offset even when clamping or quantization hides its effect.
            if (!collector.updateModTargetValue (id, value))
                return false;
            const auto currentPosition = collector.getEffectiveModulationTargetPosition (id);
            if (previousPosition && currentPosition && previousPosition == currentPosition)
                return true;

            if (previousOrder != collector.getOrder())
                markCollectorsAsNeedOrder();
            markWavetableAsNeedsRefresh();
            return true;
        }
        bool collectHarmonics();
        void generateWaveTable();
        bool generatedTableMatchesTarget() const;
        void installGeneratedWaveTable();
        void captureTransitionSource();

        int currentNoteNumber;
        float sampleRate = 0;
        unisonStack::UnisonPlayback unison;
        tune::TuneState tuning;
        play::PlayState playing;

        int pitchWheelValue;

        juce::AudioBuffer<float> waveTableBuffer;
        juce::AudioBuffer<float> transitionSourceTable;
        juce::AudioBuffer<float> generatedWaveTable;
        size_t tableRefreshVoiceIndex = 0;
        int tableRefreshCountdown = 0;
        int transitionLength = 1;
        int transitionSample = 1;
        bool hasPlaybackTable = false;
        bool pitchRefreshPending = false;
        FourierTransform fourierTransform;
        bool needToRefreshWaveTable;

        bool needToOrderCollectors;

        vector<shared_ptr<AdditiveSynthHarmonicCollector>> harmonicCollectors;
        vector<float> waveTableVolumeMultipliers;
        map<juce::String, shared_ptr<AdditiveSynthHarmonicCollector>> modParameterToCollector;
    };
}
