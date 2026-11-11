#include "tmf_additive_synth/tmf_additive_synth.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <set>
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

    void render (tmf::VoiceInterceptorAdditiveSynth& voice, int numSamples)
    {
        juce::AudioBuffer<float> buffer { 2, numSamples };
        buffer.clear();
        voice.processBlock (buffer, 0, numSamples);
    }

    int packedCutoff (float frequency, float sampleRate)
    {
        const auto nyquistFrequency = static_cast<int> (sampleRate / 2.0f);
        const auto harmonic = static_cast<int> (static_cast<float> (nyquistFrequency) / frequency);
        return std::min (waveTableSize, harmonic * 2 + 2);
    }

    float bendRatio (int pitchWheelValue)
    {
        return std::pow (2.0f, tmf::tune::bendCents (pitchWheelValue) / tmf::tune::centsPerOctave);
    }
}

TEST_CASE ("Drift phases spread the eight voices around the circle", "[tmf_additive_synth][play]")
{
    std::set<float> phases;
    for (size_t index = 0; index < 8; ++index)
    {
        const auto turns = tmf::play::voicePhaseTurns (index);
        CHECK (turns >= 0.0f);
        CHECK (turns < 1.0f);
        phases.insert (turns);
    }
    CHECK (phases.size() == 8);
    CHECK (tmf::play::voicePhaseTurns (2) == Catch::Approx (0.25f));
}

TEST_CASE ("Hosted glide and drift clamp, and drift modulation stops at 10 cents", "[tmf_additive_synth][play]")
{
    tmf::play::PlayState state;
    CHECK (state.setHosted (4.0f, 40.0f));
    CHECK (state.effectiveGlide() == Catch::Approx (2.0f));
    CHECK (state.effectiveDrift() == Catch::Approx (10.0f));
    CHECK_FALSE (state.setHosted (2.0f, 10.0f));
    state.setHosted (0.0f, 0.0f);
    CHECK (state.setDriftOffset (1.0f));
    CHECK (state.effectiveDrift() == Catch::Approx (10.0f));
    state.setDriftOffset (-1.0f);
    CHECK (state.effectiveDrift() == Catch::Approx (0.0f));
    CHECK (state.setGlideOffset (1.0f));
    CHECK (state.effectiveGlide() == Catch::Approx (2.0f));
    CHECK (tmf::play::clampBend (24) == 12);
    CHECK (tmf::play::clampBend (-3.2f) == 0);
    CHECK (state.setHosted (0.0f, 0.0f, 12));
    CHECK (state.bendSemitones() == 12);
    CHECK_FALSE (state.setHosted (0.0f, 0.0f, 12));
}

TEST_CASE ("The first note snaps and a later note glides through the midpoint", "[tmf_additive_synth][play]")
{
    constexpr float sampleRate = 48000.0f;
    auto voice = preparedVoice (sampleRate, 60);
    voice.setHostedPlay (1.0f, 0.0f);
    CHECK (voice.glideFraction() == Catch::Approx (1.0f));
    CHECK (voice.getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (60)));

    voice.startNote (72, 1.0f, 8192);
    CHECK (voice.glideFraction() == Catch::Approx (0.0f));
    CHECK (voice.getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (60)));

    const auto glideSamples = static_cast<int> (sampleRate);
    render (voice, glideSamples / 2);
    CHECK (voice.glideFraction() == Catch::Approx (0.5f));
    CHECK (voice.getFrequency() == Catch::Approx (tmf::play::playedCentreHz (72, -600.0f)));

    render (voice, glideSamples / 2);
    CHECK (voice.glideFraction() == Catch::Approx (1.0f));
    CHECK (voice.getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (72)));
}

TEST_CASE ("Bend and fine shift a glide without changing its fraction", "[tmf_additive_synth][play]")
{
    constexpr float sampleRate = 48000.0f;
    auto voice = preparedVoice (sampleRate, 60);
    voice.setHostedPlay (1.0f, 0.0f);
    voice.startNote (72, 1.0f, 8192);
    render (voice, static_cast<int> (sampleRate) / 2);
    const auto fraction = voice.glideFraction();
    const auto beforeBend = voice.getFrequency();

    voice.pitchWheelMoved (16383);
    CHECK (voice.glideFraction() == Catch::Approx (fraction));
    CHECK (voice.getFrequency() == Catch::Approx (beforeBend * bendRatio (16383)));

    const auto beforeFine = voice.getFrequency();
    voice.setHostedTune (0, 100.0f);
    CHECK (voice.glideFraction() == Catch::Approx (fraction));
    CHECK (voice.getFrequency() == Catch::Approx (beforeFine * std::pow (2.0f, 100.0f / 1200.0f)));
}

