// Encoded transforms (RTCRtpScriptTransform, createEncodedStreams): a frame transformer on one sender or receiver
// that hands each encoded frame to the page and sends on what the page writes back.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "api/frame_transformer_interface.h"
#include "api/scoped_refptr.h"

namespace yurba::html::rtc
{
	class frame_route : public webrtc::FrameTransformerInterface
	{
		public:
			// called on libwebrtc's encoder or receive threads for each frame while the route is on: the frame's id, its
			// properties as JSON ({"sender","kind","type","timestamp","metadata"}) and its payload
			using post_fn = std::function<void(uint64_t id, std::string&& json, std::string&& data)>;

			frame_route(bool sender, bool video, post_fn post) : m_sender(sender), m_video(video), m_post(std::move(post)) {}

			// on: frames go to the page; off: straight on, as without a transform
			void set_on(bool on);
			// the page's answer: the frame goes on with this payload. false: no such frame (already written or dropped)
			bool write(uint64_t id, const std::string& data);
			// the peer is closing: nothing is posted any more, waiting frames are dropped
			void detach();

			void Transform(std::unique_ptr<webrtc::TransformableFrameInterface> frame) override;
			void RegisterTransformedFrameCallback(webrtc::scoped_refptr<webrtc::TransformedFrameCallback> cb) override;
			void RegisterTransformedFrameSinkCallback(webrtc::scoped_refptr<webrtc::TransformedFrameCallback> cb, uint32_t ssrc) override;
			void UnregisterTransformedFrameCallback() override;
			void UnregisterTransformedFrameSinkCallback(uint32_t ssrc) override;

		private:
			struct waiting
			{
					std::unique_ptr<webrtc::TransformableFrameInterface> frame;
					int64_t since_ms = 0;
			};

			void forward(std::unique_ptr<webrtc::TransformableFrameInterface> frame);
			std::string describe(const webrtc::TransformableFrameInterface& frame) const;

			const bool m_sender;
			const bool m_video;
			post_fn m_post;
			std::mutex m_lock;
			bool m_on = false;
			bool m_detached = false;
			webrtc::scoped_refptr<webrtc::TransformedFrameCallback> m_default;
			std::map<uint32_t, webrtc::scoped_refptr<webrtc::TransformedFrameCallback>> m_sinks;
			std::map<uint64_t, waiting> m_waiting; // by id, oldest first
			uint64_t m_next = 1;
	};
} // namespace yurba::html::rtc
