// mDNS host candidates, as Chrome: a page that has no camera or microphone permission sees "<uuid>.local" instead of
// the machine's addresses. The responder answers other machines' (and other programs') queries for those names; the
// resolver answers our own names without the network and gives the rest to the system (which speaks mDNS).
#pragma once
#include <memory>

#include "api/async_dns_resolver.h"
#include "rtc_base/mdns_responder_interface.h"

namespace yurba::html::rtc
{
	std::unique_ptr<webrtc::MdnsResponderInterface> make_mdns_responder();
	std::unique_ptr<webrtc::AsyncDnsResolverFactoryInterface> make_resolver_factory();
} // namespace yurba::html::rtc