TEST_CASE ("Bend range scales the wheel and leaves a glide's fraction", "[tmf_additive_synth][play]")
{
    constexpr float sampleRate = 48000.0f;
    auto voice = preparedVoice (sampleRate, 60);
    voice.setHostedPlay (1.0f, 0.0f, 12);
    voice.startNote (72, 1.0f, 8192);
    render (voice, static_cast<int> (sampleRate) / 2);
    const auto fraction = voice.glideFraction();
    const auto before = voice.getFrequency();

    voice.pitchWheelMoved (16383);
    const auto ratio = std::pow (2.0f, tmf::tune::bendCents (16383, 12) / tmf::tune::centsPerOctave);
    CHECK (voice.glideFraction() == Catch::Approx (fraction));
    CHECK (voice.getFrequency() == Catch::Approx (before * ratio));
    CHECK (voice.effectivePlayBend() == 12);

    voice.setHostedPlay (1.0f, 0.0f, 0);
    CHECK (voice.glideFraction() == Catch::Approx (fraction));
    CHECK (voice.getFrequency() == Catch::Approx (before));
    CHECK (voice.effectivePlayBend() == 0);
}

TEST_CASE ("A centred wheel ignores bend range and a raised wheel rebuilds the cutoff", "[tmf_additive_synth][play]")
{
    constexpr float sampleRate = 44100.0f;
    auto probe = std::make_shared<HarmonicCutoffProbe>();
    probe->setParams ({ 1.0f, 0.0f, 1 });
    tmf::VoiceInterceptorAdditiveSynth voice;
    voice.addHarmonicCollector (probe);
    voice.prepareToPlay (sampleRate, 128, 2);
    voice.startNote (60, 1.0f, 8192);
    render (voice, 32);
    REQUIRE (probe->cutoffs.size() == 1);

    voice.setHostedPlay (0.0f, 0.0f, 12);
    render (voice, 32);
    CHECK (probe->cutoffs.size() == 1);

    voice.pitchWheelMoved (16383);
    render (voice, 32);
    REQUIRE (probe->cutoffs.size() == 2);
    const auto bent = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (60))
                      * std::pow (2.0f, tmf::tune::bendCents (16383, 12) / tmf::tune::centsPerOctave);
    CHECK (probe->cutoffs.back() == static_cast<size_t> (packedCutoff (bent, sampleRate)));
}

TEST_CASE ("Zero glide snaps the next note", "[tmf_additive_synth][play]")
{
    auto voice = preparedVoice (48000.0, 60);
    voice.setHostedPlay (0.0f, 0.0f);
    voice.startNote (72, 1.0f, 8192);
    CHECK (voice.getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (72)));
    CHECK (voice.glideFraction() == Catch::Approx (1.0f));
}

TEST_CASE ("Drift follows the voice phase and stays inside its depth", "[tmf_additive_synth][play]")
{
    constexpr int note = 69;
    const auto tuned = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (note));
    tmf::VoiceInterceptorAdditiveSynth voice;
    voice.setTableRefreshVoiceIndex (2);
    voice.addHarmonicCollector (std::make_shared<tmf::HarmonicCollectorSine>());
    voice.prepareToPlay (48000.0, 128, 2);
    voice.setHostedPlay (0.0f, 10.0f);
    voice.startNote (note, 1.0f, 8192);

    CHECK (voice.effectivePlayDrift() == Catch::Approx (10.0f));
    CHECK (voice.getFrequency() == Catch::Approx (tuned * std::pow (2.0f, 10.0f / 1200.0f)));
}

TEST_CASE ("Unison readers stay symmetric around the gliding centre", "[tmf_additive_synth][play]")
{
    auto voice = preparedVoice (48000.0, 60);
    voice.setHostedPlay (1.0f, 0.0f);
    voice.setHostedUnison (3, 10.0f);
    voice.startNote (72, 1.0f, 8192);

    CHECK (voice.unisonReaderCents (0) == Catch::Approx (-10.0f));
    CHECK (voice.unisonReaderCents (1) == Catch::Approx (0.0f));
    CHECK (voice.unisonReaderCents (2) == Catch::Approx (10.0f));
    CHECK (voice.getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (60)));
}

