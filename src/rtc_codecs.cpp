#include "rtc_codecs.h"

#include <algorithm>
#include <map>
#include <mutex>

#include "api/environment/environment.h"
#include "api/video/encoded_image.h"
#include "api/video/i420_buffer.h"
#include "api/video_codecs/h264_profile_level_id.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_decoder_factory_template.h"
#include "api/video_codecs/video_decoder_factory_template_dav1d_adapter.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp9_adapter.h"
#include "api/video_codecs/video_encoder_factory_template.h"
#include "api/video_codecs/video_encoder_factory_template_libaom_av1_adapter.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp9_adapter.h"
#include "media/base/media_constants.h"
#include "media/engine/simulcast_encoder_adapter.h"
#include "modules/video_coding/codecs/h264/include/h264.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/time_utils.h"
#include "third_party/libyuv/include/libyuv.h"

namespace yurba::html::rtc
{
	namespace
	{
		using webrtc::SdpVideoFormat;

		std::shared_ptr<html::video_codecs> g_codecs;

		// The H.264 profiles Chrome offers without a hardware encoder: constrained baseline, baseline and main, each
		// with packetization mode 1 and 0.
		std::vector<SdpVideoFormat> h264_formats(bool decoder)
		{
			std::vector<SdpVideoFormat> out;
			if(!g_codecs) return out;

			html::video_codec_config probe;
			probe.codec = "avc1.42e01f";
			probe.width = 640;
			probe.height = 480;
			if(!g_codecs->supported(probe, !decoder)) return out;

			const webrtc::H264Profile profiles[] = {webrtc::H264Profile::kProfileBaseline, webrtc::H264Profile::kProfileConstrainedBaseline,
			                                        webrtc::H264Profile::kProfileMain};
			for(auto p : profiles)
			{
				out.push_back(webrtc::CreateH264Format(p, webrtc::H264Level::kLevel3_1, "1"));
				out.push_back(webrtc::CreateH264Format(p, webrtc::H264Level::kLevel3_1, "0"));
			}

			return out;
		}

		std::string avc_codec_string(const SdpVideoFormat& format)
		{
			auto it = format.parameters.find("profile-level-id");
			std::string id = it == format.parameters.end() ? "42e01f" : it->second;
			return "avc1." + id;
		}

		class mf_h264_encoder : public webrtc::VideoEncoder
		{
				SdpVideoFormat m_format;
				std::unique_ptr<html::video_encoder> m_enc;
				webrtc::EncodedImageCallback* m_callback = nullptr;
				int m_width = 0;
				int m_height = 0;
				uint32_t m_bitrate = 0;
				uint32_t m_made_bitrate = 0;
				double m_fps = 30;
				bool m_key = true;
				std::vector<uint8_t> m_bgra;

				// the encoder's least
				uint32_t wanted_bitrate() const { return std::max<uint32_t>(m_bitrate, 100000); }

				bool make()
				{
					html::video_codec_config c;
					c.codec = avc_codec_string(m_format);
					c.width = m_width;
					c.height = m_height;
					c.bitrate = wanted_bitrate();
					c.framerate = m_fps;
					c.realtime = true;

					std::string error;
					m_enc = g_codecs ? g_codecs->create_encoder(c, error) : nullptr;

					m_made_bitrate = c.bitrate;
					m_key = true;
					return m_enc != nullptr;
				}

			public:
				explicit mf_h264_encoder(SdpVideoFormat format) : m_format(std::move(format)) {}

				int InitEncode(const webrtc::VideoCodec* settings, const Settings&) override
				{
					if(!settings || settings->width < 2 || settings->height < 2) return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;

					m_width = settings->width;
					m_height = settings->height;
					m_bitrate = settings->startBitrate * 1000;
					m_fps = settings->maxFramerate ? settings->maxFramerate : 30;

					return make() ? WEBRTC_VIDEO_CODEC_OK : WEBRTC_VIDEO_CODEC_ERROR;
				}

