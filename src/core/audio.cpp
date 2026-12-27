#include "core/audio.h"

#include <miniaudio.h>

#include <map>

namespace fx {

struct AudioEngine::Impl {
	ma_engine engine{};
	bool ready = false;
	bool offline = false;
	bool suspended = false;	///< the output device stopped by suspendWhenSilent
	bool held = false;	///< and by hold(): it runs with neither
	SoundId nextId = 1;
	std::map<SoundId, std::unique_ptr<ma_sound>> sounds;

	void reap()
	{
		// Sounds that ended on their own.
		for (auto it = sounds.begin(); it != sounds.end();) {
			if (ma_sound_at_end(it->second.get())) {
				ma_sound_uninit(it->second.get());
				it = sounds.erase(it);
			} else {
				++it;
			}
		}
	}
};

AudioEngine::AudioEngine() : m(std::make_unique<Impl>()) {}

AudioEngine::~AudioEngine()
{
	stopAll();
	if (m->ready) ma_engine_uninit(&m->engine);
}

bool AudioEngine::init(bool mute)
{
	if (m->ready || mute) return m->ready;
	ma_engine_config cfg = ma_engine_config_init();
	m->ready = ma_engine_init(&cfg, &m->engine) == MA_SUCCESS;
	return m->ready;
}

bool AudioEngine::initOffline(uint32_t sampleRate)
{
	if (m->ready) return m->offline;
	ma_engine_config cfg = ma_engine_config_init();
	cfg.noDevice = MA_TRUE;
	cfg.channels = 2;
	cfg.sampleRate = sampleRate;
	m->ready = ma_engine_init(&cfg, &m->engine) == MA_SUCCESS;
	m->offline = m->ready;
	return m->ready;
}

bool AudioEngine::active() const { return m->ready; }
bool AudioEngine::offline() const { return m->offline; }
uint32_t AudioEngine::sampleRate() const { return m->ready ? ma_engine_get_sample_rate(&m->engine) : 0; }

size_t AudioEngine::render(float* stereo, size_t frames)
{
	if (!m->offline || !stereo) return 0;
	// miniaudio fills the whole buffer, with silence where nothing plays
	// (and counts only the frames that had sound in them)
	if (ma_engine_read_pcm_frames(&m->engine, stereo, frames, nullptr) != MA_SUCCESS) return 0;
	return frames;
}

SoundId AudioEngine::play(const std::string& path, float volume, float pitch, bool loop, float offset)
{
	if (!m->ready || path.empty()) return 0;
	m->reap();
	if (m->suspended) {
		if (!m->held && ma_engine_start(&m->engine) != MA_SUCCESS) return 0;
		m->suspended = false;
	}
	auto s = std::make_unique<ma_sound>();
	if (ma_sound_init_from_file(&m->engine, path.c_str(), MA_SOUND_FLAG_DECODE, nullptr, nullptr, s.get()) != MA_SUCCESS)
		return 0;
	ma_sound_set_volume(s.get(), volume);
	ma_sound_set_pitch(s.get(), pitch > 0.01f ? pitch : 0.01f);
	ma_sound_set_looping(s.get(), loop ? MA_TRUE : MA_FALSE);
	if (offset > 0.f) {
		ma_format fmt;
		ma_uint32 channels = 0, rate = 0;
		ma_uint64 length = 0;
		if (ma_sound_get_data_format(s.get(), &fmt, &channels, &rate, nullptr, 0) == MA_SUCCESS && rate > 0) {
			ma_uint64 frame = ma_uint64(double(offset) * rate);
			if (ma_sound_get_length_in_pcm_frames(s.get(), &length) == MA_SUCCESS && length > 0) {
				if (loop) frame %= length;
				else if (frame >= length) {
					ma_sound_uninit(s.get());
					return 0;	// already over
				}
			}
			ma_sound_seek_to_pcm_frame(s.get(), frame);
		}
	}
	if (ma_sound_start(s.get()) != MA_SUCCESS) {
		ma_sound_uninit(s.get());
		return 0;
	}
	const SoundId id = m->nextId++;
	m->sounds[id] = std::move(s);
	return id;
}

void AudioEngine::setVolume(SoundId id, float volume)
{
	if (auto it = m->sounds.find(id); it != m->sounds.end()) ma_sound_set_volume(it->second.get(), volume);
}

void AudioEngine::setPitch(SoundId id, float pitch)
{
	if (auto it = m->sounds.find(id); it != m->sounds.end())
		ma_sound_set_pitch(it->second.get(), pitch > 0.01f ? pitch : 0.01f);
}

void AudioEngine::stop(SoundId id)
{
	auto it = m->sounds.find(id);
	if (it == m->sounds.end()) return;
	ma_sound_stop(it->second.get());
	ma_sound_uninit(it->second.get());
	m->sounds.erase(it);
}

void AudioEngine::stopAll()
{
	for (auto& [id, s] : m->sounds) {
		ma_sound_stop(s.get());
		ma_sound_uninit(s.get());
	}
	m->sounds.clear();
}

void AudioEngine::suspendWhenSilent()
{
	if (!m->ready || m->offline || m->suspended) return;
	m->reap();
	if (m->sounds.empty() && (m->held || ma_engine_stop(&m->engine) == MA_SUCCESS))
		m->suspended = true;
}

void AudioEngine::hold(bool on)
{
	if (!m->ready || m->offline || m->held == on) return;
	if (!m->suspended && (on ? ma_engine_stop(&m->engine) : ma_engine_start(&m->engine)) != MA_SUCCESS) return;
	m->held = on;
}

bool AudioEngine::playing(SoundId id) const
{
	auto it = m->sounds.find(id);
	return it != m->sounds.end() && ma_sound_is_playing(it->second.get()) && !ma_sound_at_end(it->second.get());
}

void AudioEngine::setMasterVolume(float v)
{
	if (m->ready) ma_engine_set_volume(&m->engine, v);
}

float AudioEngine::fileLength(const std::string& path)
{
	ma_decoder decoder;
	if (ma_decoder_init_file(path.c_str(), nullptr, &decoder) != MA_SUCCESS) return 0.f;
	ma_uint64 frames = 0;
	float seconds = 0.f;
	if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) == MA_SUCCESS && decoder.outputSampleRate > 0)
		seconds = float(double(frames) / decoder.outputSampleRate);
	ma_decoder_uninit(&decoder);
	return seconds;
}

} // namespace fx
