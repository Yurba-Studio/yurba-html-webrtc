// One PeerConnectionFactory per process, with a signalling thread and one thread that is both worker and network thread, as in
// Chrome. The JSON results have the shape of Chrome's (Blink's conversion of the same libwebrtc objects): pages and bot checks
// read them.
#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <mutex>

#include <yurba/html/rtc.h>

#include "json.h"
#include "rtc_codecs.h"
#include "rtc_mdns.h"
#include "rtc_media.h"
#include "rtc_transform.h"

#include "api/audio/builtin_audio_processing_builder.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_modular_peer_connection_factory.h"
#include "api/enable_media.h"
#include "api/environment/environment_factory.h"
#include "api/jsep.h"
#include "api/peer_connection_interface.h"
#include "api/rtc_error.h"
#include "api/rtp_parameters.h"
#include "api/rtp_transceiver_interface.h"
#include "api/set_local_description_observer_interface.h"
#include "api/set_remote_description_observer_interface.h"
#include "api/stats/rtc_stats_collector_callback.h"
#include "api/stats/rtc_stats_report.h"
#include "p2p/base/basic_packet_socket_factory.h"
#include "p2p/base/ice_transport_internal.h"
#include "p2p/base/port_allocator.h"
#include "p2p/client/basic_port_allocator.h"
#include "rtc_base/network.h"
#include "rtc_base/physical_socket_server.h"
#include "rtc_base/rtc_certificate.h"
#include "rtc_base/rtc_certificate_generator.h"
#include "rtc_base/ssl_fingerprint.h"
#include "rtc_base/ssl_identity.h"
#include "rtc_base/thread.h"
#include "rtc_base/logging.h"
#include "rtc_base/time_utils.h"
#include <yurba/html/codec.h>

namespace yurba::html::rtc
{
	using html::rtc_event;
	using json::writer;

	std::string error_json(const std::string& name, const std::string& message)
	{
		std::string out;
		writer w(out);
		w.begin_object().obj("error").kv("name", name).kv("message", message).end_object().end_object();
		return out;
	}

	// RTCError -> the DOMException (or JS error) name Blink gives it
	const char* error_name(const webrtc::RTCError& e)
	{
		switch(e.type())
		{
		case webrtc::RTCErrorType::SYNTAX_ERROR:
			return "SyntaxError";
		case webrtc::RTCErrorType::INVALID_MODIFICATION:
			return "InvalidModificationError";
		case webrtc::RTCErrorType::NETWORK_ERROR:
			return "NetworkError";
		case webrtc::RTCErrorType::INVALID_STATE:
			return "InvalidStateError";
		case webrtc::RTCErrorType::INVALID_PARAMETER:
			return "InvalidAccessError";
		case webrtc::RTCErrorType::INVALID_RANGE:
			return "RangeError";
		case webrtc::RTCErrorType::OPERATION_ERROR_WITH_DATA:
			return "RTCError";
		default:
			return "OperationError";
		}
	}

	std::string error_json(const webrtc::RTCError& e)
	{
		return error_json(error_name(e), std::string(e.message()));
	}

	const char* direction_name(webrtc::RtpTransceiverDirection d)
	{
		switch(d)
		{
		case webrtc::RtpTransceiverDirection::kSendRecv:
			return "sendrecv";
		case webrtc::RtpTransceiverDirection::kSendOnly:
			return "sendonly";
		case webrtc::RtpTransceiverDirection::kRecvOnly:
			return "recvonly";
		case webrtc::RtpTransceiverDirection::kInactive:
			return "inactive";
		case webrtc::RtpTransceiverDirection::kStopped:
			return "stopped";
		}
		return "inactive";
	}

	bool direction_of(const std::string& s, webrtc::RtpTransceiverDirection& d)
	{
		if(s == "sendrecv")
			d = webrtc::RtpTransceiverDirection::kSendRecv;
		else if(s == "sendonly")
			d = webrtc::RtpTransceiverDirection::kSendOnly;
		else if(s == "recvonly")
			d = webrtc::RtpTransceiverDirection::kRecvOnly;
		else if(s == "inactive")
			d = webrtc::RtpTransceiverDirection::kInactive;
		else if(s == "stopped")
			d = webrtc::RtpTransceiverDirection::kStopped;
		else
			return false;
		return true;
	}

	const char* priority_name(double bitrate_priority)
	{
		if(bitrate_priority <= 0.5 * webrtc::kDefaultBitratePriority) return "very-low";
		if(bitrate_priority <= webrtc::kDefaultBitratePriority) return "low";
		if(bitrate_priority <= 2 * webrtc::kDefaultBitratePriority) return "medium";
		return "high";
	}

	double priority_value(const std::string& s)
	{
		if(s == "very-low") return 0.5 * webrtc::kDefaultBitratePriority;
		if(s == "medium") return 2 * webrtc::kDefaultBitratePriority;
		if(s == "high") return 4 * webrtc::kDefaultBitratePriority;
		return webrtc::kDefaultBitratePriority;
	}

	const char* network_priority_name(webrtc::Priority p)
	{
		switch(p)
		{
		case webrtc::Priority::kVeryLow:
			return "very-low";
		case webrtc::Priority::kLow:
			return "low";
		case webrtc::Priority::kMedium:
			return "medium";
		case webrtc::Priority::kHigh:
			return "high";
		}
		return "low";
	}

	webrtc::Priority network_priority_value(const std::string& s)
	{
		if(s == "very-low") return webrtc::Priority::kVeryLow;
		if(s == "medium") return webrtc::Priority::kMedium;
		if(s == "high") return webrtc::Priority::kHigh;
		return webrtc::Priority::kLow;
	}

	std::string kind_name(webrtc::MediaType t)
	{
		return t == webrtc::MediaType::AUDIO ? "audio" : t == webrtc::MediaType::VIDEO ? "video" : "data";
	}

	std::string fmtp_line(const webrtc::CodecParameterMap& params)
	{
		std::string out;
		for(const auto& [k, v] : params)
		{
			if(!out.empty()) out += ';';
			// a value without a name: RED's list of payload types
			out += k.empty() ? v : k + "=" + v;
		}

		return out;
	}

	// RTCRtpCodec members in Blink's order: channels, clockRate, mimeType, sdpFmtpLine
	void write_codec(writer& w, const webrtc::RtpCodec& c)
	{
		if(c.kind == webrtc::MediaType::AUDIO && c.num_channels) w.kv("channels", *c.num_channels);
		if(c.clock_rate) w.kv("clockRate", *c.clock_rate);
		w.kv("mimeType", c.mime_type());

		std::string fmtp = fmtp_line(c.parameters);
		if(!fmtp.empty()) w.kv("sdpFmtpLine", fmtp);
	}

	void write_description(writer& w, const char* key, const webrtc::SessionDescriptionInterface* d)
	{
		w.key(key);
		if(!d)
		{
			w.null();
			return;
		}

		std::string sdp;
		d->ToString(&sdp);

		w.begin_object().kv("type", d->type()).kv("sdp", sdp).end_object();
	}

	void write_parameters(writer& w, const webrtc::RtpParameters& p, bool sender)
	{
		w.begin_object();
		w.arr("codecs");
		for(const auto& c : p.codecs)
		{
			w.begin_object();
			write_codec(w, c);
			w.kv("payloadType", c.payload_type);
			w.end_object();
		}
		w.end_array();

		w.arr("headerExtensions");
		for(const auto& e : p.header_extensions)
			w.begin_object().kv("encrypted", e.encrypt).kv("id", int(e.id)).kv("uri", e.uri).end_object();
		w.end_array();

		w.obj("rtcp");
		if(sender) w.kv("cname", p.rtcp.cname);
		w.kv("reducedSize", p.rtcp.reduced_size);
		w.end_object();

		w.arr("encodings");
		for(const auto& e : p.encodings)
		{
			w.begin_object();
			if(!sender)
			{
				w.end_object();
				continue;
			}

			if(!e.rid.empty()) w.kv("rid", e.rid);
			w.kv("active", e.active);
			w.kv("adaptivePtime", e.adaptive_ptime);

			if(e.codec)
			{
				w.obj("codec");
				write_codec(w, *e.codec);
				w.end_object();
			}

			if(e.max_bitrate_bps) w.kv("maxBitrate", *e.max_bitrate_bps);
			if(e.max_framerate) w.kv("maxFramerate", *e.max_framerate);

			w.kv("networkPriority", network_priority_name(e.network_priority));
			w.kv("priority", priority_name(e.bitrate_priority));
			if(e.scalability_mode) w.kv("scalabilityMode", *e.scalability_mode);
			if(e.scale_resolution_down_by) w.kv("scaleResolutionDownBy", *e.scale_resolution_down_by);
			w.end_object();
		}
		w.end_array();

		if(sender)
		{
			w.kv("transactionId", p.transaction_id);
			if(p.degradation_preference)
			{
				const char* d = "balanced";
				switch(*p.degradation_preference)
				{
				case webrtc::DegradationPreference::MAINTAIN_FRAMERATE:
					d = "maintain-framerate";
					break;
				case webrtc::DegradationPreference::MAINTAIN_RESOLUTION:
					d = "maintain-resolution";
					break;
				default:
					break;
				}

				w.kv("degradationPreference", d);
			}
		}
		w.end_object();
	}