				int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* callback) override
				{
					m_callback = callback;
					return WEBRTC_VIDEO_CODEC_OK;
				}

				int32_t Release() override
				{
					m_enc.reset();
					return WEBRTC_VIDEO_CODEC_OK;
				}

				int32_t Encode(const webrtc::VideoFrame& frame, const std::vector<webrtc::VideoFrameType>* types) override
				{
					if(!m_callback) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;

					// the Media Foundation encoder has no bitrate change: a new one when the target moved a lot
					const uint32_t wanted = wanted_bitrate();
					if(m_bitrate && (wanted > m_made_bitrate * 3 / 2 || wanted < m_made_bitrate * 2 / 3)) make();
					if(!m_enc) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;

					bool key = m_key;
					if(types)
						for(auto t : *types)
							if(t == webrtc::VideoFrameType::kVideoFrameKey) key = true;

					auto i420 = frame.video_frame_buffer()->ToI420();
					if(!i420) return WEBRTC_VIDEO_CODEC_ERROR;

					// Media Foundation's H.264 encoder wants even sizes: an odd row or column is left out
					int w = i420->width() & ~1;
					int h = i420->height() & ~1;
					if(w < 2 || h < 2) return WEBRTC_VIDEO_CODEC_ERROR;

					auto px = std::make_shared<std::vector<uint8_t>>(size_t(w) * size_t(h) * 4);
					libyuv::I420ToARGB(i420->DataY(), i420->StrideY(), i420->DataU(), i420->StrideU(), i420->DataV(), i420->StrideV(),
					                   px->data(), w * 4, w, h);

					html::video_picture pic;
					pic.width = w;
					pic.height = h;
					pic.pixels = px;
					pic.timestamp = frame.timestamp_us();

					std::vector<html::video_chunk> out;
					std::string error;
					if(!m_enc->encode(pic, key, out, error)) return WEBRTC_VIDEO_CODEC_ERROR;
					m_key = false;

					for(auto& c : out)
					{
						webrtc::EncodedImage img;
						img.SetEncodedData(
							webrtc::EncodedImageBuffer::Create(reinterpret_cast<const uint8_t*>(c.data.data()), c.data.size()));

						img._encodedWidth = uint32_t(m_width);
						img._encodedHeight = uint32_t(m_height);
						img.SetRtpTimestamp(frame.rtp_timestamp());
						img.capture_time_ms_ = frame.render_time_ms();
						img._frameType = c.key ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta;

						webrtc::CodecSpecificInfo info;
						info.codecType = webrtc::kVideoCodecH264;
						info.codecSpecific.H264.packetization_mode =
							m_format.parameters.count("packetization-mode") && m_format.parameters.at("packetization-mode") == "0"
								? webrtc::H264PacketizationMode::SingleNalUnit
								: webrtc::H264PacketizationMode::NonInterleaved;
						info.codecSpecific.H264.temporal_idx = webrtc::kNoTemporalIdx;
						info.codecSpecific.H264.idr_frame = c.key;
						info.codecSpecific.H264.base_layer_sync = false;

						m_callback->OnEncodedImage(img, &info);
					}

					return WEBRTC_VIDEO_CODEC_OK;
				}

				void SetRates(const RateControlParameters& p) override
				{
					m_bitrate = p.bitrate.get_sum_bps();
					if(p.framerate_fps > 0) m_fps = p.framerate_fps;
				}

				EncoderInfo GetEncoderInfo() const override
				{
					EncoderInfo info;
					info.implementation_name = "MediaFoundationVideoEncodeAccelerator";
					info.scaling_settings = VideoEncoder::ScalingSettings::kOff;
					info.supports_native_handle = false;
					info.is_hardware_accelerated = false;
					info.supports_simulcast = false;
					info.preferred_pixel_formats = {webrtc::VideoFrameBuffer::Type::kI420};
					return info;
				}
		};

