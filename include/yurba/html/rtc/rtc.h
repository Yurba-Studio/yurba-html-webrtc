#ifndef YURBA_HTML_RTC_RTC_H
#define YURBA_HTML_RTC_RTC_H

// Loads yurba-html-webrtc.dll (WebRTC on libwebrtc) on demand. Link the static library yurba-html-webrtc into the program and
// ship yurba-html-webrtc.dll next to it.

#include <memory>

#include <yurba/html/media.h>
#include <yurba/html/rtc.h>

namespace yurba::html::rtc
{
	// The process's WebRTC engine, loading the DLL on the first call (any thread). codecs carries H.264 (Media
	// Foundation in YurbaHTML-Render); null leaves H.264 out. nullptr if the DLL is missing or doesn't match.
	std::shared_ptr<html::rtc_engine> engine(std::shared_ptr<html::video_codecs> codecs);
} // namespace yurba::html::rtc

#endif // YURBA_HTML_RTC_RTC_H