	// the audio processing module the factory builds, kept for the microphones (rtc_media)
	class apm_builder : public webrtc::AudioProcessingBuilderInterface
	{
		public:
			webrtc::scoped_refptr<webrtc::AudioProcessing> Build(const webrtc::Environment& env) override
			{
				webrtc::AudioProcessing::Config c;
				c.echo_canceller.enabled = true;
				c.noise_suppression.enabled = true;
				c.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh;
				c.gain_controller2.enabled = true;
				c.gain_controller2.adaptive_digital.enabled = true;
				c.high_pass_filter.enabled = true;

				auto apm = webrtc::BuiltinAudioProcessingBuilder(c).Build(env);
				set_audio_processing(apm);
				return apm;
			}
	};

	// a network list that hides host addresses behind mDNS names
	class private_networks : public webrtc::BasicNetworkManager
	{
			std::unique_ptr<webrtc::MdnsResponderInterface> m_mdns = make_mdns_responder();

		public:
			using BasicNetworkManager::BasicNetworkManager;

			webrtc::MdnsResponderInterface* GetMdnsResponder() const override { return m_mdns.get(); }
	};

	// The network thread's sockets, whose input can be held back for a while: see peer::hold_input. While held the
	// thread still runs its tasks (calls from the signalling thread, timers) and still sends; it reads no socket.
	class holding_sockets : public webrtc::PhysicalSocketServer
	{
			std::mutex m_lock;
			int m_holds = 0;
			std::chrono::steady_clock::time_point m_until;

		public:
			// the longest input is held back, whatever happens to the operation that asked
			static constexpr std::chrono::milliseconds limit{50};

			void hold()
			{
				std::lock_guard<std::mutex> guard(m_lock);
				if(m_holds++ == 0) m_until = std::chrono::steady_clock::now() + limit;
			}

			void release()
			{
				{
					std::lock_guard<std::mutex> guard(m_lock);
					if(m_holds == 0 || --m_holds > 0) return;
				}

				WakeUp();
			}

			bool Wait(webrtc::TimeDelta max_wait, bool process_io) override
			{
				if(process_io)
				{
					std::lock_guard<std::mutex> guard(m_lock);
					auto now = std::chrono::steady_clock::now();
					if(m_holds > 0 && now < m_until)
					{
						auto left =
							webrtc::TimeDelta::Micros(std::chrono::duration_cast<std::chrono::microseconds>(m_until - now).count() + 1);
						if(max_wait.IsPlusInfinity() || left < max_wait) max_wait = left;
						process_io = false;
					}
				}

				return webrtc::PhysicalSocketServer::Wait(max_wait, process_io);
			}
	};

	struct factory
	{
			std::unique_ptr<webrtc::Thread> network;
			std::unique_ptr<webrtc::Thread> signaling;
			holding_sockets* sockets_held = nullptr; // the network thread's
			webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> pcf;
			std::unique_ptr<webrtc::BasicNetworkManager> exposed;
			std::unique_ptr<webrtc::BasicNetworkManager> hidden;
			std::unique_ptr<webrtc::BasicPacketSocketFactory> sockets;
			std::mutex certs_lock;
			std::map<int, webrtc::scoped_refptr<webrtc::RTCCertificate>> certs;
			int next_cert = 1;

			bool start()
			{
				// One thread is both the network and the worker thread, as in Chrome ("WebRTC_W_and_N"): the order of
				// packets and media setup then matches Chrome's. With a network thread of its own, a call between two
				// connections of one page came up (ICE, DTLS) in the middle of setRemoteDescription, before the video
				// stream was made, which then started at half the start bitrate and at 320x240.
				auto held = std::make_unique<holding_sockets>();
				sockets_held = held.get();
				network = std::make_unique<webrtc::Thread>(std::move(held));
				signaling = webrtc::Thread::Create();
				network->SetName("WebRTC worker and network", nullptr);
				signaling->SetName("WebRTC signaling", nullptr);

				if(!network->Start() || !signaling->Start()) return false;

				webrtc::Environment env = webrtc::CreateEnvironment();
				network->BlockingCall(
					[&]
					{
						sockets = std::make_unique<webrtc::BasicPacketSocketFactory>(network->socketserver());
						exposed = std::make_unique<webrtc::BasicNetworkManager>(env, network->socketserver());
						hidden = std::make_unique<private_networks>(env, network->socketserver());
					});

				webrtc::PeerConnectionFactoryDependencies deps;
				deps.network_thread = network.get();
				deps.worker_thread = network.get();
				deps.signaling_thread = signaling.get();

				deps.adm = make_audio_device();
				deps.audio_encoder_factory = webrtc::CreateBuiltinAudioEncoderFactory();
				deps.audio_decoder_factory = webrtc::CreateBuiltinAudioDecoderFactory();
				deps.audio_processing_builder = std::make_unique<apm_builder>();
				deps.video_encoder_factory = make_encoder_factory();
				deps.video_decoder_factory = make_decoder_factory();
				webrtc::EnableMedia(deps);

				pcf = webrtc::CreateModularPeerConnectionFactory(std::move(deps));
				return pcf != nullptr;
			}
	};

	factory* g_factory = nullptr;
	std::mutex g_factory_lock;

	factory* the_factory()
	{
		std::lock_guard<std::mutex> guard(g_factory_lock);

		if(!g_factory)
		{
			auto f = std::make_unique<factory>();
			if(!f->start()) return nullptr;
			g_factory = f.release(); // lives as long as the process: libwebrtc's threads can't be stopped safely at exit
		}

		return g_factory;
	}

	// set when YURBA_RTC_LOG is on: operations and snapshots log their times
	static std::atomic<bool> g_timing{false};

	class peer : public html::rtc_peer, public webrtc::PeerConnectionObserver, public std::enable_shared_from_this<peer>
	{
			struct channel;

			factory* m_f;
			webrtc::scoped_refptr<webrtc::PeerConnectionInterface> m_pc;
			std::mutex m_obs_lock;
			// YURBA_RTC_LOG: each operation's time from call() to its answer, and each snapshot's time and size
			std::mutex m_time_lock;
			std::map<int, std::pair<std::string, std::chrono::steady_clock::time_point>> m_started;
			// setLocalDescription and setRemoteDescription operations holding the network thread's input (hold_input)
			std::set<int> m_holding;

			static double ms_since(std::chrono::steady_clock::time_point t)
			{
				return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
			}

			std::shared_ptr<html::rtc_observer> m_obs;
			std::atomic<bool> m_closed{false};

			std::mutex m_lock; // the maps below
			std::map<webrtc::RtpTransceiverInterface*, int> m_tr_ids;
			std::map<int, webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>> m_tr;
			int m_next_tr = 1;
			std::map<int, std::shared_ptr<remote_track>> m_remote;
			std::map<int, std::unique_ptr<channel>> m_channels;
			int m_next_channel = 1;
			// local tracks by the page's track key, so the same track added twice is one libwebrtc track
			std::map<std::string, webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface>> m_local;
			// encoded transforms by transceiver * 2 + (1 for the sender): installed on first use, then kept (off = frames
			// pass), since libwebrtc rebuilds a video send stream each time its transformer changes
			std::map<int, webrtc::scoped_refptr<frame_route>> m_routes;

			void post(rtc_event&& e)
			{
				std::shared_ptr<html::rtc_observer> obs;

				{
					std::lock_guard<std::mutex> guard(m_obs_lock);
					obs = m_obs;
				}

				if(obs) obs->rtc_notify(std::move(e));
			}

			void post(const char* type, std::string json = {}, int op = 0)
			{
				rtc_event e;
				e.type = type;
				e.json = std::move(json);
				e.op = op;
				post(std::move(e));
			}

			// data channels

			struct channel : webrtc::DataChannelObserver
			{
					peer* owner = nullptr;
					int handle = 0;
					webrtc::scoped_refptr<webrtc::DataChannelInterface> dc;
					uint64_t last_buffered = 0;

					void OnStateChange() override
					{
						std::string out;
						writer w(out);
						w.begin_object().kv("readyState", state_name(dc->state()));

						if(dc->id() >= 0)
							w.kv("id", dc->id());
						else
							w.key("id").null();

						webrtc::RTCError err = dc->error();
						if(!err.ok())
						{
							w.obj("error").kv("name", "OperationError").kv("message", std::string(err.message()));
							w.kv("errorDetail",
							     err.error_detail() == webrtc::RTCErrorDetailType::SCTP_FAILURE ? "sctp-failure" : "data-channel-failure");
							if(err.sctp_cause_code()) w.kv("sctpCauseCode", int(*err.sctp_cause_code()));
							w.end_object();
						}

						w.end_object();

						rtc_event e;
						e.type = "dcstate";
						e.channel = handle;
						e.json = std::move(out);
						owner->post(std::move(e));
					}