TEST_CASE ("A rising glide rebuilds the cutoff and a sub-cent drift leaves it", "[tmf_additive_synth][play]")
{
    constexpr float sampleRate = 44100.0f;
    auto probe = std::make_shared<HarmonicCutoffProbe>();
    probe->setParams ({ 1.0f, 0.0f, 1 });
    tmf::VoiceInterceptorAdditiveSynth voice;
    voice.addHarmonicCollector (probe);
    voice.prepareToPlay (sampleRate, 128, 2);
    voice.startNote (60, 1.0f, 8192);
    render (voice, 32);
    REQUIRE (probe->cutoffs.size() == 1);
    const auto low = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (60));
    CHECK (probe->cutoffs.back() == static_cast<size_t> (packedCutoff (low, sampleRate)));

    voice.setHostedPlay (0.0f, 0.01f);
    render (voice, 32);
    CHECK (probe->cutoffs.size() == 1);

    voice.setHostedPlay (0.05f, 0.0f);
    voice.startNote (84, 1.0f, 8192);
    render (voice, static_cast<int> (sampleRate * 0.05f) + 128);
    const auto high = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (84));
    REQUIRE (packedCutoff (high, sampleRate) != packedCutoff (low, sampleRate));
    CHECK (probe->cutoffs.back() == static_cast<size_t> (packedCutoff (high, sampleRate)));
}

TEST_CASE ("Play modulation clamps and reports its normalized position", "[tmf_additive_synth][play]")
{
    auto voice = preparedVoice (48000.0, 69);
    voice.updateModTargetValue (tmf::play::driftParameterId, 1.0f);
    CHECK (voice.effectivePlayDrift() == Catch::Approx (10.0f));
    const auto driftPosition = voice.getEffectiveModulationTargetPosition (tmf::play::driftParameterId);
    REQUIRE (driftPosition.has_value());
    CHECK (*driftPosition == Catch::Approx (1.0f));

    voice.updateModTargetValue (tmf::play::glideParameterId, 1.0f);
    CHECK (voice.effectivePlayGlide() == Catch::Approx (2.0f));
    const auto glidePosition = voice.getEffectiveModulationTargetPosition (tmf::play::glideParameterId);
    REQUIRE (glidePosition.has_value());
    CHECK (*glidePosition == Catch::Approx (1.0f));
}

TEST_CASE ("Play parameters reach the voice from the additive manager snapshot", "[tmf_additive_synth][play]")
{
    auto collector = std::make_shared<tmf::HarmonicCollectorManager<tmf::HarmonicCollectorSine>>();
    tmf::VoiceInterceptorAdditiveSynthManager manager { { collector } };
    const auto descriptions = manager.getParameterDescriptions();
    REQUIRE (descriptions.size() >= tmf::play::parameterCount);
    const auto bendIndex = descriptions.size() - 1;
    const auto driftIndex = bendIndex - 1;
    const auto glideIndex = bendIndex - 2;
    CHECK (descriptions[glideIndex].id == tmf::play::glideParameterId);
    CHECK (descriptions[glideIndex].canBeModulationTarget);
    CHECK (descriptions[driftIndex].id == tmf::play::driftParameterId);
    CHECK (descriptions[driftIndex].canBeModulationTarget);
    CHECK (descriptions[bendIndex].id == tmf::play::bendParameterId);
    CHECK_FALSE (descriptions[bendIndex].canBeModulationTarget);

    auto voice = std::dynamic_pointer_cast<tmf::VoiceInterceptorAdditiveSynth> (manager.getOrCreateVoiceInterceptor (0));
    REQUIRE (voice != nullptr);
    voice->prepareToPlay (48000.0, 128, 2);
    voice->startNote (60, 1.0f, 8192);
    std::vector<float> values;
    values.reserve (descriptions.size());
    for (const auto& description : descriptions)
        values.push_back (description.defaultValue);
    values[values.size() - 3] = 1.0f;
    manager.applyParameterSnapshot (values);
    voice->startNote (72, 1.0f, 8192);

    CHECK (voice->effectivePlayGlide() == Catch::Approx (1.0f));
    CHECK (voice->effectivePlayDrift() == Catch::Approx (0.0f));
    CHECK (voice->effectivePlayBend() == tmf::play::defaultBendSemitones);
    CHECK (voice->glideFraction() == Catch::Approx (0.0f));
    CHECK (voice->getFrequency() == Catch::Approx (juce::MidiMessage::getMidiNoteInHertz (60)));
}

TEST_CASE ("Missing play settings restore a snap and no drift without editing the source state", "[tmf_additive_synth][play]")
{
    juce::ValueTree state { "COLOURS_PRESET" };
    const auto source = state.toXmlString();
    const auto restored = tmf::play::withDefaults (state);
    CHECK (state.toXmlString() == source);
    const auto glide = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::play::glideParameterId)).getProperty ("value"));
    const auto drift = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::play::driftParameterId)).getProperty ("value"));
    const auto bend = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::play::bendParameterId)).getProperty ("value"));
    CHECK (glide == Catch::Approx (tmf::play::defaultGlideSeconds));
    CHECK (drift == Catch::Approx (tmf::play::defaultDriftCents));
    CHECK (bend == Catch::Approx (static_cast<float> (tmf::play::defaultBendSemitones)));
    CHECK_FALSE (tmf::play::withDefaults ({}).isValid());
}
