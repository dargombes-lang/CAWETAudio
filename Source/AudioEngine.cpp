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

    pluginBuffer.setSize (numMeterChannels, currentBlockSize);
    midiBuffer.clear();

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

    const int channelsToProcess = juce::jmin (numMeterChannels, juce::jmax (numInputChannels, numOutputChannels));

    if (pluginBuffer.getNumChannels() < channelsToProcess || pluginBuffer.getNumSamples() < numSamples)
        pluginBuffer.setSize (channelsToProcess, numSamples, false, false, true);

    pluginBuffer.clear();

    // Salin input ASIO ke buffer proses
    for (int ch = 0; ch < juce::jmin (numInputChannels, channelsToProcess); ++ch)
    {
        if (inputChannelData[ch] != nullptr)
            pluginBuffer.copyFrom (ch, 0, inputChannelData[ch], numSamples);
    }

    // Proses plugin VST3 aktif (jika ada)
    {
        const juce::ScopedTryLock stl (pluginLock);
        if (stl.isLocked() && activePlugin != nullptr)
        {
            midiBuffer.clear();
            activePlugin->processBlock (pluginBuffer, midiBuffer);
        }
    }

    // Routing langsung ke output ASIO + mute per channel + master gain + peak meter
    const float gain = masterGain.load();

    for (int ch = 0; ch < numOutputChannels; ++ch)
    {
        float* out = outputChannelData[ch];
        if (out == nullptr)
            continue;

        const bool isMuted = (ch < numMeterChannels) ? mutedChannels[static_cast<size_t> (ch)].load() : false;

        if (isMuted || ch >= pluginBuffer.getNumChannels())
        {
            juce::FloatVectorOperations::clear (out, numSamples);
            if (ch < numMeterChannels)
                peakLevels[static_cast<size_t> (ch)].store (0.0f);
            continue;
        }

        const float* src = pluginBuffer.getReadPointer (ch);
        float peak = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            const float sample = src[i] * gain;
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