					void OnMessage(const webrtc::DataBuffer& buffer) override
					{
						rtc_event e;
						e.type = "dcmessage";
						e.channel = handle;
						e.binary = buffer.binary;
						e.data.assign(reinterpret_cast<const char*>(buffer.data.cdata()), buffer.data.size());

						owner->post(std::move(e));
					}

					void OnBufferedAmountChange(uint64_t) override
					{
						uint64_t now = dc->buffered_amount();

						if(now >= last_buffered && now)
						{
							last_buffered = now;
							return;
						}

						last_buffered = now;
						rtc_event e;
						e.type = "dcbuffered";
						e.channel = handle;
						e.number = double(now);

						owner->post(std::move(e));
					}

					static const char* state_name(webrtc::DataChannelInterface::DataState s)
					{
						switch(s)
						{
						case webrtc::DataChannelInterface::kConnecting:
							return "connecting";
						case webrtc::DataChannelInterface::kOpen:
							return "open";
						case webrtc::DataChannelInterface::kClosing:
							return "closing";
						default:
							return "closed";
						}
					}

					std::string properties() const
					{
						std::string out;
						writer w(out);
						w.begin_object().kv("label", dc->label()).kv("ordered", dc->ordered());

						if(auto v = dc->maxPacketLifeTime())
							w.kv("maxPacketLifeTime", *v);
						else
							w.key("maxPacketLifeTime").null();

						if(auto v = dc->maxRetransmitsOpt())
							w.kv("maxRetransmits", *v);
						else
							w.key("maxRetransmits").null();

						w.kv("protocol", dc->protocol()).kv("negotiated", dc->negotiated());
						if(dc->id() >= 0)
							w.kv("id", dc->id());
						else
							w.key("id").null();

						w.kv("readyState", state_name(dc->state()));

						const char* pr = "low";
						uint16_t pv = dc->priority().value();

						if(pv <= webrtc::PriorityValue(webrtc::Priority::kVeryLow).value())
							pr = "very-low";
						else if(pv <= webrtc::PriorityValue(webrtc::Priority::kLow).value())
							pr = "low";
						else if(pv <= webrtc::PriorityValue(webrtc::Priority::kMedium).value())
							pr = "medium";
						else
							pr = "high";

						w.kv("priority", pr);
						w.end_object();
						return out;
					}
			};

			int add_channel(webrtc::scoped_refptr<webrtc::DataChannelInterface> dc)
			{
				auto c = std::make_unique<channel>();
				c->owner = this;
				c->dc = dc;

				int handle;
				{
					std::lock_guard<std::mutex> guard(m_lock);
					handle = m_next_channel++;
					c->handle = handle;
					m_channels[handle] = std::move(c);
					m_channels[handle]->dc->RegisterObserver(m_channels[handle].get());
				}

				return handle;
			}

			channel* channel_of(int handle)
			{
				std::lock_guard<std::mutex> guard(m_lock);
				auto it = m_channels.find(handle);
				return it == m_channels.end() ? nullptr : it->second.get();
			}

			// transceivers

			int tr_id(const webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>& t)
			{
				std::lock_guard<std::mutex> guard(m_lock);
				auto it = m_tr_ids.find(t.get());
				if(it != m_tr_ids.end()) return it->second;

				int id = m_next_tr++;
				m_tr_ids[t.get()] = id;
				m_tr[id] = t;
				return id;
			}

			webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> tr_of(int id)
			{
				std::lock_guard<std::mutex> guard(m_lock);
				auto it = m_tr.find(id);
				return it == m_tr.end() ? nullptr : it->second;
			}

			void write_transceiver(writer& w, const webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>& t)
			{
				w.begin_object();
				w.kv("id", tr_id(t));
				w.kv("kind", kind_name(t->media_type()));

				if(auto mid = t->mid())
					w.kv("mid", *mid);
				else
					w.key("mid").null();

				w.kv("direction", direction_name(t->direction()));
				if(auto cur = t->current_direction())
					w.kv("currentDirection", direction_name(*cur));
				else
					w.key("currentDirection").null();

				w.kv("stopped", t->stopped()).kv("stopping", t->stopping());

				auto s = t->sender();
				w.obj("sender");
				if(auto track = s->track())
					w.kv("track", track->id());
				else
					w.key("track").null();

				w.arr("streams");
				for(const auto& id : s->stream_ids())
					w.str(id);
				w.end_array();

				w.kv("dtls", s->dtls_transport() != nullptr);
				w.end_object();

				auto r = t->receiver();
				w.obj("receiver");
				w.kv("track", r->track() ? r->track()->id() : std::string());

				w.arr("streams");
				for(const auto& id : r->stream_ids())
					w.str(id);
				w.end_array();

				w.kv("dtls", r->dtls_transport() != nullptr);
				w.end_object();

				w.end_object();
			}

			static const char* dtls_state_name(webrtc::DtlsTransportState s)
			{
				switch(s)
				{
				case webrtc::DtlsTransportState::kNew:
					return "new";
				case webrtc::DtlsTransportState::kConnecting:
					return "connecting";
				case webrtc::DtlsTransportState::kConnected:
					return "connected";
				case webrtc::DtlsTransportState::kClosed:
					return "closed";
				case webrtc::DtlsTransportState::kFailed:
					return "failed";
				default:
					return "new";
				}
			}

			static const char* ice_state_name(webrtc::IceTransportState s)
			{
				switch(s)
				{
				case webrtc::IceTransportState::kNew:
					return "new";
				case webrtc::IceTransportState::kChecking:
					return "checking";
				case webrtc::IceTransportState::kConnected:
					return "connected";
				case webrtc::IceTransportState::kCompleted:
					return "completed";
				case webrtc::IceTransportState::kFailed:
					return "failed";
				case webrtc::IceTransportState::kDisconnected:
					return "disconnected";
				case webrtc::IceTransportState::kClosed:
					return "closed";
				}
				return "new";
			}

			// the DTLS transport (one per bundle group): its state, its ICE transport and the remote certificates
			void write_dtls(writer& w, const webrtc::scoped_refptr<webrtc::DtlsTransportInterface>& t)
			{
				if(!t)
				{
					w.null();
					return;
				}

				auto info = t->Information();
				w.begin_object();
				w.kv("key", std::to_string(reinterpret_cast<uintptr_t>(t.get())));
				w.kv("state", dtls_state_name(info.state()));

				w.arr("remoteCertificates");
				if(info.remote_ssl_certificates())
				{
					for(size_t i = 0; i < info.remote_ssl_certificates()->GetSize(); i++)
					{
						webrtc::Buffer der;
						info.remote_ssl_certificates()->Get(i).ToDER(&der);
						w.str(html::codec::to_hex(std::string_view((const char*) der.data(), der.size())));
					}
				}
				w.end_array();

				auto ice = t->ice_transport();
				w.obj("ice");
				if(ice)
				{
					// the ICE transport belongs to the network thread
					bool have = false;
					webrtc::IceTransportState state = webrtc::IceTransportState::kNew;
					webrtc::IceGatheringState gathering = webrtc::kIceGatheringNew;
					webrtc::IceRole role = webrtc::ICEROLE_UNKNOWN;

					m_f->network->BlockingCall(
						[&]
						{
							if(auto* in = ice->internal())
							{
								have = true;
								state = in->GetIceTransportState();
								gathering = in->gathering_state();
								role = in->GetIceRole();
							}
						});

					if(have)
					{
						w.kv("state", ice_state_name(state));
						w.kv("gatheringState", gathering == webrtc::kIceGatheringComplete    ? "complete"
						                       : gathering == webrtc::kIceGatheringGathering ? "gathering"
						                                                                     : "new");
						w.kv("role", role == webrtc::ICEROLE_CONTROLLING  ? "controlling"
						             : role == webrtc::ICEROLE_CONTROLLED ? "controlled"
						                                                  : "unknown");
						w.kv("component", "rtp");
					}
				}

				w.end_object();
				w.end_object();
			}

			std::string state_json()
			{
				auto t0 = std::chrono::steady_clock::now();
				std::string out = state_json_now();

				if(g_timing) RTC_LOG(LS_INFO) << "yurba state " << ms_since(t0) << " ms, " << out.size() << " bytes";
				return out;
			}