		class mf_h264_decoder : public webrtc::VideoDecoder
		{
				std::unique_ptr<html::video_decoder> m_dec;
				webrtc::DecodedImageCallback* m_callback = nullptr;

			public:
				bool Configure(const Settings&) override
				{
					html::video_codec_config c;
					c.codec = "avc1.640033";

					std::string error;
					m_dec = g_codecs ? g_codecs->create_decoder(c, error) : nullptr;
					return m_dec != nullptr;
				}

				int32_t Decode(const webrtc::EncodedImage& input, int64_t) override
				{
					if(!m_dec || !m_callback) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;

					html::video_chunk c;
					c.data.assign(reinterpret_cast<const char*>(input.data()), input.size());
					c.timestamp = int64_t(input.RtpTimestamp());
					c.key = input._frameType == webrtc::VideoFrameType::kVideoFrameKey;

					std::vector<html::video_picture> out;
					std::string error;
					if(!m_dec->decode(c, out, error)) return WEBRTC_VIDEO_CODEC_ERROR;

					for(auto& p : out)
					{
						if(!p.pixels || p.width < 2 || p.height < 2) continue;

						auto buf = webrtc::I420Buffer::Create(p.width, p.height);
						libyuv::ARGBToI420(p.pixels->data(), p.width * 4, buf->MutableDataY(), buf->StrideY(), buf->MutableDataU(),
						                   buf->StrideU(), buf->MutableDataV(), buf->StrideV(), p.width, p.height);

						webrtc::VideoFrame frame = webrtc::VideoFrame::Builder()
						                               .set_video_frame_buffer(buf)
						                               .set_rtp_timestamp(uint32_t(p.timestamp))
						                               .set_timestamp_us(webrtc::TimeMicros())
						                               .build();
						m_callback->Decoded(frame, std::nullopt, std::nullopt);
					}

					return WEBRTC_VIDEO_CODEC_OK;
				}

				int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback* callback) override
				{
					m_callback = callback;
					return WEBRTC_VIDEO_CODEC_OK;
				}

				int32_t Release() override
				{
					m_dec.reset();
					return WEBRTC_VIDEO_CODEC_OK;
				}

				DecoderInfo GetDecoderInfo() const override
				{
					DecoderInfo info;
					info.implementation_name = "MediaFoundationVideoDecoder";
					info.is_hardware_accelerated = false;
					return info;
				}

