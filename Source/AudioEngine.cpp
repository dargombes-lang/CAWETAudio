#include "AudioEngine.h"
#include <cmath>

AudioEngine::AudioEngine()
{
    for (int i = 0; i < numMeterChannels; ++i)
    {
        mutedChannels[static_cast<size_t> (i)].store (false);
        peakLevels[static_cast<size_t> (i)].store (0.0f);
    }

    formatManager.addDefaultFormats();
}

AudioEngine::~AudioEngine()
{
    unloadPlugin();
}

void AudioEngine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    currentSampleRate = device->getCurrentSampleRate();
    currentBlockSize  = device->getCurrentBufferSizeSamples();

    pluginBuffer.setSize (32, currentBlockSize);
    midiBuffer.clear();

    reverb.setSampleRate (currentSampleRate);
    reverb.reset();

    const juce::ScopedLock sl (pluginLock);
    if (activePlugin != nullptr)
        activePlugin->prepareToPlay (currentSampleRate, currentBlockSize);
}

void AudioEngine::audioDeviceStopped()
{
    const juce::ScopedLock sl (pluginLock);
    if (activePlugin != nullptr)
        activePlugin->releaseResources();
}

void AudioEngine::audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                                   int numInputChannels,
                                                   float* const* outputChannelData,
                                                   int numOutputChannels,
                                                   int numSamples,
                                                   const juce::AudioIODeviceCallbackContext&)
{
    if (numOutputChannels <= 0 || numSamples <= 0)
        return;

    const int channelsToProcess = juce::jmin (32, numOutputChannels);

    if (pluginBuffer.getNumChannels() < channelsToProcess || pluginBuffer.getNumSamples() < numSamples)
        pluginBuffer.setSize (channelsToProcess, numSamples, false, false, true);

    pluginBuffer.clear();

    for (int ch = 0; ch < juce::jmin (numInputChannels, channelsToProcess); ++ch)
    {
        if (inputChannelData[ch] != nullptr)
            pluginBuffer.copyFrom (ch, 0, inputChannelData[ch], numSamples);
    }

    {
        const juce::ScopedTryLock stl (pluginLock);
        if (stl.isLocked() && activePlugin != nullptr)
        {
            midiBuffer.clear();
            activePlugin->processBlock (pluginBuffer, midiBuffer);
        }
    }

    for (int ch = 0; ch < numOutputChannels; ++ch)
    {
        if (outputChannelData[ch] != nullptr)
            juce::FloatVectorOperations::clear (outputChannelData[ch], numSamples);
    }

    juce::AudioBuffer<float> auxBuf (MixerBusFxState::numAuxBuses, numSamples);
    auxBuf.clear();

    const float globalMasterGain = masterGain.load() * mixerState.masterGain.load();
    const int activeInputChannels = juce::jmin (numInputChannels, MixerBusFxState::numChannels);

    bool anySolo = false;
    for (int ch = 0; ch < activeInputChannels; ++ch)
    {
        if (mixerState.channels[static_cast<size_t> (ch)].solo.load())
        {
            anySolo = true;
            break;
        }
    }

    // Track CH: insert processing (placeholder hook), pre/post-fader Aux Send, dan pan sum ke Main L/R
    for (int ch = 0; ch < activeInputChannels; ++ch)
    {
        const auto* src = (ch < pluginBuffer.getNumChannels())
                              ? pluginBuffer.getReadPointer (ch)
                              : nullptr;
        if (src == nullptr)
            continue;

        auto& chState = mixerState.channels[static_cast<size_t> (ch)];
        const bool isLegacyMuted = (ch < numMeterChannels) ? mutedChannels[static_cast<size_t> (ch)].load() : false;
        const bool isMuted = isLegacyMuted || chState.mute.load() || (anySolo && ! chState.solo.load());
        if (isMuted)
            continue;

        // Baca status insert slot channel (siap dihubungkan ke DSP per-insert)
        for (int ins = 0; ins < MixerBusFxState::numChannelInserts; ++ins)
        {
            auto& slot = chState.inserts[static_cast<size_t> (ins)];
            const int fxType = slot.type.load();
            const bool bypassed = slot.bypass.load();
            juce::ignoreUnused (fxType, bypassed);
        }

        const float g   = chState.gain.load();
        const float pan = juce::jlimit (-1.0f, 1.0f, chState.pan.load());
        const float lGain = g * juce::jmin (1.0f, 1.0f - pan);
        const float rGain = g * juce::jmin (1.0f, 1.0f + pan);

        for (int i = 0; i < numSamples; ++i)
        {
            const float s = src[i];
            const float postFaderSample = s * g;

            if (numOutputChannels > 0 && outputChannelData[0] != nullptr)
                outputChannelData[0][i] += s * lGain;
            if (numOutputChannels > 1 && outputChannelData[1] != nullptr)
                outputChannelData[1][i] += s * rGain;

            for (int b = 0; b < MixerBusFxState::numAuxBuses; ++b)
            {
                const auto& send = chState.auxSends[static_cast<size_t> (b)];
                if (send.mute.load())
                    continue;

                const float level = send.level.load();
                const float tapSample = send.preFader.load() ? s : postFaderSample;
                auxBuf.addSample (b, i, tapSample * level);
            }
        }
    }

    // Aux/Bus 1-4: insert check, output bus tambahan (ch 2..5), dan Reverb return pada Aux 0 ke Main L/R
    bool anyAuxSolo = false;
    for (int b = 0; b < MixerBusFxState::numAuxBuses; ++b)
    {
        if (mixerState.auxBuses[static_cast<size_t> (b)].solo.load())
        {
            anyAuxSolo = true;
            break;
        }
    }

    for (int b = 0; b < MixerBusFxState::numAuxBuses; ++b)
    {
        auto& bus = mixerState.auxBuses[static_cast<size_t> (b)];
        const bool busMuted = bus.mute.load() || (anyAuxSolo && ! bus.solo.load());
        if (busMuted)
            continue;

        for (int ins = 0; ins < MixerBusFxState::numBusInserts; ++ins)
        {
            auto& slot = bus.inserts[static_cast<size_t> (ins)];
            const int fxType = slot.type.load();
            const bool bypassed = slot.bypass.load();
            juce::ignoreUnused (fxType, bypassed);
        }

        const float bg = bus.gain.load();
        const auto* busSrc = auxBuf.getReadPointer (b);

        const int outCh = 2 + b;
        if (outCh < numOutputChannels && outputChannelData[outCh] != nullptr)
        {
            for (int i = 0; i < numSamples; ++i)
                outputChannelData[outCh][i] += busSrc[i] * bg;
        }

        // Aux 1 (index 0) difungsikan sebagai send/return Reverb ke Main L/R jika insert pertama bertipe Reverb
        if (b == 0 && numOutputChannels >= 2)
        {
            const auto& fxSlot = bus.inserts[0];
            const auto fxType = static_cast<MixerBusFxState::FxType> (fxSlot.type.load());
            if (! fxSlot.bypass.load() && fxType == MixerBusFxState::FxType::Reverb)
            {
                juce::Reverb::Parameters rp;
                rp.roomSize = juce::jlimit (0.0f, 1.0f, fxSlot.paramA.load());
                rp.damping  = juce::jlimit (0.0f, 1.0f, fxSlot.paramB.load());
                rp.wetLevel = juce::jlimit (0.0f, 1.0f, fxSlot.mix.load());
                rp.dryLevel = 0.0f;
                reverb.setParameters (rp);

                juce::AudioBuffer<float> wet (2, numSamples);
                wet.copyFrom (0, 0, busSrc, numSamples);
                wet.copyFrom (1, 0, busSrc, numSamples);
                reverb.processStereo (wet.getWritePointer (0), wet.getWritePointer (1), numSamples);

                for (int i = 0; i < numSamples; ++i)
                {
                    if (outputChannelData[0] != nullptr)
                        outputChannelData[0][i] += wet.getSample (0, i) * bg;
                    if (outputChannelData[1] != nullptr)
                        outputChannelData[1][i] += wet.getSample (1, i) * bg;
                }
            }
        }
    }

    // Master inserts hook (siap dihubungkan ke limiter/metering master)
    for (int ins = 0; ins < MixerBusFxState::numBusInserts; ++ins)
    {
        auto& slot = mixerState.masterInserts[static_cast<size_t> (ins)];
        const int fxType = slot.type.load();
        const bool bypassed = slot.bypass.load();
        juce::ignoreUnused (fxType, bypassed);
    }

    // Master gain & peak metering per output channel
    for (int ch = 0; ch < numOutputChannels; ++ch)
    {
        float* out = outputChannelData[ch];
        if (out == nullptr)
            continue;

        float peak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
        {
            const float sample = out[i] * globalMasterGain;
            out[i] = sample;
            const float absVal = std::abs (sample);
            if (absVal > peak)
                peak = absVal;
        }

        if (ch < numMeterChannels)
            peakLevels[static_cast<size_t> (ch)].store (peak);
    }
}