			std::string state_json_now()
			{
				std::string out;
				writer w(out);
				w.begin_object();

				w.kv("signalingState", std::string(webrtc::PeerConnectionInterface::AsString(m_pc->signaling_state())));
				w.kv("iceGatheringState", std::string(webrtc::PeerConnectionInterface::AsString(m_pc->ice_gathering_state())));
				w.kv("iceConnectionState",
				     std::string(webrtc::PeerConnectionInterface::AsString(m_pc->standardized_ice_connection_state())));
				w.kv("connectionState", std::string(webrtc::PeerConnectionInterface::AsString(m_pc->peer_connection_state())));

				write_description(w, "currentLocalDescription", m_pc->current_local_description());
				write_description(w, "pendingLocalDescription", m_pc->pending_local_description());
				write_description(w, "currentRemoteDescription", m_pc->current_remote_description());
				write_description(w, "pendingRemoteDescription", m_pc->pending_remote_description());

				if(auto t = m_pc->can_trickle_ice_candidates())
					w.kv("canTrickleIceCandidates", *t);
				else
					w.key("canTrickleIceCandidates").null();

				w.arr("transceivers");
				for(const auto& t : m_pc->GetTransceivers())
					write_transceiver(w, t);
				w.end_array();

				w.obj("dtls");
				for(const auto& t : m_pc->GetTransceivers())
				{
					w.key(std::to_string(tr_id(t)));
					w.begin_object();
					w.key("sender");
					write_dtls(w, t->sender()->dtls_transport());
					w.key("receiver");
					write_dtls(w, t->receiver()->dtls_transport());
					w.end_object();
				}
				w.end_object();

				auto sctp = m_pc->GetSctpTransport();
				w.key("sctp");
				if(sctp)
				{
					auto info = sctp->Information();
					const char* st = "connecting";

					switch(info.state())
					{
					case webrtc::SctpTransportState::kConnected:
						st = "connected";
						break;
					case webrtc::SctpTransportState::kClosed:
						st = "closed";
						break;
					default:
						break;
					}

					w.begin_object().kv("state", st);
					if(info.MaxMessageSize())
						w.kv("maxMessageSize", *info.MaxMessageSize());
					else
						w.kv("maxMessageSize", 262144);

					if(info.MaxChannels())
						w.kv("maxChannels", *info.MaxChannels());
					else
						w.key("maxChannels").null();

					w.key("dtls");
					write_dtls(w, sctp->dtls_transport());
					w.end_object();
				}
				else
					w.null();

				w.end_object();
				return out;
			}

			void done(int op, const webrtc::RTCError& e, const std::string& extra_key = {}, const std::string& extra_json = {})
			{
				release_input(op);

				std::string out;
				writer w(out);
				w.begin_object().kv("ok", e.ok());
				if(!e.ok()) w.obj("error").kv("name", error_name(e)).kv("message", std::string(e.message())).end_object();
				if(!extra_key.empty()) w.key(extra_key).raw(extra_json);
				if(!m_closed.load()) w.key("state").raw(state_json());
				w.end_object();

				{
					std::lock_guard<std::mutex> guard(m_time_lock);
					auto it = m_started.find(op);
					if(it != m_started.end())
					{
						RTC_LOG(LS_INFO) << "yurba op " << it->second.first << " " << ms_since(it->second.second) << " ms";
						m_started.erase(it);
					}
				}

				post("done", std::move(out), op);
			}

			// Socket input waits while a description is applied (at most holding_sockets::limit). libwebrtc applies one in
			// stages: ICE and DTLS first, the media streams after. In Chrome the sockets are in another process, so a call
			// between two connections of one page cannot come up in between; here, over loopback on this process's own
			// thread, it did: the audio stream then started first, and the video stream that came after got half the start
			// bitrate and dropped to 320x240 (Chrome: 300 kbps and 640x480, the audio joining once the call is up).
			void hold_input(int op)
			{
				{
					std::lock_guard<std::mutex> guard(m_time_lock);
					if(!m_holding.insert(op).second) return;
				}

				m_f->sockets_held->hold();
			}

			void release_input(int op)
			{
				{
					std::lock_guard<std::mutex> guard(m_time_lock);
					if(!m_holding.erase(op)) return;
				}

				m_f->sockets_held->release();
			}

			void release_all_input()
			{
				std::set<int> ops;

				{
					std::lock_guard<std::mutex> guard(m_time_lock);
					ops.swap(m_holding);
				}

				for(size_t i = 0; i < ops.size(); i++)
					m_f->sockets_held->release();
			}

			void fail(int op, const std::string& name, const std::string& message)
			{
				release_input(op);

				std::string out;
				writer w(out);
				w.begin_object().kv("ok", false).obj("error").kv("name", name).kv("message", message).end_object().end_object();
				post("done", std::move(out), op);
			}

			// observers for the async operations

			class create_observer : public webrtc::CreateSessionDescriptionObserver
			{
					std::weak_ptr<peer> m_peer;
					int m_op;

				public:
					create_observer(std::weak_ptr<peer> p, int op) : m_peer(std::move(p)), m_op(op) {}

					void OnSuccess(webrtc::SessionDescriptionInterface* desc) override
					{
						std::unique_ptr<webrtc::SessionDescriptionInterface> owned(desc);

						auto p = m_peer.lock();
						if(!p) return;

						std::string sdp;
						std::string d;
						desc->ToString(&sdp);
						writer(d).begin_object().kv("type", desc->type()).kv("sdp", sdp).end_object();

						p->done(m_op, webrtc::RTCError::OK(), "description", d);
					}

					void OnFailure(webrtc::RTCError error) override
					{
						if(auto p = m_peer.lock()) p->done(m_op, error);
					}
			};

			class sld_observer : public webrtc::SetLocalDescriptionObserverInterface
			{
					std::weak_ptr<peer> m_peer;
					int m_op;

				public:
					sld_observer(std::weak_ptr<peer> p, int op) : m_peer(std::move(p)), m_op(op) {}

					void OnSetLocalDescriptionComplete(webrtc::RTCError error) override
					{
						if(auto p = m_peer.lock()) p->done(m_op, error);
					}
			};

			class srd_observer : public webrtc::SetRemoteDescriptionObserverInterface
			{
					std::weak_ptr<peer> m_peer;
					int m_op;

				public:
					srd_observer(std::weak_ptr<peer> p, int op) : m_peer(std::move(p)), m_op(op) {}

					void OnSetRemoteDescriptionComplete(webrtc::RTCError error) override
					{
						if(auto p = m_peer.lock()) p->done(m_op, error);
					}
			};

			class stats_observer : public webrtc::RTCStatsCollectorCallback
			{
					std::weak_ptr<peer> m_peer;
					int m_op;

				public:
					stats_observer(std::weak_ptr<peer> p, int op) : m_peer(std::move(p)), m_op(op) {}

					void OnStatsDelivered(const webrtc::scoped_refptr<const webrtc::RTCStatsReport>& report) override
					{
						auto p = m_peer.lock();
						if(!p) return;

						std::string out;
						writer(out).begin_object().kv("ok", true).key("stats").raw(report->ToJson()).end_object();
						p->post("done", std::move(out), m_op);
					}
			};

			static bool sdp_type_of(const std::string& s, webrtc::SdpType& t)
			{
				if(s == "offer")
					t = webrtc::SdpType::kOffer;
				else if(s == "pranswer")
					t = webrtc::SdpType::kPrAnswer;
				else if(s == "answer")
					t = webrtc::SdpType::kAnswer;
				else if(s == "rollback")
					t = webrtc::SdpType::kRollback;
				else
					return false;
				return true;
			}

			// the page's description: a parse failure answers as Blink does
			std::unique_ptr<webrtc::SessionDescriptionInterface> parse_description(const json::value& a, std::string& error)
			{
				webrtc::SdpType type;
				if(!sdp_type_of(a["type"].str(), type))
				{
					error = "Failed to parse SessionDescription.";
					return nullptr;
				}

				if(type == webrtc::SdpType::kRollback) return webrtc::CreateRollbackSessionDescription();

				webrtc::SdpParseError err;
				auto d = webrtc::CreateSessionDescription(type, a["sdp"].str(), &err);
				if(!d) error = "Failed to parse SessionDescription. " + err.line + " " + err.description;
				return d;
			}

