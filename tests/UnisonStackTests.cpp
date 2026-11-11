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

    std::shared_ptr<tmf::HarmonicCollectorSine> audibleSine (float pan)
    {
        auto sine = std::make_shared<tmf::HarmonicCollectorSine>();
        sine->setParams ({ 1.0f, pan, 0 });
        return sine;
    }

    tmf::VoiceInterceptorAdditiveSynth preparedVoice (const std::shared_ptr<tmf::AdditiveSynthHarmonicCollector>& collector,
        double sampleRate,
        int note)
    {
        tmf::VoiceInterceptorAdditiveSynth voice;
        voice.addHarmonicCollector (collector);
        voice.prepareToPlay (sampleRate, 128, 2);
        voice.startNote (note, 1.0f, 8192);
        return voice;
    }

    juce::AudioBuffer<float> renderVoice (tmf::VoiceInterceptorAdditiveSynth& voice, int numSamples)
    {
        juce::AudioBuffer<float> buffer { 2, numSamples };
        buffer.clear();
        voice.processBlock (buffer, 0, numSamples);
        return buffer;
    }

    float peak (const juce::AudioBuffer<float>& buffer, int channel)
    {
        return buffer.getMagnitude (channel, 0, buffer.getNumSamples());
    }

    float goertzelMagnitude (const float* samples, int numSamples, double sampleRate, double frequency)
    {
        const auto omega = juce::MathConstants<double>::twoPi * frequency / sampleRate;
        const auto coefficient = 2.0 * std::cos (omega);
        double previous = 0.0;
        double older = 0.0;
        for (int index = 0; index < numSamples; ++index)
        {
            const auto current = static_cast<double> (samples[index]) + coefficient * previous - older;
            older = previous;
            previous = current;
        }
        const auto real = previous - older * std::cos (omega);
        const auto imaginary = older * std::sin (omega);
        return static_cast<float> (std::hypot (real, imaginary));
    }

    int packedCutoff (float frequency, float sampleRate)
    {
        const auto nyquistFrequency = static_cast<int> (sampleRate / 2.0f);
        const auto harmonic = static_cast<int> (static_cast<float> (nyquistFrequency) / frequency);
        return std::min (waveTableSize, harmonic * 2 + 2);
    }
}

TEST_CASE ("Unison readers spread symmetrically and a single reader stays centred", "[tmf_additive_synth][unison]")
{
    const auto single = tmf::unisonStack::layoutReaders (1, 50.0f);
    CHECK (single.count == 1);
    CHECK (single.readers[0].cents == 0.0f);
    CHECK (single.readers[0].gain == 1.0f);

    const auto three = tmf::unisonStack::layoutReaders (3, 10.0f);
    CHECK (three.count == 3);
    CHECK (three.readers[0].cents == -10.0f);
    CHECK (three.readers[1].cents == 0.0f);
    CHECK (three.readers[2].cents == 10.0f);
    CHECK (three.readers[0].gain == Catch::Approx (1.0f / std::sqrt (3.0f)));

    const auto four = tmf::unisonStack::layoutReaders (4, 30.0f);
    CHECK (four.readers[0].cents == -30.0f);
    CHECK (four.readers[1].cents == Catch::Approx (-10.0f));
    CHECK (four.readers[2].cents == Catch::Approx (10.0f));
    CHECK (four.readers[3].cents == 30.0f);
    CHECK (tmf::unisonStack::layoutReaders (0, -4.0f).count == 1);
    CHECK (tmf::unisonStack::layoutReaders (9, 80.0f).readers[3].cents == 50.0f);
}

TEST_CASE ("One unison reader matches a single oscillator at any detune", "[tmf_additive_synth][unison]")
{
    auto centred = preparedVoice (audibleSine (0.0f), 48000.0, 69);
    auto detuned = preparedVoice (audibleSine (0.0f), 48000.0, 69);
    detuned.setHostedUnison (1, 50.0f);
    const auto plain = renderVoice (centred, 64);
    const auto heldDetune = renderVoice (detuned, 64);
    for (int channel = 0; channel < 2; ++channel)
        for (int sample = 0; sample < plain.getNumSamples(); ++sample)
            CHECK (heldDetune.getSample (channel, sample) == Catch::Approx (plain.getSample (channel, sample)).margin (1.0e-6f));
}

