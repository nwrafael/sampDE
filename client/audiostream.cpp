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

	std::mutex mtx;
	std::condition_variable cv;
	std::thread worker;
	bool workerStarted = false;
	bool exiting = false;

	std::atomic<bool> active { false };
	std::atomic<bool> volumeDirty { false };
	std::atomic<bool> proxyDisabled { false };
	std::atomic<bool> logUrls { false };
	uint64_t generation = 0;
	bool hasPlay = false;
	bool hasStop = false;
	bool hasVolume = false;
	bool hasBalance = false;
	bool hasCanPlay = false;
	std::string pendingUrl;
	float targetVolume = 1.0f;
	float targetBalance = 0.0f;
	float postedBalance = 0.0f;

	class EngineNotify final : public IMFMediaEngineNotify
	{
	public:
		std::atomic<bool> alive { true };
		std::atomic<uint64_t> streamGen { 0 };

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
			{
				log("audiostream: MF error %llu hr=0x%08lX", static_cast<unsigned long long>(param1), static_cast<unsigned long>(param2));
				std::lock_guard lock(mtx);
				if (streamGen.load(std::memory_order_relaxed) == generation)
					active.store(false, std::memory_order_relaxed);
			}
			else if (event == MF_MEDIA_ENGINE_EVENT_ENDED)
			{
				std::lock_guard lock(mtx);
				if (streamGen.load(std::memory_order_relaxed) == generation)
					active.store(false, std::memory_order_relaxed);
			}
			else if (event == MF_MEDIA_ENGINE_EVENT_CANPLAY && active.load(std::memory_order_relaxed))
			{
				std::lock_guard lock(mtx);
				if (streamGen.load(std::memory_order_relaxed) == generation)
				{
					hasCanPlay = true;
					cv.notify_one();
				}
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

	// Enforce a strict http:// or https:// scheme allowlist before passing any URL to WinHTTP or Media Foundation,
	// blocking file://, UNC paths (\\host\share), local paths, javascript:, and control-character smuggling.
	bool isAllowedHttpUrl(std::string_view url)
	{
		if (url.empty())
			return false;
		for (unsigned char c : url)
		{
			if (c <= 0x20 || c == 0x7F || c == '\\')
				return false;
		}
		const bool hasHttp = url.size() > 7 && iequals(url.substr(0, 7), "http://");
		const bool hasHttps = url.size() > 8 && iequals(url.substr(0, 8), "https://");
		if (!hasHttp && !hasHttps)
			return false;
		const std::wstring wurl = toWide(url);
		if (wurl.empty())
			return false;
		URL_COMPONENTS uc {};
		uc.dwStructSize = sizeof(uc);
		uc.dwHostNameLength = DWORD(-1);
		uc.dwUrlPathLength = DWORD(-1);
		uc.dwExtraInfoLength = DWORD(-1);
		if (!WinHttpCrackUrl(wurl.c_str(), DWORD(wurl.size()), 0, &uc))
			return false;
		return (uc.nScheme == INTERNET_SCHEME_HTTP || uc.nScheme == INTERNET_SCHEME_HTTPS) && uc.dwHostNameLength > 0;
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

		const DWORD accessType = proxyDisabled.load(std::memory_order_relaxed) ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY;
		HINTERNET session = WinHttpOpen(L"sampDE/1.0", accessType, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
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
		if (!isAllowedHttpUrl(url))
		{
			log("audiostream: rejected disallowed URL scheme %s", url.c_str());
			return {};
		}
		const PlaylistKind kind = detectPlaylist(url);
		if (kind == PlaylistKind::None)
			return url;
		std::string body;
		if (!fetchUrl(url, expectedGen, body))
			return {};
		std::string entry = parsePlaylist(body, kind);
		if (entry.empty())
		{
			log("audiostream: empty playlist %s", url.c_str());
			return {};
		}
		if (!isAllowedHttpUrl(entry) && entry.find("://") == std::string::npos)
		{
			if (const size_t schemeEnd = url.find("://"); schemeEnd != std::string::npos)
			{
				if (entry.front() == '/')
				{
					const size_t hostEnd = url.find('/', schemeEnd + 3);
					entry = (hostEnd != std::string::npos ? url.substr(0, hostEnd) : url) + entry;
				}
				else
				{
					const size_t lastSlash = url.rfind('/');
					const std::string base = (lastSlash != std::string::npos && lastSlash > schemeEnd + 2)
						? url.substr(0, lastSlash + 1)
						: url + "/";
					entry = base + entry;
				}
			}
		}
		if (!isAllowedHttpUrl(entry))
		{
			log("audiostream: rejected disallowed playlist entry %s", entry.c_str());
			return {};
		}
		return entry;
	}

	void stopEngine(IMFMediaEngine* engine, bool& hasSource)
	{
		if (!engine || !hasSource)
			return;
		hasSource = false;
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
		IMFMediaEngineEx* engineEx = nullptr;
		auto* notify = new EngineNotify();

		HRESULT hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
		if (SUCCEEDED(hr))
			hr = MFCreateAttributes(&attrs, 1);
		if (SUCCEEDED(hr))
			hr = attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify);
		if (SUCCEEDED(hr))
			hr = factory->CreateInstance(MF_MEDIA_ENGINE_AUDIOONLY, attrs, &engine);
		if (SUCCEEDED(hr) && engine)
			engine->QueryInterface(IID_PPV_ARGS(&engineEx));
		if (FAILED(hr))
			log("audiostream: IMFMediaEngine init failed 0x%08lX", static_cast<unsigned long>(hr));

		if (attrs)
			attrs->Release();
		if (factory)
			factory->Release();

		bool hasSource = false;
		for (;;)
		{
			bool doStop = false, doPlay = false, doVol = false, doBal = false, doCanPlay = false;
			std::string url;
			float vol = 1.0f;
			float bal = 0.0f;
			uint64_t gen = 0;

			{
				std::unique_lock lock(mtx);
				cv.wait(lock, [] { return exiting || hasStop || hasPlay || hasVolume || hasBalance || hasCanPlay; });
				if (exiting)
					break;
				doStop = std::exchange(hasStop, false);
				doPlay = std::exchange(hasPlay, false);
				doVol = std::exchange(hasVolume, false);
				doBal = std::exchange(hasBalance, false);
				doCanPlay = std::exchange(hasCanPlay, false);
				if (doPlay)
					url = pendingUrl;
				vol = targetVolume;
				bal = targetBalance;
				gen = generation;
			}

			if (doStop && !doPlay)
			{
				notify->streamGen.store(0, std::memory_order_relaxed);
				stopEngine(engine, hasSource);
				continue;
			}
			if (doPlay)
			{
				notify->streamGen.store(0, std::memory_order_relaxed);
				stopEngine(engine, hasSource);
				std::string resolved = resolvePlaylistUrl(url, gen);
				{
					std::lock_guard lock(mtx);
					if (exiting || generation != gen)
						continue;
					vol = targetVolume;
				}
				if (resolved.empty() || !isAllowedHttpUrl(resolved) || !engine)
				{
					std::lock_guard lock(mtx);
					if (generation == gen)
						active.store(false, std::memory_order_relaxed);
					continue;
				}
				const std::wstring wurl = toWide(resolved);
				BSTR bstr = wurl.empty() ? nullptr : SysAllocString(wurl.c_str());
				if (!bstr)
				{
					std::lock_guard lock(mtx);
					if (generation == gen)
						active.store(false, std::memory_order_relaxed);
					continue;
				}
				notify->streamGen.store(gen, std::memory_order_relaxed);
				engine->SetVolume(double(vol));
				if (engineEx)
					engineEx->SetBalance(double(bal));
				engine->SetAutoPlay(TRUE);
				const HRESULT srcHr = engine->SetSource(bstr);
				SysFreeString(bstr);
				hasSource = SUCCEEDED(srcHr);
				const HRESULT playHr = hasSource ? engine->Play() : srcHr;
				if (FAILED(srcHr))
				{
					std::lock_guard lock(mtx);
					if (generation == gen)
						active.store(false, std::memory_order_relaxed);
				}
				log("audiostream: SetSource hr=0x%08lX Play hr=0x%08lX vol=%.2f url=%s",
					static_cast<unsigned long>(srcHr), static_cast<unsigned long>(playHr), vol, resolved.c_str());
				doVol = false;
				doBal = false;
				doCanPlay = false;
			}
			if (doVol && engine)
				engine->SetVolume(double(vol));
			if (doBal && engineEx)
				engineEx->SetBalance(double(bal));
			if (doCanPlay && engine && active.load(std::memory_order_relaxed))
			{
				engine->Play(); // Wine's media engine stalls at CANPLAY despite SetAutoPlay
			}
		}

		notify->alive.store(false, std::memory_order_relaxed);
		if (engineEx)
			engineEx->Release();
		if (engine)
		{
			stopEngine(engine, hasSource);
			engine->Shutdown();
			engine->Release();
		}
		notify->Release();
		MFShutdown();
		if (coUninit)
			CoUninitialize();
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
		if (commands::audioMessagesEnabled() || logUrls.load(std::memory_order_relaxed))
			chat::add("Audio stream: " + url, StreamMsgColor);
		if (logUrls.load(std::memory_order_relaxed))
			log("audiostream: URL %s (pos=%.1f,%.1f,%.1f dist=%.1f usePos=%u)", url.c_str(), pos.x, pos.y, pos.z, distance, usePos);
		play(url, { pos.x, pos.y, pos.z }, distance, usePos != 0);
	});
	client.on(net::Rpc::StopAudioStream, [](net::BitStream&) {
		stop();
	});
}

