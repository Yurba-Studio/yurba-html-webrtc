// Encoded transforms: see rtc_transform.h. A frame the page has not written back after a while (it dropped it, or it
// reads slower than the media comes) is dropped here, as in Chrome, where an unwritten frame is never sent.
#include "rtc_transform.h"

#include <cmath>
#include <vector>

#include "json.h"

#include "rtc_base/time_utils.h"

namespace yurba::html::rtc
{
	namespace
	{
		// frames older than this, or more than this many, are given up on
		constexpr int64_t k_wait_ms = 3000;
		constexpr size_t k_wait_max = 240;

		uint32_t rtp_timestamp(const webrtc::TransformableFrameInterface& f)
		{
			return std::visit([](auto t) { return t.value; }, f.GetRtpTimestampInfo());
		}
	} // namespace

	void frame_route::set_on(bool on)
	{
		std::lock_guard<std::mutex> guard(m_lock);
		m_on = on;
	}

	// RTCEncodedVideoFrameMetadata / RTCEncodedAudioFrameMetadata with Chrome's members in Chrome's order. Times are in
	// milliseconds before now ("...Ago"): the page turns them into its performance.now() timeline.
	std::string frame_route::describe(const webrtc::TransformableFrameInterface& f) const
	{
		std::string out;
		json::writer w(out);
		const int64_t now_us = webrtc::TimeMicros();

		auto ago = [&](webrtc::Timestamp t)
		{
			return double(now_us - t.us()) / 1000.0;
		};

		w.begin_object().kv("sender", m_sender).kv("kind", m_video ? "video" : "audio");
		if(m_video)
		{
			const auto& v = static_cast<const webrtc::TransformableVideoFrameInterface&>(f);
			w.kv("type", v.IsKeyFrame() ? "key" : f.GetData().empty() ? "empty" : "delta");
		}

		w.kv("timestamp", rtp_timestamp(f));
		w.obj("metadata");
		if(!m_video && m_sender)
			if(auto t = f.CaptureTime()) w.kv("captureTimeAgo", ago(*t));

		w.arr("contributingSources");
		if(m_video)
		{
			const auto& v = static_cast<const webrtc::TransformableVideoFrameInterface&>(f);
			for(uint32_t c : v.Metadata().GetCsrcs())
				w.num(c);
		}
		else
		{
			const auto& a = static_cast<const webrtc::TransformableAudioFrameInterface&>(f);
			for(uint32_t c : a.GetContributingSources())
				w.num(c);
		}
		w.end_array();

		w.kv("mimeType", f.GetMimeType());
		w.kv("payloadType", int(f.GetPayloadType()));
		if(!m_sender)
			if(auto t = f.ReceiveTime()) w.kv("receiveTimeAgo", ago(*t));

		w.kv("rtpTimestamp", rtp_timestamp(f));
		w.kv("synchronizationSource", f.GetSsrc());

		if(m_video)
		{
			const auto& v = static_cast<const webrtc::TransformableVideoFrameInterface&>(f);
			auto md = v.Metadata();
			if(auto id = md.GetFrameId())
			{
				w.arr("dependencies");
				for(int64_t d : md.GetFrameDependencies())
					w.num(double(d));
				w.end_array();
				w.kv("frameId", *id);
			}

			w.kv("height", int(md.GetHeight()));
			w.kv("spatialIndex", md.GetSpatialIndex());
			w.kv("temporalIndex", md.GetTemporalIndex());
			w.kv("width", int(md.GetWidth()));
		}
		else
		{
			const auto& a = static_cast<const webrtc::TransformableAudioFrameInterface&>(f);
			// -dBov to a linear level, as RTCRtpSynchronizationSource.audioLevel
			if(auto level = a.AudioLevel()) w.kv("audioLevel", std::pow(10.0, -double(*level) / 20.0));
			if(!m_sender)
				if(auto seq = a.SequenceNumber()) w.kv("sequenceNumber", int(*seq));
		}

		w.end_object();
		w.end_object();
		return out;
	}

	void frame_route::Transform(std::unique_ptr<webrtc::TransformableFrameInterface> frame)
	{
		uint64_t id = 0;
		std::string json;
		std::string data;
		std::vector<std::unique_ptr<webrtc::TransformableFrameInterface>> dropped;

		{
			std::lock_guard<std::mutex> guard(m_lock);
			if(m_detached) return;
			if(m_on)
			{
				const int64_t now = webrtc::TimeMillis();
				while(!m_waiting.empty() && (m_waiting.size() >= k_wait_max || now - m_waiting.begin()->second.since_ms > k_wait_ms))
				{
					dropped.push_back(std::move(m_waiting.begin()->second.frame));
					m_waiting.erase(m_waiting.begin());
				}

				id = m_next++;
				json = describe(*frame);
				auto bytes = frame->GetData();
				data.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
				m_waiting[id] = {std::move(frame), now};
			}
		}

		if(frame) return forward(std::move(frame)); // off: straight on
		m_post(id, std::move(json), std::move(data));
	}

	bool frame_route::write(uint64_t id, const std::string& data)
	{
		std::unique_ptr<webrtc::TransformableFrameInterface> frame;
		{
			std::lock_guard<std::mutex> guard(m_lock);
			auto it = m_waiting.find(id);
			if(it == m_waiting.end()) return false;
			frame = std::move(it->second.frame);
			m_waiting.erase(it);
		}

		frame->SetData(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
		forward(std::move(frame));
		return true;
	}

	void frame_route::forward(std::unique_ptr<webrtc::TransformableFrameInterface> frame)
	{
		webrtc::scoped_refptr<webrtc::TransformedFrameCallback> cb;
		{
			std::lock_guard<std::mutex> guard(m_lock);
			auto it = m_sinks.find(frame->GetSsrc());
			cb = it != m_sinks.end() ? it->second : m_default;
			if(!cb && !m_sinks.empty()) cb = m_sinks.begin()->second;
		}

		// the callbacks post to their own threads, so any thread may call them
		if(cb) cb->OnTransformedFrame(std::move(frame));
	}

	void frame_route::detach()
	{
		std::map<uint64_t, waiting> gone;
		std::lock_guard<std::mutex> guard(m_lock);
		m_detached = true;
		m_on = false;
		gone.swap(m_waiting);
	}

	void frame_route::RegisterTransformedFrameCallback(webrtc::scoped_refptr<webrtc::TransformedFrameCallback> cb)
	{
		std::lock_guard<std::mutex> guard(m_lock);
		m_default = std::move(cb);
	}

	void frame_route::RegisterTransformedFrameSinkCallback(webrtc::scoped_refptr<webrtc::TransformedFrameCallback> cb, uint32_t ssrc)
	{
		std::lock_guard<std::mutex> guard(m_lock);
		m_sinks[ssrc] = std::move(cb);
	}

	void frame_route::UnregisterTransformedFrameCallback()
	{
		std::lock_guard<std::mutex> guard(m_lock);
		m_default = nullptr;
	}

	void frame_route::UnregisterTransformedFrameSinkCallback(uint32_t ssrc)
	{
		std::lock_guard<std::mutex> guard(m_lock);
		m_sinks.erase(ssrc);
	}
} // namespace yurba::html::rtc
