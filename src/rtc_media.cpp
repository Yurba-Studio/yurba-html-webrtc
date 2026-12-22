#include "rtc_media.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <set>

#include "api/audio/audio_device_defines.h"
#include "api/notifier.h"
#include "api/video/adapted_video_track_source.h"
#include "api/video/i420_buffer.h"
#include "modules/audio_device/include/audio_device_default.h"
#include "rtc_base/time_utils.h"
#include "third_party/libyuv/include/libyuv.h"

namespace yurba::html::rtc
{
	using namespace std::chrono_literals;

	static std::mutex g_apm_lock;
	static webrtc::scoped_refptr<webrtc::AudioProcessing> g_apm;
	// the delay between the playout pull and the speaker plus the capture buffering, as the echo canceller's start
	// value; AEC3 finds the true delay itself
	constexpr int k_stream_delay_ms = 60;

	void set_audio_processing(webrtc::scoped_refptr<webrtc::AudioProcessing> apm)
	{
		std::lock_guard<std::mutex> guard(g_apm_lock);
		g_apm = std::move(apm);
	}

	webrtc::scoped_refptr<webrtc::AudioProcessing> audio_processing()
	{
		std::lock_guard<std::mutex> guard(g_apm_lock);
		return g_apm;
	}

	// the delay reported from the pull to the speaker: the page's audio output adds about this much
	constexpr uint16_t k_playout_delay_ms = 40;

	class audio_device : public webrtc::webrtc_impl::AudioDeviceModuleDefault<webrtc::AudioDeviceModule>
	{
			std::mutex m_lock;
			webrtc::AudioTransport* m_transport = nullptr;
			std::thread m_thread;
			std::atomic<bool> m_playing{false};
			bool m_play_init = false;
			bool m_rec_init = false;
			std::atomic<bool> m_recording{false};
			// what the playout clock pulled, for the "media-playout" stats (Chrome's come from its audio device)
			mutable std::mutex m_stats_lock;
			Stats m_stats;

			void playout_loop()
			{
				constexpr int rate = 48000;
				constexpr int channels = 2;
				constexpr int frames = rate / 100;
				std::vector<int16_t> buf(size_t(frames) * channels);
				auto next = std::chrono::steady_clock::now();

				while(m_playing.load())
				{
					{
						std::lock_guard<std::mutex> guard(m_lock);
						if(m_transport)
						{
							size_t out = 0;
							int64_t elapsed = 0;
							int64_t ntp = 0;
							m_transport->NeedMorePlayData(frames, sizeof(int16_t) * channels, channels, rate, buf.data(), out, &elapsed,
							                              &ntp);

							std::lock_guard<std::mutex> g2(m_stats_lock);
							m_stats.total_samples_count += uint64_t(frames);
							m_stats.total_samples_duration_s += double(frames) / rate;
							m_stats.total_playout_delay_s += double(frames) * k_playout_delay_ms / 1000.0;
						}
					}

					next += 10ms;
					auto now = std::chrono::steady_clock::now();
					// after a stall (a sleeping machine, a debugger) the clock restarts instead of catching up
					if(next < now - 100ms) next = now;

					std::this_thread::sleep_until(next);
				}
			}

		public:
			~audio_device() override { StopPlayout(); }

			int32_t RegisterAudioCallback(webrtc::AudioTransport* transport) override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				m_transport = transport;
				return 0;
			}

			int32_t PlayoutIsAvailable(bool* available) override
			{
				*available = true;
				return 0;
			}

			int32_t RecordingIsAvailable(bool* available) override
			{
				*available = true;
				return 0;
			}

			int32_t InitPlayout() override
			{
				m_play_init = true;
				return 0;
			}

			bool PlayoutIsInitialized() const override { return m_play_init; }

			int32_t InitRecording() override
			{
				m_rec_init = true;
				return 0;
			}

			bool RecordingIsInitialized() const override { return m_rec_init; }

