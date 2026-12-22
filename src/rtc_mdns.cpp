#include "rtc_mdns.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "api/task_queue/task_queue_base.h"
#include "p2p/base/basic_async_resolver_factory.h"
#include "rtc_base/crypto_random.h"
#include "rtc_base/ip_address.h"
#include "rtc_base/socket_address.h"
#include <yurba/html/codec.h>

#pragma comment(lib, "ws2_32.lib")

namespace yurba::html::rtc
{
	namespace
	{
		// name (lower case, with ".local") -> address; shared by every responder in the process
		std::mutex g_names_lock;
		std::map<std::string, webrtc::IPAddress> g_names;

		std::string lower(const std::string& s)
		{
			return html::codec::ascii_lower(s);
		}

		bool lookup(const std::string& name, webrtc::IPAddress& out)
		{
			std::lock_guard<std::mutex> guard(g_names_lock);
			auto it = g_names.find(lower(name));
			if(it == g_names.end()) return false;
			out = it->second;
			return true;
		}

		// one thread answering queries on 224.0.0.251:5353 and [ff02::fb]:5353
		class listener
		{
				SOCKET m_v4 = INVALID_SOCKET;
				SOCKET m_v6 = INVALID_SOCKET;
				std::thread m_thread;
				std::atomic<bool> m_stop{false};

				static SOCKET open(int family)
				{
					SOCKET s = socket(family, SOCK_DGRAM, IPPROTO_UDP);
					if(s == INVALID_SOCKET) return s;

					BOOL yes = TRUE;
					setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);

					if(family == AF_INET)
					{
						sockaddr_in a{};
						a.sin_family = AF_INET;
						a.sin_port = htons(5353);
						if(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0)
						{
							closesocket(s);
							return INVALID_SOCKET;
						}

						ip_mreq m{};
						inet_pton(AF_INET, "224.0.0.251", &m.imr_multiaddr);
						m.imr_interface.s_addr = htonl(INADDR_ANY);
						setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&m), sizeof m);

						DWORD ttl = 255;
						setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
					}
					else
					{
						DWORD only = 1;
						setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof only);

						sockaddr_in6 a{};
						a.sin6_family = AF_INET6;
						a.sin6_port = htons(5353);
						if(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0)
						{
							closesocket(s);
							return INVALID_SOCKET;
						}

