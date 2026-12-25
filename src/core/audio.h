#pragma once

// Sound playback through miniaudio. Without an output device (headless runs,
// --mute) the engine still accepts calls and plays nothing.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fx {

using SoundId = uint32_t;	///< 0 = none

class AudioEngine {
public:
	AudioEngine();
	~AudioEngine();
	AudioEngine(const AudioEngine&) = delete;
	AudioEngine& operator=(const AudioEngine&) = delete;

	/// Opens the default output device; false (and silent) when there is none.
	bool init(bool mute = false);
	/// Opens no device: the mix is pulled with render() instead, as fast as
	/// the caller likes. For recording a video's sound and for tests.
	bool initOffline(uint32_t sampleRate = 48000);
	bool active() const;
	bool offline() const;
	uint32_t sampleRate() const;
	/// Offline only: the next `frames` of the mix as interleaved stereo
	/// floats. Returns the frames written (0 when not offline).
	size_t render(float* stereo, size_t frames);

	/// Starts a sound `offset` seconds in. Returns 0 if the file cannot play.
	SoundId play(const std::string& path, float volume, float pitch, bool loop, float offset = 0.f);
	void setVolume(SoundId id, float volume);
	void setPitch(SoundId id, float pitch);
	void stop(SoundId id);
	void stopAll();
	/// Stops the output device while no sound plays, so an idle program
	/// costs the system no audio work; the next play() starts it again.
	void suspendWhenSilent();
	/// Stops the output device with the sounds where they are, until
	/// hold(false). Sounds started meanwhile are heard after it.
	void hold(bool on);
	bool playing(SoundId id) const;
	void setMasterVolume(float v);

	/// Length of a sound file in seconds, 0 if unknown. Works when muted.
	static float fileLength(const std::string& path);

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace fx
