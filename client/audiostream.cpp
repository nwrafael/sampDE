#include "audiostream.hpp"

#include "chat.hpp"
#include "commands.hpp"
#include "log.hpp"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfmediaengine.h>
#include <oleauto.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

namespace sampde::audiostream
{
namespace
{
	constexpr uint32_t StreamMsgColor = 0x88AA62FF;
	constexpr ULONGLONG VolumeUpdateMs = 100;
	constexpr size_t MaxPlaylistBytes = 64 * 1024;

	const char* eventName(DWORD ev)
	{
		switch (ev)
		{
		case MF_MEDIA_ENGINE_EVENT_LOADSTART: return "LOADSTART";
		case MF_MEDIA_ENGINE_EVENT_PROGRESS: return "PROGRESS";
		case MF_MEDIA_ENGINE_EVENT_SUSPEND: return "SUSPEND";
		case MF_MEDIA_ENGINE_EVENT_ABORT: return "ABORT";
		case MF_MEDIA_ENGINE_EVENT_ERROR: return "ERROR";
		case MF_MEDIA_ENGINE_EVENT_EMPTIED: return "EMPTIED";
		case MF_MEDIA_ENGINE_EVENT_STALLED: return "STALLED";
		case MF_MEDIA_ENGINE_EVENT_PLAY: return "PLAY";
		case MF_MEDIA_ENGINE_EVENT_PAUSE: return "PAUSE";
		case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: return "LOADEDMETADATA";
		case MF_MEDIA_ENGINE_EVENT_LOADEDDATA: return "LOADEDDATA";
		case MF_MEDIA_ENGINE_EVENT_WAITING: return "WAITING";
		case MF_MEDIA_ENGINE_EVENT_PLAYING: return "PLAYING";
		case MF_MEDIA_ENGINE_EVENT_CANPLAY: return "CANPLAY";
		case MF_MEDIA_ENGINE_EVENT_CANPLAYTHROUGH: return "CANPLAYTHROUGH";
		case MF_MEDIA_ENGINE_EVENT_SEEKED: return "SEEKED";
		case MF_MEDIA_ENGINE_EVENT_ENDED: return "ENDED";
		case MF_MEDIA_ENGINE_EVENT_RATECHANGE: return "RATECHANGE";
		case MF_MEDIA_ENGINE_EVENT_DURATIONCHANGE: return "DURATIONCHANGE";
		case MF_MEDIA_ENGINE_EVENT_VOLUMECHANGE: return "VOLUMECHANGE";
		case MF_MEDIA_ENGINE_EVENT_DOWNLOADCOMPLETE: return "DOWNLOADCOMPLETE";
		case MF_MEDIA_ENGINE_EVENT_BUFFERINGSTARTED: return "BUFFERINGSTARTED";
		case MF_MEDIA_ENGINE_EVENT_BUFFERINGENDED: return "BUFFERINGENDED";
		case MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR: return "STREAMRENDERINGERROR";
		case MF_MEDIA_ENGINE_EVENT_PURGEQUEUEDEVENTS: return "PURGEQUEUEDEVENTS";
		default: return nullptr;
		}
	}

	std::mutex mtx;
	std::condition_variable cv;
	std::thread worker;
	bool workerStarted = false;
	bool exiting = false;

	std::atomic<bool> active { false };
	std::atomic<bool> volumeDirty { false };
	uint64_t generation = 0;
	bool hasPlay = false;
	bool hasStop = false;
	bool hasVolume = false;
	bool hasCanPlay = false;
	std::string pendingUrl;
	float targetVolume = 1.0f;

	class EngineNotify final : public IMFMediaEngineNotify
	{
	public:
		std::atomic<bool> alive { true };

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
		{
			if (!ppv)
				return E_POINTER;
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify))
			{
				*ppv = static_cast<IMFMediaEngineNotify*>(this);
				AddRef();
				return S_OK;
			}
			*ppv = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(++refs); }

		ULONG STDMETHODCALLTYPE Release() override
		{
			const LONG r = --refs;
			if (r == 0)
				delete this;
			return ULONG(r);
		}

		HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param1, DWORD param2) override
		{
			if (!alive.load(std::memory_order_relaxed))
				return S_OK;
			if (event == MF_MEDIA_ENGINE_EVENT_ERROR)
				log("audiostream: MF event ERROR err=%llu hr=0x%08lX", static_cast<unsigned long long>(param1), static_cast<unsigned long>(param2));
			else if (event != MF_MEDIA_ENGINE_EVENT_PROGRESS && event != MF_MEDIA_ENGINE_EVENT_TIMEUPDATE
				&& event != MF_MEDIA_ENGINE_EVENT_VOLUMECHANGE && event != MF_MEDIA_ENGINE_EVENT_PURGEQUEUEDEVENTS)
			{
				if (const char* name = eventName(event))
					log("audiostream: MF event %s", name);
				else
					log("audiostream: MF event %lu", static_cast<unsigned long>(event));
			}
			if (event == MF_MEDIA_ENGINE_EVENT_CANPLAY && active.load(std::memory_order_relaxed))
			{
				std::lock_guard lock(mtx);
				hasCanPlay = true;
				cv.notify_one();
			}
			return S_OK;
		}

	private:
		std::atomic<LONG> refs { 1 };
	};

	// Protected by mtx for volume calculation across game and render threads.
	game::Vec streamPos {};
	float streamDistance = 0.0f;
	bool streamUsePos = false;
	float lastAtten = 1.0f;
	float lastRadioVol = 1.0f;
	bool pausedState = false;
	float postedVol = -1.0f;

	std::wstring toWide(std::string_view s)
	{
		if (s.empty())
			return {};
		const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
		if (len <= 0)
			return {};
		std::wstring out(len, L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), len);
		return out;
	}

	std::string trim(std::string_view s)
	{
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
			s.remove_prefix(1);
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
			s.remove_suffix(1);
		return std::string(s);
	}

	bool iequals(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
				return false;
		return true;
	}

	enum class PlaylistKind
	{
		None,
		Pls,
		M3u
	};

	PlaylistKind detectPlaylist(std::string_view url)
	{
		const size_t cut = url.find_first_of("?#");
		const std::string_view path = cut == std::string_view::npos ? url : url.substr(0, cut);
		if (path.size() >= 4 && iequals(path.substr(path.size() - 4), ".pls"))
			return PlaylistKind::Pls;
		if (path.size() >= 4 && iequals(path.substr(path.size() - 4), ".m3u"))
			return PlaylistKind::M3u;
		if (path.size() >= 5 && iequals(path.substr(path.size() - 5), ".m3u8"))
			return PlaylistKind::M3u;
		return PlaylistKind::None;
	}

	std::string parsePlaylist(const std::string& body, PlaylistKind kind)
	{
		std::istringstream ss(body);
		std::string line;
		std::string fallbackPls;
		while (std::getline(ss, line))
		{
			const std::string clean = trim(line);
			if (clean.empty())
				continue;
			if (kind == PlaylistKind::M3u)
			{
				if (clean[0] == '#')
					continue;
				return clean;
			}
			// PLS format: prefer File1=, fallback to first File<n>=.
			const size_t eq = clean.find('=');
			if (eq == std::string::npos)
				continue;
			const std::string key = trim(std::string_view(clean).substr(0, eq));
			const std::string val = trim(std::string_view(clean).substr(eq + 1));
			if (val.empty())
				continue;
			if (iequals(key, "file1"))
				return val;
			if (fallbackPls.empty() && key.size() > 4 && iequals(std::string_view(key).substr(0, 4), "file")
				&& std::isdigit(static_cast<unsigned char>(key[4])))
				fallbackPls = val;
		}
		return fallbackPls;
	}

	bool fetchUrl(const std::string& url, uint64_t expectedGen, std::string& outBody)
	{
		const std::wstring wurl = toWide(url);
		if (wurl.empty())
			return false;
		URL_COMPONENTS uc {};
		uc.dwStructSize = sizeof(uc);
		uc.dwHostNameLength = DWORD(-1);
		uc.dwUrlPathLength = DWORD(-1);
		uc.dwExtraInfoLength = DWORD(-1);
		if (!WinHttpCrackUrl(wurl.c_str(), DWORD(wurl.size()), 0, &uc))
		{
			log("audiostream: WinHttpCrackUrl failed (%lu) for %s", GetLastError(), url.c_str());
			return false;
		}
		if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)
			return false;
		const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
		std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
		if (uc.dwExtraInfoLength)
			path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
		if (path.empty())
			path = L"/";

		HINTERNET session = WinHttpOpen(L"sampDE/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
		if (!session)
			return log("audiostream: WinHttpOpen failed (%lu)", GetLastError()), false;
		WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);

		HINTERNET conn = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
		HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
								   uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
							 : nullptr;
		bool ok = false;
		if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
			&& WinHttpReceiveResponse(req, nullptr))
		{
			DWORD status = 0, statusSize = sizeof(status);
			if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
					&statusSize, WINHTTP_NO_HEADER_INDEX)
				&& status >= 200 && status < 300)
			{
				outBody.clear();
				char buf[4096];
				DWORD readBytes = 0;
				while (outBody.size() < MaxPlaylistBytes && WinHttpReadData(req, buf, sizeof(buf), &readBytes) && readBytes > 0)
				{
					outBody.append(buf, readBytes);
					std::lock_guard lock(mtx);
					if (exiting || generation != expectedGen)
						break;
				}
				ok = !outBody.empty();
			}
			else
				log("audiostream: playlist HTTP status %lu for %s", status, url.c_str());
		}
		else
			log("audiostream: WinHTTP request failed (%lu) for %s", GetLastError(), url.c_str());

		if (req)
			WinHttpCloseHandle(req);
		if (conn)
			WinHttpCloseHandle(conn);
		WinHttpCloseHandle(session);
		return ok;
	}

	std::string resolvePlaylistUrl(const std::string& url, uint64_t expectedGen)
	{
		const PlaylistKind kind = detectPlaylist(url);
		if (kind == PlaylistKind::None)
			return url;
		std::string body;
		if (!fetchUrl(url, expectedGen, body))
			return {};
		const std::string entry = parsePlaylist(body, kind);
		if (entry.empty())
		{
			log("audiostream: empty playlist %s", url.c_str());
			return {};
		}
		log("audiostream: playlist '%s' -> '%s'", url.c_str(), entry.c_str());
		return entry;
	}

	void stopEngine(IMFMediaEngine* engine)
	{
		if (!engine)
			return;
		engine->Pause();
		engine->SetSource(nullptr);
	}

	void workerMain()
	{
		const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool coUninit = co == S_OK || co == S_FALSE;
		if (FAILED(co) && co != RPC_E_CHANGED_MODE)
		{
			log("audiostream: CoInitializeEx failed 0x%08lX", static_cast<unsigned long>(co));
			return;
		}
		const HRESULT mf = MFStartup(MF_VERSION);
		if (FAILED(mf))
		{
			log("audiostream: MFStartup failed 0x%08lX", static_cast<unsigned long>(mf));
			if (coUninit)
				CoUninitialize();
			return;
		}

		IMFMediaEngineClassFactory* factory = nullptr;
		IMFAttributes* attrs = nullptr;
		IMFMediaEngine* engine = nullptr;
		auto* notify = new EngineNotify();

		HRESULT hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
		if (SUCCEEDED(hr))
			hr = MFCreateAttributes(&attrs, 1);
		if (SUCCEEDED(hr))
			hr = attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify);
		if (SUCCEEDED(hr))
			hr = factory->CreateInstance(MF_MEDIA_ENGINE_AUDIOONLY, attrs, &engine);
		if (FAILED(hr))
			log("audiostream: IMFMediaEngine init failed 0x%08lX", static_cast<unsigned long>(hr));
		else
			log("audiostream: IMFMediaEngine ready");

		if (attrs)
			attrs->Release();
		if (factory)
			factory->Release();

		for (;;)
		{
			bool doStop = false, doPlay = false, doVol = false, doCanPlay = false;
			std::string url;
			float vol = 1.0f;
			uint64_t gen = 0;

			{
				std::unique_lock lock(mtx);
				cv.wait(lock, [] { return exiting || hasStop || hasPlay || hasVolume || hasCanPlay; });
				if (exiting)
					break;
				doStop = std::exchange(hasStop, false);
				doPlay = std::exchange(hasPlay, false);
				doVol = std::exchange(hasVolume, false);
				doCanPlay = std::exchange(hasCanPlay, false);
				if (doPlay)
					url = pendingUrl;
				vol = targetVolume;
				gen = generation;
			}

			if (doStop && !doPlay)
			{
				stopEngine(engine);
				log("audiostream: stopped");
				continue;
			}
			if (doPlay)
			{
				stopEngine(engine);
				std::string resolved = resolvePlaylistUrl(url, gen);
				{
					std::lock_guard lock(mtx);
					if (exiting || generation != gen)
						continue;
					vol = targetVolume;
				}
				if (resolved.empty() || !engine)
					continue;
				const std::wstring wurl = toWide(resolved);
				BSTR bstr = wurl.empty() ? nullptr : SysAllocString(wurl.c_str());
				if (!bstr)
					continue;
				engine->SetVolume(double(vol));
				engine->SetAutoPlay(TRUE);
				const HRESULT srcHr = engine->SetSource(bstr);
				SysFreeString(bstr);
				const HRESULT playHr = SUCCEEDED(srcHr) ? engine->Play() : srcHr;
				log("audiostream: SetSource hr=0x%08lX Play hr=0x%08lX vol=%.2f url=%s",
					static_cast<unsigned long>(srcHr), static_cast<unsigned long>(playHr), vol, resolved.c_str());
				doVol = false;
				doCanPlay = false;
			}
			if (doVol && engine)
				engine->SetVolume(double(vol));
			if (doCanPlay && engine && active.load(std::memory_order_relaxed))
			{
				const HRESULT playHr = engine->Play();
				log("audiostream: Play on CANPLAY hr=0x%08lX", static_cast<unsigned long>(playHr));
			}
		}

		notify->alive.store(false, std::memory_order_relaxed);
		if (engine)
		{
			stopEngine(engine);
			engine->Shutdown();
			engine->Release();
		}
		notify->Release();
		MFShutdown();
		if (coUninit)
			CoUninitialize();
		log("audiostream: worker exited");
	}

	void ensureWorkerLocked()
	{
		if (!workerStarted && !exiting)
		{
			workerStarted = true;
			worker = std::thread(workerMain);
		}
	}

	void postVolumeLocked()
	{
		const float v = pausedState ? 0.0f : std::clamp(lastRadioVol * lastAtten, 0.0f, 1.0f);
		if (std::abs(v - postedVol) > 0.001f)
		{
			postedVol = v;
			targetVolume = v;
			hasVolume = true;
			cv.notify_one();
		}
	}
}

