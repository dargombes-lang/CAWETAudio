#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <memory>
#include "MixerBusFxState.h"

class AudioEngine : public juce::AudioIODeviceCallback
{
public:
    static constexpr int numMeterChannels = 8;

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
    juce::KnownPluginList& getKnownPlugins() { return knownPluginList; }

    bool loadPlugin (const juce::PluginDescription& desc, juce::String& errorMessage);
    void unloadPlugin();
    juce::AudioPluginInstance* getActivePlugin() const { return activePlugin.get(); }
    juce::String getActivePluginName() const;

    MixerBusFxState mixerState;

private:
    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;

    juce::AudioBuffer<float> pluginBuffer;
    juce::MidiBuffer midiBuffer;
    juce::Reverb reverb;

    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPluginList;
    std::unique_ptr<juce::AudioPluginInstance> activePlugin;
    mutable juce::CriticalSection pluginLock;

    std::atomic<float> masterGain { 1.0f };
    std::array<std::atomic<bool>, numMeterChannels> mutedChannels {};
    std::array<std::atomic<float>, numMeterChannels> peakLevels {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioEngine)
};