			webrtc::RtpParameters apply_parameters(webrtc::RtpParameters p, const json::value& in, std::string& error)
			{
				p.transaction_id = in["transactionId"].str(p.transaction_id);
				const json::value& encs = in["encodings"];
				if(encs.is_array())
				{
					if(encs.items.size() != p.encodings.size())
					{
						error = "Read-only field modified in setParameters().";
						return p;
					}

					for(size_t i = 0; i < encs.items.size(); i++)
					{
						const auto& e = encs.items[i];
						auto& o = p.encodings[i];

						if(e.has("rid") && e["rid"].str() != o.rid)
						{
							error = "Read-only field modified in setParameters().";
							return p;
						}

						o.active = e["active"].flag(true);

						if(e.has("maxBitrate"))
							o.max_bitrate_bps = int(e["maxBitrate"].num());
						else
							o.max_bitrate_bps.reset();

						if(e.has("maxFramerate"))
							o.max_framerate = e["maxFramerate"].num();
						else
							o.max_framerate.reset();

						if(e.has("scaleResolutionDownBy")) o.scale_resolution_down_by = e["scaleResolutionDownBy"].num();
						if(e.has("scalabilityMode")) o.scalability_mode = e["scalabilityMode"].str();

						o.bitrate_priority = priority_value(e["priority"].str("low"));
						o.network_priority = network_priority_value(e["networkPriority"].str("low"));
						o.adaptive_ptime = e["adaptivePtime"].flag(false);

						if(e["codec"].is_object())
						{
							const auto& c = e["codec"];
							std::string mime = c["mimeType"].str();
							auto slash = mime.find('/');

							webrtc::RtpCodec codec;
							codec.kind = mime.compare(0, 5, "audio") == 0 ? webrtc::MediaType::AUDIO : webrtc::MediaType::VIDEO;
							codec.name = slash == std::string::npos ? mime : mime.substr(slash + 1);
							if(c.has("clockRate")) codec.clock_rate = int(c["clockRate"].num());
							if(c.has("channels")) codec.num_channels = int(c["channels"].num());

							std::string fmtp = c["sdpFmtpLine"].str();
							size_t start = 0;
							while(start < fmtp.size())
							{
								size_t end = fmtp.find(';', start);
								if(end == std::string::npos) end = fmtp.size();

								std::string kv = fmtp.substr(start, end - start);
								size_t eq = kv.find('=');
								if(eq != std::string::npos) codec.parameters[kv.substr(0, eq)] = kv.substr(eq + 1);
								start = end + 1;
							}

							o.codec = codec;
						}
						else
							o.codec.reset();
					}
				}

				std::string deg = in["degradationPreference"].str();
				if(deg == "maintain-framerate")
					p.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE;
				else if(deg == "maintain-resolution")
					p.degradation_preference = webrtc::DegradationPreference::MAINTAIN_RESOLUTION;
				else if(deg == "balanced")
					p.degradation_preference = webrtc::DegradationPreference::BALANCED;

				return p;
			}

			webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface> local_track(const std::string& key, const std::string& kind,
			                                                                     std::shared_ptr<html::capture_source> src, bool process)
			{
				if(!src) return nullptr;

				std::lock_guard<std::mutex> guard(m_lock);
				auto it = m_local.find(key);
				if(it != m_local.end()) return it->second;

				webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface> t;
				if(kind == "video")
					t = m_f->pcf->CreateVideoTrack(make_video_source(src), key);
				else
					t = m_f->pcf->CreateAudioTrack(key, make_audio_source(src, process).get());

				m_local[key] = t;
				return t;
			}

			// MediaStreamTrack.contentHint: "detail" and "text" keep the size and drop frames when short of bits or CPU,
			// "motion" keeps the frame rate (Chrome passes it the same way)
			static void apply_hint(webrtc::MediaStreamTrackInterface* t, const std::string& hint)
			{
				if(!t || t->kind() != webrtc::MediaStreamTrackInterface::kVideoKind) return;

				auto* v = static_cast<webrtc::VideoTrackInterface*>(t);
				v->set_content_hint(hint == "motion"   ? webrtc::VideoTrackInterface::ContentHint::kFluid
				                    : hint == "detail" ? webrtc::VideoTrackInterface::ContentHint::kDetailed
				                    : hint == "text"   ? webrtc::VideoTrackInterface::ContentHint::kText
				                                       : webrtc::VideoTrackInterface::ContentHint::kNone);
			}

			std::string transceiver_result(const webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>& t)
			{
				std::string out;
				writer(out).begin_object().kv("transceiver", tr_id(t)).end_object();
				return out;
			}

			std::vector<webrtc::RtpEncodingParameters> encodings_of(const json::value& list)
			{
				std::vector<webrtc::RtpEncodingParameters> out;
				if(!list.is_array()) return out;

				for(const auto& e : list.items)
				{
					webrtc::RtpEncodingParameters p;
					p.rid = e["rid"].str();
					p.active = e["active"].flag(true);

					if(e.has("maxBitrate")) p.max_bitrate_bps = int(e["maxBitrate"].num());
					if(e.has("maxFramerate")) p.max_framerate = e["maxFramerate"].num();
					if(e.has("scaleResolutionDownBy")) p.scale_resolution_down_by = e["scaleResolutionDownBy"].num();
					if(e.has("scalabilityMode")) p.scalability_mode = e["scalabilityMode"].str();

					p.bitrate_priority = priority_value(e["priority"].str("low"));
					p.network_priority = network_priority_value(e["networkPriority"].str("low"));

					out.push_back(p);
				}

				return out;
			}

			static std::vector<std::string> strings(const json::value& list)
			{
				std::vector<std::string> out;

				if(list.is_array())
					for(const auto& s : list.items)
						if(s.is_string()) out.push_back(s.s);

				return out;
			}

			webrtc::scoped_refptr<frame_route> route_of(const webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>& t, int id,
			                                            bool sender)
			{
				{
					std::lock_guard<std::mutex> guard(m_lock);
					auto it = m_routes.find(id * 2 + sender);
					if(it != m_routes.end()) return it->second;
				}

				std::weak_ptr<peer> self = weak_from_this();
				auto route =
					webrtc::make_ref_counted<frame_route>(sender, t->media_type() == webrtc::MediaType::VIDEO,
				                                          [self, id, sender](uint64_t frame, std::string&& json, std::string&& data)
				                                          {
															  auto p = self.lock();
															  if(!p || p->m_closed.load()) return;

															  rtc_event e;
															  e.type = "frame";
															  e.op = sender ? 1 : 0;
															  e.channel = id;
															  e.number = double(frame);
															  e.binary = true;
															  e.json = std::move(json);
															  e.data = std::move(data);

															  p->post(std::move(e));
														  });

				{
					std::lock_guard<std::mutex> guard(m_lock);
					m_routes[id * 2 + sender] = route;
				}

				if(sender)
					t->sender()->SetFrameTransformer(route);
				else
					t->receiver()->SetFrameTransformer(route);

				return route;
			}

		public:
			peer(factory* f, std::shared_ptr<html::rtc_observer> obs) : m_f(f), m_obs(std::move(obs)) {}

			~peer() override { close(); }

			bool open(const webrtc::PeerConnectionInterface::RTCConfiguration& config, bool expose, std::string& name, std::string& message)
			{
				webrtc::PeerConnectionDependencies deps(this);
				webrtc::Environment env = webrtc::CreateEnvironment();

				auto allocator =
					std::make_unique<webrtc::BasicPortAllocator>(env, expose ? m_f->exposed.get() : m_f->hidden.get(), m_f->sockets.get());
				allocator->set_flags(allocator->flags() | webrtc::PORTALLOCATOR_ENABLE_SHARED_SOCKET | webrtc::PORTALLOCATOR_ENABLE_IPV6 |
				                     webrtc::PORTALLOCATOR_ENABLE_IPV6_ON_WIFI);
				deps.allocator = std::move(allocator);
				deps.async_dns_resolver_factory = make_resolver_factory();

				auto r = m_f->pcf->CreatePeerConnectionOrError(config, std::move(deps));
				if(!r.ok())
				{
					name = error_name(r.error());
					message = r.error().message();
					return false;
				}

				m_pc = r.MoveValue();
				return true;
			}

			// PeerConnectionObserver, on the signalling thread

			// The snapshot is taken in a task of its own, after the operation that changed the state. libwebrtc calls
			// OnSignalingChange in the middle of setRemoteDescription, before the media streams exist; a snapshot there
			// (with its calls to the network thread) let a call between two connections of one page come up meanwhile,
			// and the video then started at half the start bitrate and at 320x240 (Chrome: 300 kbps, 640x480). The
			// operation's own answer carries a snapshot too, so its events still come before its promise settles.
			void post_state()
			{
				std::weak_ptr<peer> self = weak_from_this();

				m_f->signaling->PostTask(
					[self]
					{
						auto p = self.lock();
						if(p && !p->m_closed.load()) p->post("state", p->state_json());
					});
			}

			void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState) override { post_state(); }

