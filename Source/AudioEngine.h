#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>

class AudioEngine : public juce::AudioIODeviceCallback
{
public:
    static constexpr int numMeterChannels = 32;

    AudioEngine();
    ~AudioEngine() override;

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext& context) override;

    void setMasterGain (float gain);
    void setChannelMuted (int channel, bool muted);
    float getPeakLevel (int channel) const;

    void scanVST3Plugins();
    bool loadPlugin (const juce::PluginDescription& desc, juce::String& errorMessage);
    void unloadPlugin();
    juce::String getActivePluginName() const;

    juce::AudioPluginFormatManager& getFormatManager() noexcept { return formatManager; }
    juce::KnownPluginList& getKnownPluginList() noexcept { return knownPluginList; }

private:
    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;

    std::atomic<float> masterGain { 1.0f };
    std::array<std::atomic<bool>, numMeterChannels> mutedChannels;
    std::array<std::atomic<float>, numMeterChannels> peakLevels;

    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPluginList;
    juce::CriticalSection pluginLock;
    std::unique_ptr<juce::AudioPluginInstance> activePlugin;

    juce::AudioBuffer<float> pluginBuffer;
    juce::MidiBuffer midiBuffer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioEngine)
};