void registerHandlers(net::Client& client)
{
	client.on(net::Rpc::PlayAudioStream, [](net::BitStream& bs) {
		std::string url;
		net::Vec3 pos;
		float distance = 0.0f;
		uint8_t usePos = 0;
		if (!net::readStr<uint8_t>(bs, url) || !net::read(bs, pos) || !bs.Read(distance) || !bs.Read(usePos))
			return;
		log("audiostream: rpc play url='%s' usePos=%u dist=%.1f pos=(%.1f, %.1f, %.1f)",
			url.c_str(), unsigned(usePos), distance, pos.x, pos.y, pos.z);
		if (commands::audioMessagesEnabled())
			chat::add("Audio stream: " + url, StreamMsgColor);
		play(url, { pos.x, pos.y, pos.z }, distance, usePos != 0);
	});
	client.on(net::Rpc::StopAudioStream, [](net::BitStream&) {
		log("audiostream: rpc stop");
		stop();
	});
}

void play(const std::string& url, const game::Vec& pos, float distance, bool usePos)
{
	if (url.empty())
		return stop();
	std::lock_guard lock(mtx);
	if (exiting)
		return;
	ensureWorkerLocked();
	++generation;
	pendingUrl = url;
	streamPos = pos;
	streamDistance = distance;
	streamUsePos = usePos;
	lastAtten = usePos ? 0.0f : 1.0f;
	postedVol = pausedState ? 0.0f : std::clamp(lastRadioVol * lastAtten, 0.0f, 1.0f);
	targetVolume = postedVol;
	hasPlay = true;
	hasStop = false;
	hasVolume = false;
	hasCanPlay = false;
	active.store(true, std::memory_order_relaxed);
	volumeDirty.store(true, std::memory_order_relaxed);
	cv.notify_one();
}