TEST_CASE ("Adding unison readers keeps the sounding phase and seeds the new ones", "[tmf_additive_synth][unison]")
{
    auto voice = preparedVoice (audibleSine (0.0f), 48000.0, 69);
    renderVoice (voice, 80);
    const auto continuedPhase = voice.unisonReaderPhase (0);
    CHECK (continuedPhase > 0.0f);

    voice.setHostedUnison (3, 10.0f);
    CHECK (voice.unisonReaderCount() == 3);
    CHECK (voice.unisonReaderCents (0) == -10.0f);
    CHECK (voice.unisonReaderCents (1) == 0.0f);
    CHECK (voice.unisonReaderCents (2) == 10.0f);
    CHECK (voice.unisonReaderPhase (0) == Catch::Approx (continuedPhase));
    CHECK (voice.unisonReaderPhase (1) == Catch::Approx (juce::MathConstants<float>::twoPi / 3.0f));
    CHECK (voice.unisonReaderPhase (2) == Catch::Approx (2.0f * juce::MathConstants<float>::twoPi / 3.0f));
}

TEST_CASE ("Two opposite unison readers of one sine table cancel", "[tmf_additive_synth][unison]")
{
    auto voice = preparedVoice (audibleSine (0.0f), 48000.0, 69);
    voice.setHostedUnison (2, 0.0f);
    const auto output = renderVoice (voice, 256);
    CHECK (peak (output, 0) < 1.0e-3f);
    CHECK (peak (output, 1) < 1.0e-3f);
}

TEST_CASE ("Four detuned readers produce four partials from the same stereo table", "[tmf_additive_synth][unison]")
{
    constexpr double sampleRate = 48000.0;
    constexpr int numSamples = 65536;
    constexpr float detune = 50.0f;
    auto voice = preparedVoice (audibleSine (0.0f), sampleRate, 69);
    voice.setHostedUnison (4, detune);
    const auto output = renderVoice (voice, numSamples);
    const auto fundamental = juce::MidiMessage::getMidiNoteInHertz (69);
    const auto centre = goertzelMagnitude (output.getReadPointer (0), numSamples, sampleRate, fundamental);
    for (int index = 0; index < 4; ++index)
    {
        const auto cents = voice.unisonReaderCents (index);
        const auto frequency = fundamental * std::pow (2.0, static_cast<double> (cents) / 1200.0);
        const auto left = goertzelMagnitude (output.getReadPointer (0), numSamples, sampleRate, frequency);
        const auto right = goertzelMagnitude (output.getReadPointer (1), numSamples, sampleRate, frequency);
        CHECK (left > centre * 8.0f);
        CHECK (right == Catch::Approx (left).epsilon (0.02));
    }
}

TEST_CASE ("Unison detune keeps a hard-panned spectrum on its original side", "[tmf_additive_synth][unison]")
{
    auto voice = preparedVoice (audibleSine (-100.0f), 48000.0, 69);
    voice.setHostedUnison (4, 20.0f);
    const auto output = renderVoice (voice, 4096);
    CHECK (peak (output, 0) > 0.1f);
    CHECK (peak (output, 1) < 1.0e-4f);
}

TEST_CASE ("Detune modulation moves every reader and reports its normalized position", "[tmf_additive_synth][unison]")
{
    auto voice = preparedVoice (audibleSine (0.0f), 48000.0, 69);
    voice.setHostedUnison (2, 0.0f);
    voice.updateModTargetValue (tmf::unisonStack::detuneParameterId, 1.0f);
    CHECK (voice.effectiveUnisonDetune() == Catch::Approx (50.0f));
    CHECK (voice.unisonReaderCents (0) == -50.0f);
    CHECK (voice.unisonReaderCents (1) == 50.0f);
    const auto position = voice.getEffectiveModulationTargetPosition (tmf::unisonStack::detuneParameterId);
    REQUIRE (position.has_value());
    CHECK (*position == Catch::Approx (1.0f));
    CHECK_FALSE (voice.getEffectiveModulationTargetPosition (tmf::unisonStack::voicesParameterId).has_value());
}

