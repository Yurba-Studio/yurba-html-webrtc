#pragma once
#include <memory>

#include <yurba/html/media.h>

#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder_factory.h"

namespace yurba::html::rtc
{
	// H.264 goes through these (Media Foundation in the engine); without them H.264 isn't offered
	void set_video_codecs(std::shared_ptr<html::video_codecs> codecs);
	std::unique_ptr<webrtc::VideoEncoderFactory> make_encoder_factory();
	std::unique_ptr<webrtc::VideoDecoderFactory> make_decoder_factory();
} // namespace yurba::html::rtc