void stop()
{
	if (!active.load(std::memory_order_relaxed))
		return;
	std::lock_guard lock(mtx);
	active.store(false, std::memory_order_relaxed);
	volumeDirty.store(false, std::memory_order_relaxed);
	++generation;
	hasPlay = false;
	hasStop = true;
	hasVolume = false;
	hasCanPlay = false;
	postedVol = -1.0f;
	cv.notify_one();
}

void tick(const game::Vec& listenerPos, float radioVolume)
{
	if (!active.load(std::memory_order_relaxed))
		return;
	static ULONGLONG lastTickMs = 0;
	const ULONGLONG now = GetTickCount64();
	if (!volumeDirty.exchange(false, std::memory_order_relaxed) && now - lastTickMs < VolumeUpdateMs)
		return;
	lastTickMs = now;

	std::lock_guard lock(mtx);
	if (!active.load(std::memory_order_relaxed))
		return;
	float atten = 1.0f;
	if (streamUsePos)
	{
		if (streamDistance <= 0.0f)
			atten = 0.0f;
		else
		{
			const float dx = listenerPos.x - streamPos.x;
			const float dy = listenerPos.y - streamPos.y;
			const float dz = listenerPos.z - streamPos.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			atten = std::clamp(1.0f - dist / streamDistance, 0.0f, 1.0f);
		}
	}
	lastAtten = atten;
	lastRadioVol = radioVolume;
	postVolumeLocked();
}

void setPaused(bool paused, float radioVolume)
{
	static bool lastPaused = false;
	static ULONGLONG lastCheckMs = 0;
	const ULONGLONG now = GetTickCount64();
	const bool changed = paused != lastPaused;
	if (!changed && (!active.load(std::memory_order_relaxed) || now - lastCheckMs < VolumeUpdateMs))
		return;
	lastPaused = paused;
	lastCheckMs = now;

	std::lock_guard lock(mtx);
	pausedState = paused;
	if (!active.load(std::memory_order_relaxed))
		return;
	lastRadioVol = radioVolume;
	postVolumeLocked();
}

void shutdown()
{
	std::thread toJoin;
	{
		std::lock_guard lock(mtx);
		exiting = true;
		active.store(false, std::memory_order_relaxed);
		++generation;
		if (workerStarted && worker.joinable())
			toJoin = std::move(worker);
		cv.notify_one();
	}
	if (toJoin.joinable())
		toJoin.join();
}
}