			int32_t StartPlayout() override
			{
				if(m_playing.exchange(true)) return 0;
				m_thread = std::thread(
					[this]
					{
						SetThreadDescription(GetCurrentThread(), L"WebRTC playout clock");
						playout_loop();
					});
				return 0;
			}

			int32_t StopPlayout() override
			{
				if(!m_playing.exchange(false)) return 0;
				if(m_thread.joinable()) m_thread.join();
				return 0;
			}

			bool Playing() const override { return m_playing.load(); }

			int32_t StartRecording() override
			{
				m_recording = true;
				return 0;
			}

			int32_t StopRecording() override
			{
				m_recording = false;
				return 0;
			}

			bool Recording() const override { return m_recording.load(); }

			int32_t StereoPlayoutIsAvailable(bool* available) const override
			{
				*available = true;
				return 0;
			}

			int32_t StereoPlayout(bool* enabled) const override
			{
				*enabled = true;
				return 0;
			}

			int32_t StereoRecordingIsAvailable(bool* available) const override
			{
				*available = true;
				return 0;
			}

			int32_t StereoRecording(bool* enabled) const override
			{
				*enabled = false;
				return 0;
			}

			int32_t PlayoutDelay(uint16_t* delay_ms) const override
			{
				*delay_ms = k_playout_delay_ms;
				return 0;
			}