				const char* ImplementationName() const override { return "MediaFoundationVideoDecoder"; }
		};

		using vpx_av1_encoders =
			webrtc::VideoEncoderFactoryTemplate<webrtc::LibvpxVp8EncoderTemplateAdapter, webrtc::LibaomAv1EncoderTemplateAdapter,
		                                        webrtc::LibvpxVp9EncoderTemplateAdapter>;
		using vpx_av1_decoders =
			webrtc::VideoDecoderFactoryTemplate<webrtc::LibvpxVp8DecoderTemplateAdapter, webrtc::Dav1dDecoderTemplateAdapter,
		                                        webrtc::LibvpxVp9DecoderTemplateAdapter>;

		bool is_h264(const SdpVideoFormat& f)
		{
			return absl::EqualsIgnoreCase(f.name, webrtc::kH264CodecName);
		}

		// Chrome's order: VP8, H.264, AV1, VP9
		std::vector<SdpVideoFormat> ordered(std::vector<SdpVideoFormat> lib, std::vector<SdpVideoFormat> h264)
		{
			std::vector<SdpVideoFormat> out;

			for(auto& f : lib)
				if(absl::EqualsIgnoreCase(f.name, webrtc::kVp8CodecName)) out.push_back(f);
			for(auto& f : h264)
				out.push_back(f);
			for(auto& f : lib)
				if(absl::EqualsIgnoreCase(f.name, webrtc::kAv1CodecName)) out.push_back(f);
			for(auto& f : lib)
				if(absl::EqualsIgnoreCase(f.name, webrtc::kVp9CodecName)) out.push_back(f);

			return out;
		}

		class primary_encoders : public webrtc::VideoEncoderFactory
		{
				vpx_av1_encoders m_lib;

			public:
				std::vector<SdpVideoFormat> GetSupportedFormats() const override
				{
					return ordered(m_lib.GetSupportedFormats(), h264_formats(false));
				}

				CodecSupport QueryCodecSupport(const SdpVideoFormat& format, std::optional<std::string> mode) const override
				{
					if(is_h264(format)) return {.is_supported = !mode && !h264_formats(false).empty(), .is_power_efficient = false};
					return m_lib.QueryCodecSupport(format, mode);
				}

				std::unique_ptr<webrtc::VideoEncoder> Create(const webrtc::Environment& env, const SdpVideoFormat& format) override
				{
					if(is_h264(format)) return std::make_unique<mf_h264_encoder>(format);
					return m_lib.Create(env, format);
				}
		};

		// as libwebrtc's built-in factory: every encoder behind a simulcast adapter, which passes through without
		// simulcast
		class encoders : public webrtc::VideoEncoderFactory
		{
				std::unique_ptr<primary_encoders> m_primary = std::make_unique<primary_encoders>();

			public:
				std::vector<SdpVideoFormat> GetSupportedFormats() const override { return m_primary->GetSupportedFormats(); }

				CodecSupport QueryCodecSupport(const SdpVideoFormat& format, std::optional<std::string> mode) const override
				{
					return m_primary->QueryCodecSupport(format, mode);
				}

				std::unique_ptr<webrtc::VideoEncoder> Create(const webrtc::Environment& env, const SdpVideoFormat& format) override
				{
					if(!format.IsCodecInList(m_primary->GetSupportedFormats())) return nullptr;

					return std::make_unique<webrtc::SimulcastEncoderAdapter>(env, m_primary.get(), nullptr, format);
				}
		};

		// Chrome's receive order: VP8, VP9, H.264 baseline and main, AV1, H.264 high (decoded by FFmpeg there, by Media
		// Foundation here)
		std::vector<SdpVideoFormat> decoder_order(std::vector<SdpVideoFormat> lib)
		{
			std::vector<SdpVideoFormat> out;
			for(const char* name : {webrtc::kVp8CodecName, webrtc::kVp9CodecName})
				for(auto& f : lib)
					if(absl::EqualsIgnoreCase(f.name, name)) out.push_back(f);

			auto h264 = h264_formats(true);
			for(auto& f : h264)
				out.push_back(f);
			for(auto& f : lib)
				if(absl::EqualsIgnoreCase(f.name, webrtc::kAv1CodecName)) out.push_back(f);

			if(!h264.empty())
			{
				out.push_back(webrtc::CreateH264Format(webrtc::H264Profile::kProfileHigh, webrtc::H264Level::kLevel3_1, "1"));
				out.push_back(webrtc::CreateH264Format(webrtc::H264Profile::kProfileHigh, webrtc::H264Level::kLevel3_1, "0"));
			}

			return out;
		}

		class decoders : public webrtc::VideoDecoderFactory
		{
				vpx_av1_decoders m_lib;

			public:
				std::vector<SdpVideoFormat> GetSupportedFormats() const override { return decoder_order(m_lib.GetSupportedFormats()); }

				std::unique_ptr<webrtc::VideoDecoder> Create(const webrtc::Environment& env, const SdpVideoFormat& format) override
				{
					if(is_h264(format)) return std::make_unique<mf_h264_decoder>();
					return m_lib.Create(env, format);
				}
		};
	} // namespace

	void set_video_codecs(std::shared_ptr<html::video_codecs> codecs)
	{
		g_codecs = std::move(codecs);
	}

	std::unique_ptr<webrtc::VideoEncoderFactory> make_encoder_factory()
	{
		return std::make_unique<encoders>();
	}

	std::unique_ptr<webrtc::VideoDecoderFactory> make_decoder_factory()
	{
		return std::make_unique<decoders>();
	}
} // namespace yurba::html::rtc