void play(const std::string& url, const game::Vec& pos, float distance, bool usePos)
{
	if (url.empty())
		return stop();
	if (!isAllowedHttpUrl(url))
	{
		log("audiostream: rejected disallowed URL %s", url.c_str());
		return stop();
	}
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
	postedBalance = targetBalance = 0.0f;
	hasPlay = true;
	hasStop = false;
	hasVolume = false;
	hasBalance = false;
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
	hasBalance = false;
	hasCanPlay = false;
	postedVol = -1.0f;
	postedBalance = targetBalance = 0.0f;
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

	// SA-MP silences GTA's in-vehicle radio while an HTTP audio stream is active.
	game::command(0x041E, { 12 }); // SET_RADIO_CHANNEL: 12 = Radio Off

	float camRightX = 1.0f, camRightY = 0.0f, camRightZ = 0.0f;
	bool hasCamRight = false;
	if (const uint8_t* cam = game::activeCam())
	{
		const auto* front = reinterpret_cast<const float*>(cam + 0x110);
		if (std::isfinite(front[0]) && std::isfinite(front[1]))
		{
			const float rx = front[1], ry = -front[0]; // right = forward x (0,0,1)
			const float rlen = std::hypot(rx, ry);
			if (rlen > 1e-4f)
			{
				camRightX = rx / rlen, camRightY = ry / rlen, camRightZ = 0.0f;
				hasCamRight = true;
			}
		}
	}

	std::lock_guard lock(mtx);
	if (!active.load(std::memory_order_relaxed))
		return;
	float atten = 1.0f;
	float balance = 0.0f;
	if (streamUsePos)
	{
		if (streamDistance <= 0.0f)
			atten = 0.0f;
		else
		{
			const float dx = streamPos.x - listenerPos.x;
			const float dy = streamPos.y - listenerPos.y;
			const float dz = streamPos.z - listenerPos.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			atten = std::clamp(1.0f - dist / streamDistance, 0.0f, 1.0f);
			if (hasCamRight && dist > 1e-3f)
			{
				const float pan = (dx * camRightX + dy * camRightY + dz * camRightZ) / dist;
				balance = std::clamp(pan, -1.0f, 1.0f);
			}
		}
	}
	lastAtten = atten;
	lastRadioVol = radioVolume;
	if (std::abs(balance - postedBalance) > 0.01f)
	{
		postedBalance = balance;
		targetBalance = balance;
		hasBalance = true;
		cv.notify_one();
	}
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

void setProxyDisabled(bool disabled)
{
	proxyDisabled.store(disabled, std::memory_order_relaxed);
}

bool logUrlsEnabled()
{
	return logUrls.load(std::memory_order_relaxed);
}

void setLogUrlsEnabled(bool enabled)
{
	logUrls.store(enabled, std::memory_order_relaxed);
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
