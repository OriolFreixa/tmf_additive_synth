#include "tmf_additive_synth.h"

namespace tmf
{
    bool VoiceInterceptorAdditiveSynth::collectHarmonics()
    {
        generatedWaveTable.clear();
        auto keepRefreshing = false;

        auto nyquistFrequency = static_cast<int> (sampleRate / 2.0f);
        auto nyquistHarmonic = static_cast<int> (static_cast<float> (nyquistFrequency) / unison.sharpestFrequency());
        for (auto& collector : harmonicCollectors)
        {
            if (collector->getOrder() == -1)
                continue;

            // The table has two entries for each harmonic (amplitude and phase).
            // The first entry is reserved for the DC component.
            // The second entry is the Nyquist bin, which stays unused.
            auto nyquistTableSize = (nyquistHarmonic * 2) + 2;
            collector->collectHarmonics (generatedWaveTable, static_cast<size_t> (juce::jmin (waveTableSize, nyquistTableSize)));
            keepRefreshing = keepRefreshing || collector->waveTableRefreshNeeded();
        }

        return keepRefreshing;
    }

    void VoiceInterceptorAdditiveSynth::generateWaveTable()
    {
        additiveWavetable::saturateStereoHarmonics (generatedWaveTable);
        for (int channel = 0; channel < generatedWaveTable.getNumChannels(); ++channel)
        {
            auto* channelData = generatedWaveTable.getWritePointer (channel);
            juce::FloatVectorOperations::multiply (channelData, waveTableVolumeMultipliers.data(), waveTableSize);
            fourierTransform.transformRealInverse (channelData);
        }
    }

    bool VoiceInterceptorAdditiveSynth::generatedTableMatchesTarget() const
    {
        for (int channel = 0; channel < 2; ++channel)
            if (!std::equal (generatedWaveTable.getReadPointer (channel),
                    generatedWaveTable.getReadPointer (channel) + waveTableSize,
                    waveTableBuffer.getReadPointer (channel)))
                return false;
        return true;
    }

    void VoiceInterceptorAdditiveSynth::installGeneratedWaveTable()
    {
        if (hasPlaybackTable && !pitchRefreshPending && generatedTableMatchesTarget())
            return;

        const auto crossfade = hasPlaybackTable && !pitchRefreshPending;
        if (crossfade)
            captureTransitionSource();
        std::swap (waveTableBuffer, generatedWaveTable);
        transitionSample = crossfade ? 0 : transitionLength;
        hasPlaybackTable = true;
    }

    void VoiceInterceptorAdditiveSynth::captureTransitionSource()
    {
        // Retarget from the waveform currently audible, including an unfinished fade.
        const auto blend = static_cast<float> (transitionSample) / static_cast<float> (transitionLength);
        for (int channel = 0; channel < 2; ++channel)
        {
            auto* source = transitionSourceTable.getWritePointer (channel);
            const auto* target = waveTableBuffer.getReadPointer (channel);
            for (int sample = 0; sample < waveTableSize; ++sample)
                source[sample] = transitionSample == transitionLength ? target[sample] : source[sample] + blend * (target[sample] - source[sample]);
        }
    }
}
