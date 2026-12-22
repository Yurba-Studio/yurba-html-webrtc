#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <yurba/html/media.h>

#include "api/audio/audio_device.h"
#include "api/audio/audio_processing.h"
#include "api/media_stream_interface.h"
#include "api/scoped_refptr.h"
#include "api/video/video_frame.h"
#include "api/video/video_sink_interface.h"

namespace yurba::html::rtc
{
	// The audio device module: plays nothing and records nothing itself. Its playout clock pulls the mixed remote
	// audio every 10 ms, which runs the receive streams (their per-track sinks feed remote_audio) and gives the echo
	// canceller its reference; microphones reach the send streams through local_audio sources.
	webrtc::scoped_refptr<webrtc::AudioDeviceModule> make_audio_device();

	// The audio processing module the factory built (echo canceller, noise suppression, gain), or null before.
	void set_audio_processing(webrtc::scoped_refptr<webrtc::AudioProcessing> apm);
	webrtc::scoped_refptr<webrtc::AudioProcessing> audio_processing();

	// Local tracks: a thread per source takes the capture source's frames or sound and hands them to libwebrtc.
	// A microphone's sound goes through the audio processing module first when `process` is set.
	webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface> make_video_source(std::shared_ptr<html::capture_source> src);
	webrtc::scoped_refptr<webrtc::AudioSourceInterface> make_audio_source(std::shared_ptr<html::capture_source> src, bool process);

	// A remote track as the engine sees it. `on_flow` is called (from any thread) with true when media starts.
	class remote_track : public html::capture_source
	{
		public:
			virtual void detach() = 0; // the receiver is gone: ended() turns true
	};

	std::shared_ptr<remote_track> make_remote_video(webrtc::scoped_refptr<webrtc::VideoTrackInterface> track,
	                                                std::function<void(bool)> on_flow);
	std::shared_ptr<remote_track> make_remote_audio(webrtc::scoped_refptr<webrtc::AudioTrackInterface> track,
	                                                std::function<void(bool)> on_flow);
} // namespace yurba::html::rtc