						ipv6_mreq m{};
						inet_pton(AF_INET6, "ff02::fb", &m.ipv6mr_multiaddr);
						m.ipv6mr_interface = 0;
						setsockopt(s, IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&m), sizeof m);

						DWORD hops = 255;
						setsockopt(s, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, reinterpret_cast<const char*>(&hops), sizeof hops);
					}

					DWORD timeout = 250;
					setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
					return s;
				}

				// a DNS name at p (no compression pointers in questions we answer, but follow them anyway)
				static bool read_name(const uint8_t* msg, size_t len, size_t& p, std::string& out)
				{
					size_t pos = p;
					size_t jumps = 0;
					bool jumped = false;

					while(pos < len)
					{
						uint8_t n = msg[pos];
						if(n == 0)
						{
							if(!jumped) p = pos + 1;
							return true;
						}

						if((n & 0xC0) == 0xC0)
						{
							if(pos + 1 >= len || ++jumps > 8) return false;
							size_t to = size_t(n & 0x3F) << 8 | msg[pos + 1];
							if(!jumped) p = pos + 2;
							jumped = true;
							pos = to;
							continue;
						}

						if(pos + 1 + n > len) return false;
						if(!out.empty()) out += '.';
						out.append(reinterpret_cast<const char*>(msg + pos + 1), n);
						pos += 1 + n;
					}
					return false;
				}

				static void put_name(std::vector<uint8_t>& out, const std::string& name)
				{
					size_t start = 0;
					while(start <= name.size())
					{
						size_t dot = name.find('.', start);
						if(dot == std::string::npos) dot = name.size();
						size_t n = dot - start;

						if(n)
						{
							out.push_back(uint8_t(n));
							out.insert(out.end(), name.begin() + ptrdiff_t(start), name.begin() + ptrdiff_t(dot));
						}
						start = dot + 1;
					}

					out.push_back(0);
				}

				void answer(SOCKET s, const uint8_t* msg, int len, const sockaddr_storage& from, int from_len)
				{
					if(len < 12) return;

					uint16_t flags = uint16_t(msg[2] << 8 | msg[3]);
					if(flags & 0x8000) return; // a response

					int qd = msg[4] << 8 | msg[5];
					size_t p = 12;
					for(int q = 0; q < qd && q < 16; q++)
					{
						std::string name;
						if(!read_name(msg, size_t(len), p, name) || p + 4 > size_t(len)) return;

						uint16_t type = uint16_t(msg[p] << 8 | msg[p + 1]);
						uint16_t klass = uint16_t(msg[p + 2] << 8 | msg[p + 3]);
						p += 4;

						webrtc::IPAddress ip;
						if(!lookup(name, ip)) continue;

						bool v4 = ip.family() == AF_INET;
						if(!(type == 255 || (v4 && type == 1) || (!v4 && type == 28))) continue;

						// a query from a port other than 5353 comes from a one-shot resolver (RFC 6762, 6.7): its answer has
						// the query's id and question, a short TTL and no cache-flush bit
						const bool one_shot = from.ss_family == AF_INET ? reinterpret_cast<const sockaddr_in&>(from).sin_port != htons(5353)
						                                                : reinterpret_cast<const sockaddr_in6&>(from).sin6_port != htons(5353);

						// QR|AA, one answer
						std::vector<uint8_t> r = {0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 0};
						if(one_shot)
						{
							r[0] = msg[0];
							r[1] = msg[1];
							r[5] = 1;
							put_name(r, name);
							r.insert(r.end(), {uint8_t(type >> 8), uint8_t(type), uint8_t(klass >> 8 & 0x7f), uint8_t(klass)});
						}

						put_name(r, name);
						r.push_back(0);
						r.push_back(uint8_t(v4 ? 1 : 28));
						r.push_back(one_shot ? 0 : 0x80);
						r.push_back(1);

						for(uint8_t b : {uint8_t(0), uint8_t(0), uint8_t(0), uint8_t(one_shot ? 10 : 120)})
							r.push_back(b);

						if(v4)
						{
							in_addr a = ip.ipv4_address();
							r.push_back(0);
							r.push_back(4);
							const uint8_t* b = reinterpret_cast<const uint8_t*>(&a);
							r.insert(r.end(), b, b + 4);
						}
						else
						{
							in6_addr a = ip.ipv6_address();
							r.push_back(0);
							r.push_back(16);
							const uint8_t* b = reinterpret_cast<const uint8_t*>(&a);
							r.insert(r.end(), b, b + 16);
						}

						// to the asker for a one-shot query or one with the unicast-response bit, otherwise to the group
						if(one_shot || (klass & 0x8000) != 0)
						{
							sendto(s, reinterpret_cast<const char*>(r.data()), int(r.size()), 0, reinterpret_cast<const sockaddr*>(&from),
							       from_len);
						}
						else if(s == m_v4)
						{
							sockaddr_in g{};
							g.sin_family = AF_INET;
							g.sin_port = htons(5353);
							inet_pton(AF_INET, "224.0.0.251", &g.sin_addr);

							sendto(s, reinterpret_cast<const char*>(r.data()), int(r.size()), 0, reinterpret_cast<const sockaddr*>(&g),
							       sizeof g);
						}
						else
						{
							sockaddr_in6 g{};
							g.sin6_family = AF_INET6;
							g.sin6_port = htons(5353);
							inet_pton(AF_INET6, "ff02::fb", &g.sin6_addr);

							sendto(s, reinterpret_cast<const char*>(r.data()), int(r.size()), 0, reinterpret_cast<const sockaddr*>(&g),
							       sizeof g);
						}
					}
				}

				void loop()
				{
					uint8_t buf[1500];
					while(!m_stop.load())
					{
						fd_set set;
						FD_ZERO(&set);
						if(m_v4 != INVALID_SOCKET) FD_SET(m_v4, &set);
						if(m_v6 != INVALID_SOCKET) FD_SET(m_v6, &set);
						timeval tv{0, 250000};

						if(select(0, &set, nullptr, nullptr, &tv) <= 0) continue;

						for(SOCKET s : {m_v4, m_v6})
						{
							if(s == INVALID_SOCKET || !FD_ISSET(s, &set)) continue;

							sockaddr_storage from{};
							int from_len = sizeof from;
							int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &from_len);
							if(n > 0) answer(s, buf, n, from, from_len);
						}
					}
				}

			public:
				listener()
				{
					WSADATA wsa;
					WSAStartup(MAKEWORD(2, 2), &wsa);

					m_v4 = open(AF_INET);
					m_v6 = open(AF_INET6);
					if(m_v4 == INVALID_SOCKET && m_v6 == INVALID_SOCKET) return;

					m_thread = std::thread(
						[this]
						{
							SetThreadDescription(GetCurrentThread(), L"WebRTC mDNS responder");
							loop();
						});
				}

				~listener()
				{
					m_stop = true;
					if(m_thread.joinable()) m_thread.join();

					if(m_v4 != INVALID_SOCKET) closesocket(m_v4);
					if(m_v6 != INVALID_SOCKET) closesocket(m_v6);
					WSACleanup();
				}
		};

		std::mutex g_listener_lock;
		std::weak_ptr<listener> g_listener;

		std::shared_ptr<listener> shared_listener()
		{
			std::lock_guard<std::mutex> guard(g_listener_lock);
			auto l = g_listener.lock();
			if(!l)
			{
				l = std::make_shared<listener>();
				g_listener = l;
			}

			return l;
		}

		class responder : public webrtc::MdnsResponderInterface
		{
				std::shared_ptr<listener> m_listener;
				std::map<webrtc::IPAddress, std::string> m_mine;

			public:
				void CreateNameForAddress(const webrtc::IPAddress& addr, NameCreatedCallback callback) override
				{
					auto it = m_mine.find(addr);
					if(it == m_mine.end())
					{
						if(!m_listener) m_listener = shared_listener();
						std::string name = lower(webrtc::CreateRandomUuid()) + ".local";
						{
							std::lock_guard<std::mutex> guard(g_names_lock);
							g_names[name] = addr;
						}

						it = m_mine.emplace(addr, name).first;
					}

					callback(addr, it->second);
				}

				void RemoveNameForAddress(const webrtc::IPAddress& addr, NameRemovedCallback callback) override
				{
					auto it = m_mine.find(addr);
					bool had = it != m_mine.end();
					if(had)
					{
						std::lock_guard<std::mutex> guard(g_names_lock);
						g_names.erase(it->second);
						m_mine.erase(it);
					}

					callback(had);
				}

				~responder() override
				{
					std::lock_guard<std::mutex> guard(g_names_lock);
					for(auto& [ip, name] : m_mine)
						g_names.erase(name);
				}
		};

		class local_result : public webrtc::AsyncDnsResolverResult
		{
			public:
				webrtc::SocketAddress addr;
				bool ok = false;

				bool GetResolvedAddress(int family, webrtc::SocketAddress* out) const override
				{
					if(!ok || addr.family() != family) return false;
					*out = addr;
					return true;
				}

				int GetError() const override { return ok ? 0 : -1; }
		};

		// our own names here, the rest by the system
		class resolver : public webrtc::AsyncDnsResolverInterface
		{
				std::unique_ptr<webrtc::AsyncDnsResolverInterface> m_system;
				local_result m_local;
				bool m_use_local = false;
				std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

				bool try_local(const webrtc::SocketAddress& addr, int family, absl::AnyInvocable<void()>& callback)
				{
					webrtc::IPAddress ip;
					if(addr.hostname().empty() || !lookup(addr.hostname(), ip)) return false;
					if(family != AF_UNSPEC && ip.family() != family) return false;

					m_use_local = true;
					m_local.ok = true;
					m_local.addr = webrtc::SocketAddress(ip, addr.port());

					auto* q = webrtc::TaskQueueBase::Current();
					std::weak_ptr<bool> alive = m_alive;

					if(q)
						q->PostTask(
							[alive, cb = std::move(callback)]() mutable
							{
								if(alive.lock()) cb();
							});
					else
						callback();
					return true;
				}

			public:
				~resolver() override { *m_alive = false; }

				void Start(const webrtc::SocketAddress& addr, absl::AnyInvocable<void()> callback) override
				{
					if(try_local(addr, AF_UNSPEC, callback)) return;
					m_system = webrtc::BasicAsyncDnsResolverFactory().Create();
					m_system->Start(addr, std::move(callback));
				}

				void Start(const webrtc::SocketAddress& addr, int family, absl::AnyInvocable<void()> callback) override
				{
					if(try_local(addr, family, callback)) return;
					m_system = webrtc::BasicAsyncDnsResolverFactory().Create();
					m_system->Start(addr, family, std::move(callback));
				}

				const webrtc::AsyncDnsResolverResult& result() const override
				{
					if(m_use_local || !m_system) return m_local;
					return m_system->result();
				}
		};

		class resolver_factory : public webrtc::AsyncDnsResolverFactoryInterface
		{
			public:
				std::unique_ptr<webrtc::AsyncDnsResolverInterface> CreateAndResolve(const webrtc::SocketAddress& addr,
				                                                                    absl::AnyInvocable<void()> callback) override
				{
					auto r = std::make_unique<resolver>();
					r->Start(addr, std::move(callback));
					return r;
				}

				std::unique_ptr<webrtc::AsyncDnsResolverInterface> CreateAndResolve(const webrtc::SocketAddress& addr, int family,
				                                                                    absl::AnyInvocable<void()> callback) override
				{
					auto r = std::make_unique<resolver>();
					r->Start(addr, family, std::move(callback));
					return r;
				}

				std::unique_ptr<webrtc::AsyncDnsResolverInterface> Create() override { return std::make_unique<resolver>(); }
		};
	} // namespace

	std::unique_ptr<webrtc::MdnsResponderInterface> make_mdns_responder()
	{
		return std::make_unique<responder>();
	}

	std::unique_ptr<webrtc::AsyncDnsResolverFactoryInterface> make_resolver_factory()
	{
		return std::make_unique<resolver_factory>();
	}
} // namespace yurba::html::rtc