void AudioEngine::setMasterGain (float gain)
{
    masterGain.store (gain);
}

void AudioEngine::setChannelMuted (int channel, bool muted)
{
    if (channel >= 0 && channel < numMeterChannels)
        mutedChannels[static_cast<size_t> (channel)].store (muted);
}

float AudioEngine::getPeakLevel (int channel) const
{
    if (channel >= 0 && channel < numMeterChannels)
        return peakLevels[static_cast<size_t> (channel)].load();

    return 0.0f;
}

void AudioEngine::scanVST3Plugins()
{
    knownPluginList.clear();

    juce::FileSearchPath searchPath;
    searchPath.add (juce::File ("C:\\Program Files\\Common Files\\VST3"));

    for (auto* format : formatManager.getFormats())
    {
        if (format->getName().containsIgnoreCase ("VST3"))
        {
            juce::PluginDirectoryScanner scanner (knownPluginList, *format, searchPath, true, juce::File());
            juce::String pluginBeingScanned;
            while (scanner.scanNextFile (true, pluginBeingScanned)) {}
        }
    }
}

bool AudioEngine::loadPlugin (const juce::PluginDescription& desc, juce::String& errorMessage)
{
    auto instance = formatManager.createPluginInstance (desc, currentSampleRate, currentBlockSize, errorMessage);
    if (instance == nullptr)
        return false;

    instance->prepareToPlay (currentSampleRate, currentBlockSize);

    const juce::ScopedLock sl (pluginLock);
    if (activePlugin != nullptr)
        activePlugin->releaseResources();

    activePlugin = std::move (instance);
    return true;
}

void AudioEngine::unloadPlugin()
{
    const juce::ScopedLock sl (pluginLock);
    if (activePlugin != nullptr)
    {
        activePlugin->releaseResources();
        activePlugin.reset();
    }
}

juce::String AudioEngine::getActivePluginName() const
{
    const juce::ScopedLock sl (pluginLock);
    if (activePlugin != nullptr)
        return activePlugin->getName();

    return "None";
}
