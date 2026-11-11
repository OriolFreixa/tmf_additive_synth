/*
  ==============================================================================

    VoiceInterceptorAdditiveSynthManager.h
    Created: 21/4/2025
    Author:  Oriol Freixa (TeMuFra)

  ==============================================================================
*/

#pragma once
#include "AdditiveSynthHarmonicCollectorManager.h"
#include "NotePlay.h"
#include "TuneOffset.h"
#include "UnisonStack.h"
#include "VoiceInterceptorAdditiveSynth.h"
#include "tmf_intercept_synth/tmf_intercept_synth.h"
#include <algorithm>
#include <map>

namespace tmf
{
    using namespace std;
    class VoiceInterceptorAdditiveSynthManager : public VoiceInterceptorManager<VoiceInterceptorAdditiveSynth>,
                                                 public VoiceInterceptorManagerWithParameters,
                                                 public VoiceInterceptorWithModTargetsManager
    {
    public:
        VoiceInterceptorAdditiveSynthManager (vector<shared_ptr<HarmonicCollectorManagerInterface>> collectors)
        {
            for (auto collector : collectors)
                addCollector (collector);
            appendStackParameters();
            appendTuneParameters();
            appendPlayParameters();
        }

        virtual shared_ptr<VoiceInterceptor> getOrCreateVoiceInterceptor (int index) override
        {
            jassert (index >= 0);
            if (index < 0)
                return {};

            const auto voiceIndex = static_cast<size_t> (index);
            if (voiceIndex >= voiceInterceptors.size())
            {
                voiceInterceptors.resize (voiceIndex + 1);
            }
            if (!voiceInterceptors[voiceIndex])
            {
                voiceInterceptors[voiceIndex] = make_shared<VoiceInterceptorAdditiveSynth>();
                voiceInterceptors[voiceIndex]->setTableRefreshVoiceIndex (voiceIndex);
                addCollectorsToInterceptor (voiceInterceptors[voiceIndex], voiceIndex);
                voiceInterceptors[voiceIndex]->setHostedUnison (hostedVoices, hostedDetune);
                voiceInterceptors[voiceIndex]->setHostedTune (hostedOctave, hostedFine);
                voiceInterceptors[voiceIndex]->setHostedPlay (hostedGlide, hostedDrift, hostedBend);
            }
            return dynamic_pointer_cast<VoiceInterceptor> (voiceInterceptors[voiceIndex]);
        }

        vector<SynthParameterDescription> getParameterDescriptions() override
        {
            return parameterDescriptions;
        }

        void applyParameterSnapshot (std::span<const float> values) override
        {
            jassert (values.size() == parameterDescriptions.size());
            constexpr auto tailCount = unisonStack::parameterCount + tune::parameterCount + play::parameterCount;
            jassert (values.size() >= tailCount);
            const auto collectorCount = values.size() - tailCount;
            const auto collectorValues = values.first (collectorCount);
            if (!sameSnapshot (appliedCollectorValues, collectorValues))
            {
                applyCollectorSnapshot (collectorValues);
                appliedCollectorValues.assign (collectorValues.begin(), collectorValues.end());
                markVoicesForCollectorChange();
            }
            applyHostedStack (values[collectorCount], values[collectorCount + 1]);
            applyHostedTune (values[collectorCount + unisonStack::parameterCount],
                values[collectorCount + unisonStack::parameterCount + 1]);
            const auto playIndex = collectorCount + unisonStack::parameterCount + tune::parameterCount;
            applyHostedPlay (values[playIndex], values[playIndex + 1], values[playIndex + 2]);
        }

    private:
        void addCollector (shared_ptr<HarmonicCollectorManagerInterface> collector)
        {
            auto descriptions = collector->getParameterDescriptions();
            for (auto& description : descriptions)
                registerCollectorParameter (description, collector);

            harmonicCollectorManagers.push_back (collector);
            collectorParameterCounts.push_back (descriptions.size());
        }

        void registerCollectorParameter (SynthParameterDescription description,
            const shared_ptr<HarmonicCollectorManagerInterface>& collector)
        {
            auto inserted = parameterOwners.emplace (description.id, collector);
            jassert (inserted.second);
            if (!inserted.second)
                return;

            description.groupPath.insert (description.groupPath.begin(),
                SynthParameterGroupDescription { "ADDITIVESYNTH", "Additive Synth", "_" });
            parameterDescriptions.push_back (std::move (description));
        }

        void appendStackParameters()
        {
            SynthParameterGroupPath groupPath { { "STACK", "Stack", "_" } };
            parameterDescriptions.push_back (makeIntSynthParameter (groupPath,
                unisonStack::voicesParameterId,
                "Voices",
                1,
                unisonStack::maxReaders,
                unisonStack::defaultVoices,
                false));
            parameterDescriptions.push_back (makeFloatSynthParameter (std::move (groupPath),
                unisonStack::detuneParameterId,
                "Detune",
                unisonStack::detuneRange(),
                unisonStack::minimumDetuneCents,
                true));
        }

        void appendTuneParameters()
        {
            SynthParameterGroupPath groupPath { { "TUNE", "Tune", "_" } };
            parameterDescriptions.push_back (makeIntSynthParameter (groupPath,
                tune::octaveParameterId,
                "Octave",
                tune::minimumOctave,
                tune::maximumOctave,
                tune::defaultOctave,
                false));
            parameterDescriptions.push_back (makeFloatSynthParameter (std::move (groupPath),
                tune::fineParameterId,
                "Fine",
                tune::fineRange(),
                tune::defaultFineCents,
                true));
        }

        void appendPlayParameters()
        {
            SynthParameterGroupPath groupPath { { "PLAY", "Play", "_" } };
            parameterDescriptions.push_back (makeFloatSynthParameter (groupPath,
                play::glideParameterId,
                "Glide",
                play::glideRange(),
                play::defaultGlideSeconds,
                true));
            parameterDescriptions.push_back (makeFloatSynthParameter (groupPath,
                play::driftParameterId,
                "Drift",
                play::driftRange(),
                play::defaultDriftCents,
                true));
            parameterDescriptions.push_back (makeIntSynthParameter (std::move (groupPath),
                play::bendParameterId,
                "Bend range",
                play::minimumBendSemitones,
                play::maximumBendSemitones,
                play::defaultBendSemitones,
                false));
        }

        static bool sameSnapshot (const vector<float>& previous, std::span<const float> next)
        {
            return previous.size() == next.size()
                   && std::equal (previous.begin(), previous.end(), next.begin());
        }

        void applyCollectorSnapshot (std::span<const float> values)
        {
            size_t offset = 0;
            for (size_t index = 0; index < harmonicCollectorManagers.size(); ++index)
            {
                const auto count = collectorParameterCounts[index];
                harmonicCollectorManagers[index]->applyParameterSnapshot (values.subspan (offset, count));
                offset += count;
            }
        }

        void markVoicesForCollectorChange()
        {
            for (const auto& interceptor : voiceInterceptors)
            {
                if (interceptor == nullptr)
                    continue;
                interceptor->markWavetableAsNeedsRefresh();
                interceptor->markCollectorsAsNeedOrder();
            }
        }

        void applyHostedStack (float voicesValue, float detuneValue)
        {
            const auto voices = unisonStack::clampVoiceCount (voicesValue);
            const auto detune = unisonStack::clampDetune (detuneValue);
            if (voices == hostedVoices && std::bit_cast<std::uint32_t> (detune) == std::bit_cast<std::uint32_t> (hostedDetune))
                return;

            hostedVoices = voices;
            hostedDetune = detune;
            for (const auto& interceptor : voiceInterceptors)
                if (interceptor != nullptr)
                    interceptor->setHostedUnison (hostedVoices, hostedDetune);
        }

        void applyHostedTune (float octaveValue, float fineValue)
        {
            const auto octave = tune::clampOctave (octaveValue);
            const auto fine = tune::clampFine (fineValue);
            if (octave == hostedOctave && std::bit_cast<std::uint32_t> (fine) == std::bit_cast<std::uint32_t> (hostedFine))
                return;

            hostedOctave = octave;
            hostedFine = fine;
            for (const auto& interceptor : voiceInterceptors)
                if (interceptor != nullptr)
                    interceptor->setHostedTune (hostedOctave, hostedFine);
        }

        void applyHostedPlay (float glideValue, float driftValue, float bendValue)
        {
            const auto glide = play::clampGlide (glideValue);
            const auto drift = play::clampDrift (driftValue);
            const auto bend = play::clampBend (bendValue);
            if (std::bit_cast<std::uint32_t> (glide) == std::bit_cast<std::uint32_t> (hostedGlide)
                && std::bit_cast<std::uint32_t> (drift) == std::bit_cast<std::uint32_t> (hostedDrift)
                && bend == hostedBend)
                return;

            hostedGlide = glide;
            hostedDrift = drift;
            hostedBend = bend;
            for (const auto& interceptor : voiceInterceptors)
                if (interceptor != nullptr)
                    interceptor->setHostedPlay (hostedGlide, hostedDrift, hostedBend);
        }

        void addCollectorsToInterceptor (shared_ptr<VoiceInterceptorAdditiveSynth> interceptor, size_t index)
        {
            for (auto collectorManager : harmonicCollectorManagers)
            {
                auto hc = collectorManager->getOrCreateHarmonicCollector (index);
                interceptor->addHarmonicCollector (hc);
            }
        }

        vector<shared_ptr<HarmonicCollectorManagerInterface>> harmonicCollectorManagers;
        vector<SynthParameterDescription> parameterDescriptions;
        map<string, shared_ptr<HarmonicCollectorManagerInterface>> parameterOwners;
        vector<size_t> collectorParameterCounts;
        vector<float> appliedCollectorValues;
        int hostedVoices = unisonStack::defaultVoices;
        float hostedDetune = unisonStack::minimumDetuneCents;
        int hostedOctave = tune::defaultOctave;
        float hostedFine = tune::defaultFineCents;
        float hostedGlide = play::defaultGlideSeconds;
        float hostedDrift = play::defaultDriftCents;
        int hostedBend = play::defaultBendSemitones;
    };
}