TEST_CASE ("Small detune keeps the shared harmonic cutoff and a wide detune rebuilds it", "[tmf_additive_synth][unison]")
{
    constexpr float sampleRate = 44100.0f;
    auto probe = std::make_shared<HarmonicCutoffProbe>();
    probe->setParams ({ 1.0f, 0.0f, 1 });
    auto voice = preparedVoice (probe, sampleRate, 60);
    renderVoice (voice, 32);
    REQUIRE (probe->cutoffs.size() == 1);

    voice.setHostedUnison (4, 0.01f);
    renderVoice (voice, 32);
    CHECK (probe->cutoffs.size() == 1);

    voice.setHostedUnison (4, 50.0f);
    renderVoice (voice, 32);
    REQUIRE (probe->cutoffs.size() == 2);
    const auto sharpest = static_cast<float> (juce::MidiMessage::getMidiNoteInHertz (60)) * std::pow (2.0f, 50.0f / 1200.0f);
    CHECK (probe->cutoffs.back() == static_cast<size_t> (packedCutoff (sharpest, sampleRate)));
}

TEST_CASE ("Stack parameters reach the voice from the additive manager snapshot", "[tmf_additive_synth][unison]")
{
    auto collector = std::make_shared<tmf::HarmonicCollectorManager<tmf::HarmonicCollectorSine>>();
    tmf::VoiceInterceptorAdditiveSynthManager manager { { collector } };
    const auto descriptions = manager.getParameterDescriptions();
    const auto tailCount = tmf::tune::parameterCount + tmf::play::parameterCount;
    REQUIRE (descriptions.size() >= tailCount + 2);
    const auto voicesIndex = descriptions.size() - tailCount - 2;
    CHECK (descriptions[voicesIndex].id == tmf::unisonStack::voicesParameterId);
    CHECK_FALSE (descriptions[voicesIndex].canBeModulationTarget);
    CHECK (descriptions[voicesIndex + 1].id == tmf::unisonStack::detuneParameterId);
    CHECK (descriptions[voicesIndex + 1].canBeModulationTarget);

    auto voice = std::dynamic_pointer_cast<tmf::VoiceInterceptorAdditiveSynth> (manager.getOrCreateVoiceInterceptor (0));
    REQUIRE (voice != nullptr);
    std::vector<float> values;
    values.reserve (descriptions.size());
    for (const auto& description : descriptions)
        values.push_back (description.defaultValue);
    values[voicesIndex] = 3.0f;
    values[voicesIndex + 1] = 10.0f;
    manager.applyParameterSnapshot (values);
    CHECK (voice->unisonReaderCount() == 3);
    CHECK (voice->unisonReaderCents (0) == -10.0f);
    CHECK (voice->unisonReaderCents (1) == 0.0f);
    CHECK (voice->unisonReaderCents (2) == 10.0f);
}

TEST_CASE ("Missing stack settings restore one centred voice without editing the source state", "[tmf_additive_synth][unison]")
{
    juce::ValueTree state { "COLOURS_PRESET" };
    const auto source = state.toXmlString();
    const auto restored = tmf::unisonStack::withDefaults (state);
    CHECK (state.toXmlString() == source);
    const auto voices = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::unisonStack::voicesParameterId)).getProperty ("value"));
    const auto detune = static_cast<float> (restored.getChildWithProperty ("id", juce::String (tmf::unisonStack::detuneParameterId)).getProperty ("value"));
    CHECK (voices == static_cast<float> (tmf::unisonStack::defaultVoices));
    CHECK (detune == 0.0f);
    CHECK_FALSE (tmf::unisonStack::withDefaults ({}).isValid());
}