			void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState) override { post_state(); }

			void OnStandardizedIceConnectionChange(webrtc::PeerConnectionInterface::IceConnectionState) override { post_state(); }

			void OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState) override { post_state(); }

			void OnIceConnectionChange(webrtc::PeerConnectionInterface::IceConnectionState) override {}

			void OnNegotiationNeededEvent(uint32_t id) override
			{
				rtc_event e;
				e.type = "negotiationneeded";
				e.number = id;
				post(std::move(e));
			}

			void OnIceCandidate(const webrtc::IceCandidate* c) override
			{
				std::string out;
				writer w(out);
				w.begin_object().kv("candidate", c->ToString()).kv("sdpMid", c->sdp_mid()).kv("sdpMLineIndex", c->sdp_mline_index());
				w.kv("usernameFragment", c->candidate().username()).kv("url", c->server_url());

				// the local description now lists the candidate: sent along (this is the signaling thread, where reading
				// it is direct) so the page needn't ask for a whole snapshot from its own thread
				write_description(w, "currentLocalDescription", m_pc->current_local_description());
				write_description(w, "pendingLocalDescription", m_pc->pending_local_description());
				w.end_object();

				post("candidate", std::move(out));
			}

			void OnIceCandidateError(const std::string& address, int port, const std::string& url, int error_code,
			                         const std::string& error_text) override
			{
				std::string out;
				writer(out)
					.begin_object()
					.kv("address", address)
					.kv("port", port)
					.kv("url", url)
					.kv("errorCode", error_code)
					.kv("errorText", error_text)
					.end_object();
				post("candidateerror", std::move(out));
			}

			void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface> dc) override
			{
				int handle = add_channel(dc);

				rtc_event e;
				e.type = "datachannel";
				e.channel = handle;
				e.json = channel_of(handle)->properties();
				post(std::move(e));
			}

			void OnTrack(webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) override
			{
				std::string out;
				writer w(out);
				w.begin_object().kv("transceiver", tr_id(t)).arr("streams");
				for(const auto& id : t->receiver()->stream_ids())
					w.str(id);
				w.end_array().key("state").raw(state_json()).end_object();

				post("track", std::move(out));
			}

			void OnRemoveTrack(webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver) override
			{
				int id = 0;

				for(const auto& t : m_pc->GetTransceivers())
					if(t->receiver() == receiver) id = tr_id(t);

				std::string out;
				writer(out).begin_object().kv("transceiver", id).end_object();
				post("removetrack", std::move(out));
			}

			// rtc_peer

			void call(int op, const std::string& method, const std::string& text) override
			{
				if(m_closed.load() || !m_pc) return fail(op, "InvalidStateError", "The RTCPeerConnection's signalingState is 'closed'.");

				if(g_timing)
				{
					std::lock_guard<std::mutex> guard(m_time_lock);
					m_started[op] = {method, std::chrono::steady_clock::now()};
				}

				json::value a = json::parse(text);
				std::weak_ptr<peer> self = weak_from_this();

				if(method == "setLocalDescription" || method == "setRemoteDescription") hold_input(op);

				if(method == "createOffer" || method == "createAnswer")
				{
					webrtc::PeerConnectionInterface::RTCOfferAnswerOptions o;
					o.ice_restart = a["iceRestart"].flag(false);
					o.voice_activity_detection = a["voiceActivityDetection"].flag(true);
					if(a.has("offerToReceiveAudio")) o.offer_to_receive_audio = int(a["offerToReceiveAudio"].num());
					if(a.has("offerToReceiveVideo")) o.offer_to_receive_video = int(a["offerToReceiveVideo"].num());

					auto obs = webrtc::make_ref_counted<create_observer>(self, op);
					if(method == "createOffer")
						m_pc->CreateOffer(obs.get(), o);
					else
						m_pc->CreateAnswer(obs.get(), o);

					return;
				}

				if(method == "setLocalDescription")
				{
					auto obs = webrtc::make_ref_counted<sld_observer>(self, op);
					if(!a.has("type"))
					{
						m_pc->SetLocalDescription(obs);
						return;
					}

					std::string error;
					auto d = parse_description(a, error);
					if(!d) return fail(op, "OperationError", error);

					m_pc->SetLocalDescription(std::move(d), obs);
					return;
				}

				if(method == "setRemoteDescription")
				{
					std::string error;
					auto d = parse_description(a, error);
					if(!d) return fail(op, "OperationError", error);

					m_pc->SetRemoteDescription(std::move(d), webrtc::make_ref_counted<srd_observer>(self, op));
					return;
				}

				if(method == "addIceCandidate")
				{
					std::string cand = a["candidate"].str();
					if(cand.empty())
					{
						// end of candidates
						if(!m_pc->remote_description()) return fail(op, "InvalidStateError", "The remote description was null");
						return done(op, webrtc::RTCError::OK());
					}

					int index = a.has("sdpMLineIndex") ? int(a["sdpMLineIndex"].num()) : -1;
					webrtc::SdpParseError err;
					auto c = webrtc::IceCandidate::Create(a["sdpMid"].str(), index, cand, &err);
					if(!c) return fail(op, "OperationError", "Error processing ICE candidate");

					m_pc->AddIceCandidate(std::move(c),
					                      [self, op](webrtc::RTCError e)
					                      {
											  if(auto p = self.lock())
											  {
												  // Blink's words for a candidate whose m-line or ufrag matched nothing
												  if(!e.ok() && e.type() != webrtc::RTCErrorType::INVALID_STATE)
													  e = webrtc::RTCError(webrtc::RTCErrorType::INTERNAL_ERROR,
								                                           "Error processing ICE candidate");
												  p->done(op, e);
											  }
										  });

					return;
				}

				if(method == "getStats")
				{
					auto obs = webrtc::make_ref_counted<stats_observer>(self, op);

					if(a.has("sender"))
					{
						if(auto t = tr_of(int(a["sender"].num())))
							m_pc->GetStats(t->sender(), obs);
						else
							m_pc->GetStats(obs.get());
					}
					else if(a.has("receiver"))
					{
						if(auto t = tr_of(int(a["receiver"].num())))
							m_pc->GetStats(t->receiver(), obs);
						else
							m_pc->GetStats(obs.get());
					}
					else
						m_pc->GetStats(obs.get());

					return;
				}

				if(method == "setParameters")
				{
					auto t = tr_of(int(a["transceiver"].num()));
					if(!t) return fail(op, "InvalidStateError", "The sender is stopped.");

					std::string error;
					auto p = apply_parameters(t->sender()->GetParameters(), a["parameters"], error);
					if(!error.empty()) return fail(op, "InvalidModificationError", error);

					t->sender()->SetParametersAsync(p,
					                                [self, op](webrtc::RTCError e)
					                                {
														if(auto s = self.lock()) s->done(op, e);
													});

					return;
				}

				fail(op, "NotSupportedError", "Unknown operation " + method);
			}

			std::string query(const std::string& method, const std::string& text) override
			{
				if(!m_pc) return error_json("InvalidStateError", "closed");

				json::value a = json::parse(text);

				// built on the signaling thread: from here every getter would be a hop of its own
				if(method == "state")
					return m_f->signaling->IsCurrent() ? state_json() : m_f->signaling->BlockingCall([&] { return state_json(); });

				auto t = a.has("transceiver") ? tr_of(int(a["transceiver"].num())) : nullptr;

				if(method == "getParameters")
				{
					if(!t) return "null";

					std::string out;
					writer w(out);

					if(a["receiver"].flag())
						write_parameters(w, t->receiver()->GetParameters(), false);
					else
						write_parameters(w, t->sender()->GetParameters(), true);

					return out;
				}

				if(method == "setDirection")
				{
					webrtc::RtpTransceiverDirection d;
					if(!t || !direction_of(a["direction"].str(), d)) return error_json("TypeError", "bad direction");

					auto e = t->SetDirectionWithError(d);
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "stop")
				{
					if(!t) return "{}";

					auto e = t->StopStandard();
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "setCodecPreferences")
				{
					if(!t) return "{}";

					std::vector<webrtc::RtpCodecCapability> list;
					for(const auto& c : a["codecs"].items)
					{
						webrtc::RtpCodecCapability cap;

						std::string mime = c["mimeType"].str();
						auto slash = mime.find('/');
						cap.kind = mime.compare(0, 5, "audio") == 0 ? webrtc::MediaType::AUDIO : webrtc::MediaType::VIDEO;
						cap.name = slash == std::string::npos ? mime : mime.substr(slash + 1);

						if(c.has("clockRate")) cap.clock_rate = int(c["clockRate"].num());
						if(c.has("channels")) cap.num_channels = int(c["channels"].num());

						std::string fmtp = c["sdpFmtpLine"].str();
						size_t start = 0;
						while(start < fmtp.size())
						{
							size_t end = fmtp.find(';', start);
							if(end == std::string::npos) end = fmtp.size();
							std::string kv = fmtp.substr(start, end - start);
							size_t eq = kv.find('=');
							if(eq != std::string::npos) cap.parameters[kv.substr(0, eq)] = kv.substr(eq + 1);
							start = end + 1;
						}

						list.push_back(cap);
					}

					auto e = t->SetCodecPreferences(list);
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "headerExtensions")
				{
					if(!t) return "[]";

					auto list = a["negotiated"].flag() ? t->GetNegotiatedHeaderExtensions() : t->GetHeaderExtensionsToNegotiate();

					std::string out;
					writer w(out);
					w.begin_array();
					for(const auto& e : list)
						w.begin_object().kv("direction", direction_name(e.direction)).kv("uri", e.uri).end_object();
					w.end_array();
					return out;
				}

				if(method == "setHeaderExtensions")
				{
					if(!t) return "{}";

					std::vector<webrtc::RtpHeaderExtensionCapability> list;
					for(const auto& e : a["extensions"].items)
					{
						webrtc::RtpHeaderExtensionCapability c;
						c.uri = e["uri"].str();
						if(!direction_of(e["direction"].str(), c.direction)) return error_json("TypeError", "bad direction");
						list.push_back(c);
					}

					auto e = t->SetHeaderExtensionsToNegotiate(list);
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "removeTrack")
				{
					if(!t) return "{}";

					auto e = m_pc->RemoveTrackOrError(t->sender());
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "setStreams")
				{
					if(t) t->sender()->SetStreams(strings(a["streams"]));
					return "{}";
				}

				if(method == "sources")
				{
					// getSynchronizationSources / getContributingSources
					std::string out;
					writer w(out);
					w.begin_array();

					if(t)
					{
						bool want_ssrc = a["ssrc"].flag();

						for(const auto& s : t->receiver()->GetSources())
						{
							if((s.source_type() == webrtc::RtpSourceType::SSRC) != want_ssrc) continue;

							w.begin_object();
							if(s.audio_level()) w.kv("audioLevel", std::pow(10.0, -double(*s.audio_level()) / 20.0));
							w.kv("rtpTimestamp", s.rtp_timestamp());
							w.kv("source", s.source_id());
							w.kv("timestamp", double(s.timestamp().ms()) + double(webrtc::TimeUTCMillis() - webrtc::TimeMillis()));
							w.end_object();
						}
					}

					w.end_array();
					return out;
				}

				if(method == "insertDTMF")
				{
					// the page keeps its own tone timing for the tonechange events; the engine sends the tones
					if(t && t->sender()->GetDtmfSender())
						t->sender()->GetDtmfSender()->InsertDtmf(a["tones"].str(), int(a["duration"].num(100)), int(a["gap"].num(70)));
					return "{}";
				}

				if(method == "transform")
				{
					// {"transceiver","sender","on"}: the encoded frames of the sender or receiver go to the page or straight on
					if(!t) return error_json("InvalidStateError", "The RTCRtpTransceiver was stopped.");

					bool sender = a["sender"].flag();
					route_of(t, int(a["transceiver"].num()), sender)->set_on(a["on"].flag());
					return "{}";
				}

				if(method == "keyFrame")
				{
					// RTCRtpScriptTransformer.generateKeyFrame(rid): {"transceiver","rids"}
					if(!t) return error_json("InvalidStateError", "Not attached to a sender.");

					auto e = t->sender()->GenerateKeyFrame(strings(a["rids"]));
					return e.ok() ? "{}" : error_json(e);
				}

				if(method == "restartIce")
				{
					m_pc->RestartIce();
					return "{}";
				}

				if(method == "jitterBufferTarget")
				{
					if(t)
					{
						std::optional<double> v;
						if(a.has("seconds")) v = a["seconds"].num();
						t->receiver()->SetJitterBufferMinimumDelay(v);
					}
					return "{}";
				}

				if(method == "setConfiguration")
				{
					auto cfg = m_pc->GetConfiguration();

					std::string error_name;
					std::string error_message;
					if(!configure(cfg, a, error_name, error_message)) return error_json(error_name, error_message);

					auto e = m_pc->SetConfiguration(cfg);
					return e.ok() ? "{}" : error_json(e);
				}

				return error_json("NotSupportedError", "Unknown query " + method);
			}

			std::string track_call(const std::string& method, const std::string& text, std::shared_ptr<html::capture_source> src) override
			{
				if(!m_pc) return error_json("InvalidStateError", "closed");
				json::value a = json::parse(text);

				if(method == "addTrack")
				{
					auto track = local_track(a["track"].str(), a["kind"].str(), src, a["process"].flag(true));
					if(!track) return error_json("InvalidAccessError", "The track has ended.");

					apply_hint(track.get(), a["hint"].str());

					auto r = m_pc->AddTrack(track, strings(a["streams"]));
					if(!r.ok()) return error_json(r.error());

					for(const auto& t : m_pc->GetTransceivers())
						if(t->sender() == r.value()) return transceiver_result(t);

					return error_json("OperationError", "no transceiver");
				}

				if(method == "addTransceiver")
				{
					webrtc::RtpTransceiverInit init;
					if(!direction_of(a["direction"].str("sendrecv"), init.direction))
						init.direction = webrtc::RtpTransceiverDirection::kSendRecv;

					init.stream_ids = strings(a["streams"]);
					init.send_encodings = encodings_of(a["sendEncodings"]);

					webrtc::RTCErrorOr<webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>> r;
					if(a.has("track"))
					{
						auto track = local_track(a["track"].str(), a["kind"].str(), src, a["process"].flag(true));
						if(!track) return error_json("InvalidAccessError", "The track has ended.");

						apply_hint(track.get(), a["hint"].str());
						r = m_pc->AddTransceiver(track, init);
					}
					else
						r = m_pc->AddTransceiver(a["kind"].str() == "video" ? webrtc::MediaType::VIDEO : webrtc::MediaType::AUDIO, init);

					if(!r.ok()) return error_json(r.error());
					return transceiver_result(r.value());
				}

				if(method == "replaceTrack")
				{
					auto t = tr_of(int(a["transceiver"].num()));
					if(!t) return error_json("InvalidStateError", "The RTCRtpTransceiver was stopped.");

					webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface> track;
					if(a.has("track"))
					{
						track = local_track(a["track"].str(), a["kind"].str(), src, a["process"].flag(true));
						if(!track) return error_json("InvalidAccessError", "The track has ended.");
						apply_hint(track.get(), a["hint"].str());
					}

					if(!t->sender()->SetTrack(track.get())) return error_json("InvalidModificationError", "Failed to replace track.");
					return "{}";
				}

				if(method == "hint")
				{
					std::lock_guard<std::mutex> guard(m_lock);
					auto it = m_local.find(a["track"].str());
					if(it != m_local.end()) apply_hint(it->second.get(), a["hint"].str());
					return "{}";
				}

				return error_json("NotSupportedError", "Unknown track call " + method);
			}

			std::shared_ptr<html::capture_source> receiver_source(int transceiver) override
			{
				{
					std::lock_guard<std::mutex> guard(m_lock);
					auto it = m_remote.find(transceiver);
					if(it != m_remote.end()) return it->second;
				}

				auto t = tr_of(transceiver);
				if(!t) return nullptr;

				auto track = t->receiver()->track();
				if(!track) return nullptr;

				std::weak_ptr<peer> self = weak_from_this();
				auto on_flow = [self, transceiver](bool)
				{
					if(auto p = self.lock())
					{
						std::string out;
						writer(out).begin_object().kv("transceiver", transceiver).end_object();
						p->post("unmute", std::move(out));
					}
				};

				std::shared_ptr<remote_track> src;
				if(track->kind() == webrtc::MediaStreamTrackInterface::kVideoKind)
					src = make_remote_video(
						webrtc::scoped_refptr<webrtc::VideoTrackInterface>(static_cast<webrtc::VideoTrackInterface*>(track.get())),
						on_flow);
				else
					src = make_remote_audio(
						webrtc::scoped_refptr<webrtc::AudioTrackInterface>(static_cast<webrtc::AudioTrackInterface*>(track.get())),
						on_flow);

				std::lock_guard<std::mutex> guard(m_lock);
				m_remote[transceiver] = src;
				return src;
			}

			void write_frame(int transceiver, bool sender, double frame, const std::string& data) override
			{
				webrtc::scoped_refptr<frame_route> route;
				{
					std::lock_guard<std::mutex> guard(m_lock);
					auto it = m_routes.find(transceiver * 2 + sender);
					if(it != m_routes.end()) route = it->second;
				}

				if(route) route->write(uint64_t(frame), data);
			}

			bool negotiation_still_needed(uint32_t id) override
			{
				return m_pc && !m_closed.load() && m_pc->ShouldFireNegotiationNeededEvent(id);
			}

			int open_channel(const std::string& text, std::string& out) override
			{
				if(!m_pc || m_closed.load())
				{
					out = error_json("InvalidStateError", "The RTCPeerConnection's signalingState is 'closed'.");
					return 0;
				}

				json::value a = json::parse(text);

				webrtc::DataChannelInit init;
				init.ordered = a["ordered"].flag(true);

				if(a.has("maxPacketLifeTime")) init.maxRetransmitTime = int(a["maxPacketLifeTime"].num());
				if(a.has("maxRetransmits")) init.maxRetransmits = int(a["maxRetransmits"].num());
				init.protocol = a["protocol"].str();
				init.negotiated = a["negotiated"].flag(false);

				if(a.has("id")) init.id = int(a["id"].num());

				std::string pr = a["priority"].str("low");
				init.priority = webrtc::PriorityValue(pr == "very-low" ? webrtc::Priority::kVeryLow
				                                      : pr == "medium" ? webrtc::Priority::kMedium
				                                      : pr == "high"   ? webrtc::Priority::kHigh
				                                                       : webrtc::Priority::kLow);

				auto r = m_pc->CreateDataChannelOrError(a["label"].str(), &init);
				if(!r.ok())
				{
					out = error_json(r.error());
					return 0;
				}

				int handle = add_channel(r.MoveValue());
				out = channel_of(handle)->properties();
				return handle;
			}

			bool send(int handle, const std::string& data, bool binary) override
			{
				channel* c = channel_of(handle);
				if(!c) return false;
				if(c->dc->buffered_amount() + data.size() > webrtc::DataChannelInterface::MaxSendQueueSize()) return false;

				c->dc->SendAsync(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(data.data(), data.size()), binary), [](webrtc::RTCError) {});
				return true;
			}

			void close_channel(int handle) override
			{
				if(channel* c = channel_of(handle)) c->dc->Close();
			}

			void close() override
			{
				if(m_closed.exchange(true)) return;

				release_all_input();
				{
					std::lock_guard<std::mutex> guard(m_obs_lock);
					m_obs.reset();
				}

				std::map<int, std::shared_ptr<remote_track>> remote;
				std::map<int, std::unique_ptr<channel>> channels;
				std::map<int, webrtc::scoped_refptr<frame_route>> routes;

				{
					std::lock_guard<std::mutex> guard(m_lock);
					remote.swap(m_remote);
					channels.swap(m_channels);
					routes.swap(m_routes);
				}

				for(auto& [id, r] : routes)
					r->detach();
				for(auto& [id, r] : remote)
					r->detach();
				for(auto& [h, c] : channels)
					c->dc->UnregisterObserver();

				if(m_pc)
				{
					m_pc->Close();
					m_pc = nullptr;
				}

				std::lock_guard<std::mutex> guard(m_lock);
				m_tr.clear();
				m_tr_ids.clear();
				m_local.clear();
			}

			// RTCConfiguration from the page's (already checked) dictionary
			static bool configure(webrtc::PeerConnectionInterface::RTCConfiguration& c, const json::value& a, std::string& name,
			                      std::string& message)
			{
				if(a["iceServers"].is_array())
				{
					c.servers.clear();
					for(const auto& s : a["iceServers"].items)
					{
						webrtc::PeerConnectionInterface::IceServer server;
						if(s["urls"].is_string())
							server.urls.push_back(s["urls"].s);
						else
							server.urls = strings(s["urls"]);

						server.username = s["username"].str();
						server.password = s["credential"].str();
						c.servers.push_back(server);
					}
				}

				std::string policy = a["iceTransportPolicy"].str("all");
				c.type = policy == "relay" ? webrtc::PeerConnectionInterface::kRelay : webrtc::PeerConnectionInterface::kAll;

				std::string bundle = a["bundlePolicy"].str("balanced");
				c.bundle_policy = bundle == "max-bundle"   ? webrtc::PeerConnectionInterface::kBundlePolicyMaxBundle
				                  : bundle == "max-compat" ? webrtc::PeerConnectionInterface::kBundlePolicyMaxCompat
				                                           : webrtc::PeerConnectionInterface::kBundlePolicyBalanced;

				c.rtcp_mux_policy = webrtc::PeerConnectionInterface::kRtcpMuxPolicyRequire;
				c.ice_candidate_pool_size = int(a["iceCandidatePoolSize"].num(0));

				if(a["certificates"].is_array() && g_factory)
				{
					c.certificates.clear();
					std::lock_guard<std::mutex> guard(g_factory->certs_lock);
					for(const auto& id : a["certificates"].items)
					{
						auto it = g_factory->certs.find(int(id.n));
						if(it == g_factory->certs.end())
						{
							name = "InvalidAccessError";
							message = "The certificate is not usable.";
							return false;
						}
						c.certificates.push_back(it->second);
					}
				}

				return true;
			}
	};

	class engine : public html::rtc_engine
	{
		public:
			std::shared_ptr<html::rtc_peer> create_peer(const std::string& text, std::shared_ptr<html::rtc_observer> observer,
			                                            std::string& name, std::string& message) override
			{
				factory* f = the_factory();
				if(!f)
				{
					name = "OperationError";
					message = "Failed to initialize WebRTC.";
					return nullptr;
				}

				json::value a = json::parse(text);

				webrtc::PeerConnectionInterface::RTCConfiguration c;
				c.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;

				// as Blink: perfect negotiation rolls back a local offer for a colliding remote one, GCM suites offered
				c.enable_implicit_rollback = true;
				c.crypto_options.srtp.enable_gcm_crypto_suites = true;
				c.crypto_options.srtp.enable_aes128_sha1_32_crypto_cipher = false;

				if(!peer::configure(c, a, name, message)) return nullptr;

				auto p = std::make_shared<peer>(f, std::move(observer));
				if(!p->open(c, a["exposeAddresses"].flag(), name, message)) return nullptr;

				return p;
			}

			std::string capabilities(const std::string& kind, bool sender) override
			{
				webrtc::MediaType t;
				if(kind == "audio")
					t = webrtc::MediaType::AUDIO;
				else if(kind == "video")
					t = webrtc::MediaType::VIDEO;
				else
					return "null";

				factory* f = the_factory();
				if(!f) return "null";
				auto caps = sender ? f->pcf->GetRtpSenderCapabilities(t) : f->pcf->GetRtpReceiverCapabilities(t);

				std::string out;
				writer w(out);
				w.begin_object().arr("codecs");
				for(const auto& c : caps.codecs)
				{
					w.begin_object();
					write_codec(w, c);
					w.end_object();
				}
				w.end_array().arr("headerExtensions");
				for(const auto& e : caps.header_extensions)
				{
					if(e.direction == webrtc::RtpTransceiverDirection::kStopped) continue;
					w.begin_object().kv("direction", direction_name(e.direction)).kv("uri", e.uri).end_object();
				}

				w.end_array().end_object();
				return out;
			}

			std::string generate_certificate(const std::string& text) override
			{
				json::value a = json::parse(text);
				std::string name = a["name"].str();

				webrtc::KeyParams params =
					name == "ECDSA" ? webrtc::KeyParams::ECDSA(webrtc::EC_NIST_P256)
									: webrtc::KeyParams::RSA(int(a["modulusLength"].num(2048)), int(a["publicExponent"].num(65537)));

				std::optional<uint64_t> expires;
				if(a.has("expires")) expires = uint64_t(a["expires"].num());

				auto cert = webrtc::RTCCertificateGenerator::GenerateCertificate(params, expires);
				if(!cert)
					return error_json("NotSupportedError",
					                  "The 1st argument provided is an AlgorithmIdentifier, but it has an unsupported algorithm.");

				factory* f = the_factory();
				if(!f) return error_json("OperationError", "Failed to initialize WebRTC.");

				int id;
				{
					std::lock_guard<std::mutex> guard(f->certs_lock);
					id = f->next_cert++;
					f->certs[id] = cert;
				}

				auto fp = webrtc::SSLFingerprint::CreateFromCertificate(*cert);
				std::string out;
				writer w(out);
				w.begin_object().kv("id", id).kv("expires", double(cert->Expires()));

				w.arr("fingerprints");
				if(fp)
				{
					std::string v = fp->GetRfc4572Fingerprint();
					for(char& ch : v)
						if(ch >= 'A' && ch <= 'F') ch = char(ch - 'A' + 'a');
					w.begin_object().kv("algorithm", fp->algorithm).kv("value", v).end_object();
				}

				w.end_array().end_object();
				return out;
			}
	};

	// YURBA_RTC_LOG=<file>: libwebrtc's own log (ICE, DTLS, codecs) appended to that file, for debugging a call
	class file_log : public webrtc::LogSink
	{
			std::mutex m_lock;
			FILE* m_file;

		public:
			explicit file_log(FILE* f) : m_file(f) {}

			void OnLogMessage(const std::string& message) override
			{
				std::lock_guard<std::mutex> guard(m_lock);
				fputs(message.c_str(), m_file);
				fflush(m_file);
			}
	};

	void start_log()
	{
		const char* path = getenv("YURBA_RTC_LOG");
		if(!path || !*path) return;

		FILE* f = nullptr;
		if(fopen_s(&f, path, "a") || !f) return;

		fprintf(f, "---- process %lu\n", GetCurrentProcessId());

		// never freed: libwebrtc's threads may log until the process ends
		static file_log* sink = new file_log(f);

		webrtc::LogMessage::LogTimestamps(true);
		webrtc::LogMessage::LogThreads(true);
		webrtc::LogMessage::AddLogToStream(sink, webrtc::LS_INFO);

		g_timing = true;
	}
} // namespace yurba::html::rtc

// The one export: the engine, made the first time the host asks. abi must match YURBA_HTML_RTC_ABI of the caller.
extern "C" __declspec(dllexport) yurba::html::rtc_engine* yurba_html_webrtc_engine(int abi,
                                                                                   std::shared_ptr<yurba::html::video_codecs>* codecs)
{
	if(abi != 2) return nullptr;

	static yurba::html::rtc::engine* e = nullptr;
	if(!e)
	{
		if(codecs) yurba::html::rtc::set_video_codecs(*codecs);

		// libwebrtc opens sockets itself and expects Winsock started by its host, which a process without its own
		// networking (a sandboxed content process: its fetches go through another process) has not done
		WSADATA wsa;
		WSAStartup(MAKEWORD(2, 2), &wsa);

		yurba::html::rtc::start_log();
		e = new yurba::html::rtc::engine();
	}

	return e;
}