			std::optional<Stats> GetStats() const override
			{
				std::lock_guard<std::mutex> guard(m_stats_lock);
				return m_stats;
			}
	};

	webrtc::scoped_refptr<webrtc::AudioDeviceModule> make_audio_device()
	{
		return webrtc::make_ref_counted<audio_device>();
	}

	class local_video : public webrtc::AdaptedVideoTrackSource
	{
			std::shared_ptr<html::capture_source> m_src;
			std::thread m_thread;
			std::atomic<bool> m_stop{false};
			bool m_screen = false;

			void pump()
			{
				uint64_t last = 0;
				while(!m_stop.load())
				{
					if(m_src->ended()) break;

					html::capture_frame f = m_src->frame();
					if(!f.pixels || f.seq == last || f.width <= 0 || f.height <= 0 ||
					   f.pixels->size() < size_t(f.width) * size_t(f.height) * 4)
					{
						std::this_thread::sleep_for(4ms);
						continue;
					}

					last = f.seq;
					int64_t us = webrtc::TimeMicros();

					int aw = 0;
					int ah = 0;
					int cw = 0;
					int ch = 0;
					int cx = 0;
					int cy = 0;
					// odd sizes stay (a 300x225 canvas is sent as such, like Chrome): I420 rounds its chroma planes up, VP8/VP9/AV1
					// take them; the H.264 encoder crops to even itself
					int w = f.width;
					int h = f.height;

					if(w < 2 || h < 2 || !AdaptFrame(w, h, us, &aw, &ah, &cw, &ch, &cx, &cy)) continue;

					auto full = webrtc::I420Buffer::Create(w, h);
					libyuv::ARGBToI420(f.pixels->data(), f.width * 4, full->MutableDataY(), full->StrideY(), full->MutableDataU(),
					                   full->StrideU(), full->MutableDataV(), full->StrideV(), w, h);

					webrtc::scoped_refptr<webrtc::VideoFrameBuffer> buf = full;
					if(aw != w || ah != h || cx || cy)
					{
						auto scaled = webrtc::I420Buffer::Create(aw, ah);
						scaled->CropAndScaleFrom(*full, cx, cy, cw, ch);
						buf = scaled;
					}

					OnFrame(webrtc::VideoFrame::Builder()
					            .set_video_frame_buffer(buf)
					            .set_timestamp_us(us)
					            .set_rotation(webrtc::kVideoRotation_0)
					            .build());
				}
			}

		public:
			explicit local_video(std::shared_ptr<html::capture_source> src) : m_src(std::move(src))
			{
				m_screen = m_src->kind() == html::capture_display;
				m_thread = std::thread(
					[this]
					{
						SetThreadDescription(GetCurrentThread(), L"WebRTC video source");
						pump();
					});
			}

			~local_video() override
			{
				m_stop = true;
				if(m_thread.joinable()) m_thread.join();
			}

			bool is_screencast() const override { return m_screen; }

			std::optional<bool> needs_denoising() const override { return false; }

			SourceState state() const override { return m_src->ended() ? kEnded : kLive; }

			bool remote() const override { return false; }
	};

	webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface> make_video_source(std::shared_ptr<html::capture_source> src)
	{
		return webrtc::make_ref_counted<local_video>(std::move(src));
	}

	class local_audio : public webrtc::Notifier<webrtc::AudioSourceInterface>
	{
			std::shared_ptr<html::capture_source> m_src;
			bool m_process = false;
			std::mutex m_lock;
			std::set<webrtc::AudioTrackSinkInterface*> m_sinks;
			std::thread m_thread;
			std::atomic<bool> m_stop{false};

			void pump()
			{
				std::shared_ptr<html::audio_capture_reader> reader;
				std::vector<float> f;
				std::vector<int16_t> s;
				std::vector<int16_t> out;

				while(!m_stop.load())
				{
					if(!reader)
					{
						reader = m_src->audio_reader();
						if(!reader)
						{
							if(m_src->ended()) break;
							std::this_thread::sleep_for(20ms);
							continue;
						}
					}

					int rate = reader->sample_rate();
					int ch = std::clamp(reader->channels(), 1, 8);
					int chunk = rate / 100;

					if(chunk <= 0 || reader->available() < size_t(chunk))
					{
						if(m_src->ended()) break;
						std::this_thread::sleep_for(3ms);
						continue;
					}

					f.resize(size_t(chunk) * ch);
					int n = reader->read(f.data(), chunk);
					if(n < chunk) continue;

					s.resize(f.size());
					for(size_t i = 0; i < f.size(); i++)
						s[i] = int16_t(std::lrint(std::clamp(f[i], -1.0f, 1.0f) * 32767.0f));

					const int16_t* data = s.data();
					int out_ch = ch;

					if(m_process)
					{
						if(auto apm = audio_processing())
						{
							// the processed sound is mono, as Chrome sends a processed microphone
							out.resize(size_t(chunk));
							apm->set_stream_delay_ms(k_stream_delay_ms);
							if(apm->ProcessStream(s.data(), webrtc::StreamConfig(rate, ch), webrtc::StreamConfig(rate, 1), out.data()) == 0)
							{
								data = out.data();
								out_ch = 1;
							}
						}
					}

					std::lock_guard<std::mutex> guard(m_lock);
					for(auto* sink : m_sinks)
						sink->OnData(data, 16, rate, size_t(out_ch), size_t(chunk));
				}
			}

		public:
			local_audio(std::shared_ptr<html::capture_source> src, bool process) : m_src(std::move(src)), m_process(process)
			{
				m_thread = std::thread(
					[this]
					{
						SetThreadDescription(GetCurrentThread(), L"WebRTC audio source");
						pump();
					});
			}

			~local_audio() override
			{
				m_stop = true;
				if(m_thread.joinable()) m_thread.join();
			}

			SourceState state() const override { return m_src->ended() ? kEnded : kLive; }

			bool remote() const override { return false; }

			void AddSink(webrtc::AudioTrackSinkInterface* sink) override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				m_sinks.insert(sink);
			}

			void RemoveSink(webrtc::AudioTrackSinkInterface* sink) override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				m_sinks.erase(sink);
			}
	};

	webrtc::scoped_refptr<webrtc::AudioSourceInterface> make_audio_source(std::shared_ptr<html::capture_source> src, bool process)
	{
		return webrtc::make_ref_counted<local_audio>(std::move(src), process);
	}

	class remote_video : public remote_track, public webrtc::VideoSinkInterface<webrtc::VideoFrame>
	{
			webrtc::scoped_refptr<webrtc::VideoTrackInterface> m_track;
			std::function<void(bool)> m_on_flow;
			mutable std::mutex m_lock;
			html::capture_frame m_frame;
			std::atomic<bool> m_ended{false};
			std::atomic<bool> m_flowing{false};
			double m_fps = 0;
			int64_t m_last_us = 0;

		public:
			remote_video(webrtc::scoped_refptr<webrtc::VideoTrackInterface> track, std::function<void(bool)> on_flow)
				: m_track(std::move(track)), m_on_flow(std::move(on_flow))
			{
			}

			void start() { m_track->AddOrUpdateSink(this, webrtc::VideoSinkWants()); }

			~remote_video() override { detach(); }

			void detach() override
			{
				if(m_ended.exchange(true)) return;
				m_track->RemoveSink(this);
			}

			void OnFrame(const webrtc::VideoFrame& frame) override
			{
				webrtc::scoped_refptr<webrtc::I420BufferInterface> i420 = frame.video_frame_buffer()->ToI420();
				if(!i420) return;
				int w = i420->width();
				int h = i420->height();

				webrtc::scoped_refptr<webrtc::I420BufferInterface> src = i420;
				if(frame.rotation() != webrtc::kVideoRotation_0) src = webrtc::I420Buffer::Rotate(*i420, frame.rotation());

				w = src->width();
				h = src->height();

				auto px = std::make_shared<std::vector<uint8_t>>(size_t(w) * size_t(h) * 4);
				libyuv::I420ToARGB(src->DataY(), src->StrideY(), src->DataU(), src->StrideU(), src->DataV(), src->StrideV(), px->data(),
				                   w * 4, w, h);

				int64_t now = webrtc::TimeMicros();
				{
					std::lock_guard<std::mutex> guard(m_lock);
					if(m_last_us)
					{
						double inst = 1e6 / double(std::max<int64_t>(1, now - m_last_us));
						m_fps = m_fps ? m_fps * 0.9 + inst * 0.1 : inst;
					}
					m_last_us = now;
					m_frame.width = w;
					m_frame.height = h;
					m_frame.pixels = std::move(px);
					m_frame.seq++;
				}

				if(!m_flowing.exchange(true) && m_on_flow) m_on_flow(true);
			}

			int kind() const override { return html::capture_video; }

			html::capture_settings settings() const override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				html::capture_settings s;
				s.device_id = m_track->id();
				s.label = "remote video";
				s.width = m_frame.width;
				s.height = m_frame.height;
				s.frame_rate = std::round(m_fps);

				return s;
			}

			bool ended() const override { return m_ended.load(); }

			html::capture_frame frame() const override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				return m_frame;
			}
	};

	std::shared_ptr<remote_track> make_remote_video(webrtc::scoped_refptr<webrtc::VideoTrackInterface> track,
	                                                std::function<void(bool)> on_flow)
	{
		auto r = std::make_shared<remote_video>(std::move(track), std::move(on_flow));
		r->start();
		return r;
	}

	// 48 kHz stereo floats, the newest second kept
	struct audio_ring
	{
			std::mutex lock;
			std::deque<float> samples;
			float peak = 0;
			static constexpr size_t cap = 48000 * 2;
	};

	class ring_reader : public html::audio_capture_reader
	{
			std::shared_ptr<audio_ring> m_ring;

		public:
			explicit ring_reader(std::shared_ptr<audio_ring> ring) : m_ring(std::move(ring)) {}

			int sample_rate() const override { return 48000; }

			int channels() const override { return 2; }

			size_t available() const override
			{
				std::lock_guard<std::mutex> guard(m_ring->lock);
				return m_ring->samples.size() / 2;
			}

			int read(float* out, int frames) override
			{
				std::lock_guard<std::mutex> guard(m_ring->lock);
				size_t n = std::min(size_t(std::max(frames, 0)), m_ring->samples.size() / 2);

				std::copy_n(m_ring->samples.begin(), n * 2, out);
				m_ring->samples.erase(m_ring->samples.begin(), m_ring->samples.begin() + ptrdiff_t(n * 2));
				return int(n);
			}
	};

	class remote_audio : public remote_track, public webrtc::AudioTrackSinkInterface
	{
			webrtc::scoped_refptr<webrtc::AudioTrackInterface> m_track;
			std::function<void(bool)> m_on_flow;
			std::mutex m_lock;
			std::vector<std::weak_ptr<audio_ring>> m_rings; // one per reader
			std::atomic<bool> m_ended{false};
			std::atomic<bool> m_flowing{false};
			std::atomic<float> m_level{0};
			std::vector<float> m_tmp;

		public:
			remote_audio(webrtc::scoped_refptr<webrtc::AudioTrackInterface> track, std::function<void(bool)> on_flow)
				: m_track(std::move(track)), m_on_flow(std::move(on_flow))
			{
			}

			void start() { m_track->AddSink(this); }

			~remote_audio() override { detach(); }

			void detach() override
			{
				if(m_ended.exchange(true)) return;
				m_track->RemoveSink(this);
			}

			void OnData(const void* data, int bits, int rate, size_t channels, size_t frames) override
			{
				if(bits != 16 || !channels || !frames || rate <= 0) return;
				const int16_t* s = static_cast<const int16_t*>(data);

				// to 48 kHz stereo; the mixer already gives 48 kHz, other rates take the nearest sample
				size_t out_frames = rate == 48000 ? frames : size_t(double(frames) * 48000.0 / rate);
				m_tmp.resize(out_frames * 2);

				float peak = 0;
				for(size_t i = 0; i < out_frames; i++)
				{
					size_t src = rate == 48000 ? i : std::min(frames - 1, size_t(double(i) * rate / 48000.0));
					float l = s[src * channels] / 32768.0f;
					float r = channels > 1 ? s[src * channels + 1] / 32768.0f : l;

					m_tmp[i * 2] = l;
					m_tmp[i * 2 + 1] = r;
					peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
				}

				m_level = peak;

				std::lock_guard<std::mutex> guard(m_lock);
				for(auto it = m_rings.begin(); it != m_rings.end();)
				{
					auto ring = it->lock();
					if(!ring)
					{
						it = m_rings.erase(it);
						continue;
					}

					std::lock_guard<std::mutex> g2(ring->lock);
					ring->samples.insert(ring->samples.end(), m_tmp.begin(), m_tmp.end());
					if(ring->samples.size() > audio_ring::cap)
						ring->samples.erase(ring->samples.begin(),
						                    ring->samples.begin() + ptrdiff_t(ring->samples.size() - audio_ring::cap));
					++it;
				}

				if(!m_flowing.exchange(true) && m_on_flow) m_on_flow(true);
			}

			int kind() const override { return html::capture_audio; }

			html::capture_settings settings() const override
			{
				html::capture_settings s;
				s.device_id = m_track->id();
				s.label = "remote audio";
				s.sample_rate = 48000;
				s.channels = 2;
				return s;
			}

			bool ended() const override { return m_ended.load(); }

			float level() const override { return m_level.load(); }

			std::shared_ptr<html::audio_capture_reader> audio_reader() override
			{
				auto ring = std::make_shared<audio_ring>();

				std::lock_guard<std::mutex> guard(m_lock);
				m_rings.push_back(ring);
				return std::make_shared<ring_reader>(ring);
			}
	};

	std::shared_ptr<remote_track> make_remote_audio(webrtc::scoped_refptr<webrtc::AudioTrackInterface> track,
	                                                std::function<void(bool)> on_flow)
	{
		auto r = std::make_shared<remote_audio>(std::move(track), std::move(on_flow));
		r->start();
		return r;
	}
} // namespace yurba::html::rtc
