#include "tmf_additive_synth/tmf_additive_synth.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

namespace
{
    class HarmonicCutoffProbe : public tmf::AdditiveSynthHarmonicCollector
    {
    public:
        void collectHarmonics (juce::AudioBuffer<float>&, size_t dataSize) override
        {
            cutoffs.push_back (dataSize);
        }

        std::vector<size_t> cutoffs;
    };

    tmf::VoiceInterceptorAdditiveSynth preparedVoice (double sampleRate, int note)
    {
        tmf::VoiceInterceptorAdditiveSynth voice;
        voice.addHarmonicCollector (std::make_shared<tmf::HarmonicCollectorSine>());
        voice.prepareToPlay (sampleRate, 128, 2);
        voice.startNote (note, 1.0f, 8192);
        return voice;
    }

    int packedCutoff (float frequency, float sampleRate)
    {
        const auto nyquistFrequency = static_cast<int> (sampleRate / 2.0f);
        const auto harmonic = static_cast<int> (static_cast<float> (nyquistFrequency) / frequency);
        return std::min (waveTableSize, harmonic * 2 + 2);
    }

    float fullUpBendSemitones()
    {
        return ((16383.0f - 8192.0f) / 8192.0f) * static_cast<float> (tmf::tune::bendRangeSemitones);
    }
}

TEST_CASE ("Tune cents combine octave steps with clamped fine", "[tmf_additive_synth][tune]")
{
    CHECK (tmf::tune::clampOctave (3) == 2);
    CHECK (tmf::tune::clampOctave (-5) == -2);
    CHECK (tmf::tune::clampOctave (1.6f) == 2);
    CHECK (tmf::tune::clampFine (140.0f) == 100.0f);
    CHECK (tmf::tune::bendCents (8192) == Catch::Approx (0.0f));

    tmf::tune::TuneState tuning;
    CHECK (tuning.setHosted (1, 0.0f));
    CHECK (tuning.tuneCents() == Catch::Approx (1200.0f));
    CHECK_FALSE (tuning.setHosted (1, 0.0f));
    CHECK (tuning.setFineOffset (0.5f));
    CHECK (tuning.effectiveFine() == Catch::Approx (100.0f));
    CHECK (tuning.tuneCents() == Catch::Approx (1300.0f));
    tuning.setHosted (0, 100.0f);
    tuning.setFineOffset (1.0f);
    CHECK (tuning.effectiveFine() == Catch::Approx (100.0f));
    tuning.setHosted (0, 0.0f);
    tuning.setFineOffset (-1.0f);
    CHECK (tuning.effectiveFine() == Catch::Approx (-100.0f));
}

TEST_CASE ("The tuned centre keeps equal-tempered bend and stacks it on the offset", "[tmf_additive_synth][tune]")
{
    const auto base = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (69));
    CHECK (tmf::tune::tunedCentreHz (69, 8192, 0.0f) == Catch::Approx (base));
    CHECK (tmf::tune::tunedCentreHz (69, 8192, 1200.0f) == Catch::Approx (base * 2.0f));
    CHECK (tmf::tune::tunedCentreHz (69, 8192, 100.0f) == Catch::Approx (base * std::pow (2.0f, 1.0f / 12.0f)));
    const auto bent = base * std::pow (2.0f, fullUpBendSemitones() / 12.0f);
    CHECK (tmf::tune::tunedCentreHz (69, 16383, 0.0f) == Catch::Approx (bent));
    CHECK (tmf::tune::tunedCentreHz (69, 16383, 1200.0f) == Catch::Approx (bent * 2.0f));
}

TEST_CASE ("A tuned voice moves the unison centre and leaves the reader spread symmetric", "[tmf_additive_synth][tune]")
{
    constexpr int note = 60;
    const auto base = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (note));
    auto voice = preparedVoice (48000.0, note);
    voice.setHostedTune (1, 0.0f);
    voice.setHostedUnison (3, 10.0f);

    CHECK (voice.getFrequency() == Catch::Approx (base * 2.0f));
    CHECK (voice.unisonReaderCents (0) == Catch::Approx (-10.0f));
    CHECK (voice.unisonReaderCents (1) == Catch::Approx (0.0f));
    CHECK (voice.unisonReaderCents (2) == Catch::Approx (10.0f));

    voice.setHostedTune (0, 0.0f);
    voice.pitchWheelMoved (16383);
    CHECK (voice.getFrequency() == Catch::Approx (base * std::pow (2.0f, fullUpBendSemitones() / 12.0f)));
    voice.setHostedTune (1, 0.0f);
    CHECK (voice.getFrequency() == Catch::Approx (base * 2.0f * std::pow (2.0f, fullUpBendSemitones() / 12.0f)));
}

TEST_CASE ("Fine modulation clamps at one semitone and octave stays unbound", "[tmf_additive_synth][tune]")
{
    auto voice = preparedVoice (48000.0, 69);
    voice.updateModTargetValue (tmf::tune::fineParameterId, 1.0f);
    CHECK (voice.effectiveTuneFine() == Catch::Approx (100.0f));
    const auto position = voice.getEffectiveModulationTargetPosition (tmf::tune::fineParameterId);
    REQUIRE (position.has_value());
    CHECK (*position == Catch::Approx (1.0f));
    voice.updateModTargetValue (tmf::tune::fineParameterId, -1.0f);
    CHECK (voice.effectiveTuneFine() == Catch::Approx (-100.0f));
    CHECK_FALSE (voice.getEffectiveModulationTargetPosition (tmf::tune::octaveParameterId).has_value());
}

TEST_CASE ("An octave retunes the shared cutoff and a sub-cent fine leaves it", "[tmf_additive_synth][tune]")
{
    constexpr float sampleRate = 44100.0f;
    auto probe = std::make_shared<HarmonicCutoffProbe>();
    probe->setParams ({ 1.0f, 0.0f, 1 });
    tmf::VoiceInterceptorAdditiveSynth voice;
    voice.addHarmonicCollector (probe);
    voice.prepareToPlay (sampleRate, 128, 2);
    voice.startNote (60, 1.0f, 8192);
    juce::AudioBuffer<float> buffer { 2, 32 };
    voice.processBlock (buffer, 0, buffer.getNumSamples());
    REQUIRE (probe->cutoffs.size() == 1);

    voice.setHostedTune (0, 0.01f);
    voice.processBlock (buffer, 0, buffer.getNumSamples());
    CHECK (probe->cutoffs.size() == 1);

    voice.setHostedTune (1, 0.0f);
    voice.processBlock (buffer, 0, buffer.getNumSamples());
    REQUIRE (probe->cutoffs.size() == 2);
    const auto doubled = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (60)) * 2.0f;
    CHECK (probe->cutoffs.back() == static_cast<size_t> (packedCutoff (doubled, sampleRate)));
}

TEST_CASE ("Tune parameters reach the voice from the additive manager snapshot", "[tmf_additive_synth][tune]")
{
    auto collector = std::make_shared<tmf::HarmonicCollectorManager<tmf::HarmonicCollectorSine>>();
    tmf::VoiceInterceptorAdditiveSynthManager manager { { collector } };
    const auto descriptions = manager.getParameterDescriptions();
    const auto playCount = tmf::play::parameterCount;
    REQUIRE (descriptions.size() >= playCount + tmf::tune::parameterCount);
    const auto octaveIndex = descriptions.size() - playCount - 2;
    CHECK (descriptions[octaveIndex].id == tmf::tune::octaveParameterId);
    CHECK_FALSE (descriptions[octaveIndex].canBeModulationTarget);
    CHECK (descriptions[octaveIndex + 1].id == tmf::tune::fineParameterId);
    CHECK (descriptions[octaveIndex + 1].canBeModulationTarget);

    auto voice = std::dynamic_pointer_cast<tmf::VoiceInterceptorAdditiveSynth> (manager.getOrCreateVoiceInterceptor (0));
    REQUIRE (voice != nullptr);
    voice->prepareToPlay (48000.0, 128, 2);
    voice->startNote (69, 1.0f, 8192);
    std::vector<float> values;
    values.reserve (descriptions.size());
    for (const auto& description : descriptions)
        values.push_back (description.defaultValue);
    values[octaveIndex] = -1.0f;
    values[octaveIndex + 1] = 25.0f;
    manager.applyParameterSnapshot (values);

    const auto base = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (69));
    CHECK (voice->getFrequency() == Catch::Approx (base * std::pow (2.0f, (-1200.0f + 25.0f) / 1200.0f)));
    CHECK (voice->effectiveTuneFine() == Catch::Approx (25.0f));
}

TEST_CASE ("Missing tune settings restore concert pitch without editing the source state", "[tmf_additive_synth][tune]")
{
    juce::ValueTree state { "COLOURS_PRESET" };
    const auto source = state.toXmlString();
    const auto restored = tmf::tune::withDefaults (state);
    CHECK (state.toXmlString() == source);
    const auto octave = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::tune::octaveParameterId)).getProperty ("value"));
    const auto fine = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::tune::fineParameterId)).getProperty ("value"));
    CHECK (octave == Catch::Approx (static_cast<float> (tmf::tune::defaultOctave)));
    CHECK (fine == Catch::Approx (tmf::tune::defaultFineCents));
    CHECK_FALSE (tmf::tune::withDefaults ({}).isValid());
}
