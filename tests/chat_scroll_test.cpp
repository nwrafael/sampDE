#include "chat.hpp"
#include "chat_scroll.hpp"
#include "vehicle_audio.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace
{
int failures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++failures;
	}
}

#define CHECK(x) check((x), #x, __LINE__)

void testScrollBasicsAndClamping()
{
	using namespace sampde::chat;

	ScrollState s {};
	CHECK(s.pageSize == 10);
	CHECK(s.totalLines == 0);
	CHECK(s.maxScroll() == 0);
	CHECK(s.visibleCount() == 0);
	CHECK(s.firstVisibleIndex() == 0);
	CHECK(!s.isScrollable());
	CHECK(s.atBottom());

	// Add 10 lines (exactly 1 page): not yet scrollable.
	for (int i = 0; i < 10; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == 10);
	CHECK(s.maxScroll() == 0);
	CHECK(!s.isScrollable());
	CHECK(s.firstVisibleIndex() == 0);

	// PageUp / wheel on non-scrollable history stays clamped at 0.
	s.pageUp();
	CHECK(s.scrollOffset == 0);
	s.scrollByLines(5);
	CHECK(s.scrollOffset == 0);

	// Add 25 more lines -> 35 total, maxScroll = 25, auto-follows bottom.
	for (int i = 0; i < 25; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == 35);
	CHECK(s.maxScroll() == 25);
	CHECK(s.isScrollable());
	CHECK(s.scrollOffset == 0);
	CHECK(s.firstVisibleIndex() == 25); // shows [25..34]

	// PageUp steps by pageSize (10).
	s.pageUp();
	CHECK(s.scrollOffset == 10);
	CHECK(s.firstVisibleIndex() == 15);
	s.pageUp();
	CHECK(s.scrollOffset == 20);
	CHECK(s.firstVisibleIndex() == 5);
	s.pageUp();
	CHECK(s.scrollOffset == 25); // clamped to maxScroll
	CHECK(s.firstVisibleIndex() == 0);

	// PageDown steps back down and clamps at 0.
	s.pageDown();
	CHECK(s.scrollOffset == 15);
	s.pageDown();
	CHECK(s.scrollOffset == 5);
	s.pageDown();
	CHECK(s.scrollOffset == 0);
	CHECK(s.atBottom());

	// Mouse wheel steps (+3 up, -2 down, clamps at bounds).
	s.scrollByLines(3);
	CHECK(s.scrollOffset == 3);
	s.scrollByLines(-2);
	CHECK(s.scrollOffset == 1);
	s.scrollByLines(-10);
	CHECK(s.scrollOffset == 0);
	s.scrollByLines(100);
	CHECK(s.scrollOffset == 25);
	s.scrollToBottom();
	CHECK(s.scrollOffset == 0);
}

void testScrollPreservationOnNewMessagesAndHistoryCap()
{
	using namespace sampde::chat;

	ScrollState s {};
	for (int i = 0; i < 50; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == 50);
	CHECK(s.scrollOffset == 0);

	// Scroll up 15 lines: viewing [25..34].
	s.scrollByLines(15);
	CHECK(s.firstVisibleIndex() == 25);

	// 5 new messages arrive while scrolled up: firstVisibleIndex stays pinned at 25!
	for (int i = 0; i < 5; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == 55);
	CHECK(s.scrollOffset == 20);
	CHECK(s.firstVisibleIndex() == 25);

	// Jump back to bottom: subsequent messages auto-follow bottom.
	s.scrollToBottom();
	for (int i = 0; i < 5; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == 60);
	CHECK(s.scrollOffset == 0);
	CHECK(s.firstVisibleIndex() == 50);

	// Fill past MaxHistoryLines (1024): totalLines caps at 1024.
	for (int i = 0; i < 1200; ++i)
		s.onLineAdded();
	CHECK(s.totalLines == MaxHistoryLines);
	CHECK(MaxHistoryLines == 1024);
	CHECK(s.maxScroll() == 1014);
	CHECK(s.scrollOffset == 0);

	// Scroll up 100 lines at cap: new message evicts oldest, increments offset to keep same content in view.
	s.scrollByLines(100);
	CHECK(s.scrollOffset == 100);
	s.onLineAdded();
	CHECK(s.totalLines == MaxHistoryLines);
	CHECK(s.scrollOffset == 101);

	// At top (maxScroll), new message stays clamped to maxScroll.
	s.scrollToTop();
	CHECK(s.scrollOffset == 1014);
	s.onLineAdded();
	CHECK(s.scrollOffset == 1014);

	// PageSize clamping [10..20] and scroll clamping.
	s.setPageSize(25);
	CHECK(s.pageSize == 20);
	CHECK(s.maxScroll() == 1004);
	CHECK(s.scrollOffset == 1004);
	s.setPageSize(5);
	CHECK(s.pageSize == 10);
}

void testScrollbarThumbRatio()
{
	using namespace sampde::chat;

	ScrollState s {};
	for (int i = 0; i < 110; ++i)
		s.onLineAdded();
	CHECK(s.maxScroll() == 100);

	// Bottom -> ratio 1.0, Top -> ratio 0.0, Mid -> ratio 0.5.
	s.scrollToBottom();
	CHECK(std::fabs(s.thumbTopRatio() - 1.0f) < 1e-5f);
	s.scrollToTop();
	CHECK(std::fabs(s.thumbTopRatio() - 0.0f) < 1e-5f);
	s.setFromThumbRatio(0.5f);
	CHECK(s.scrollOffset == 50);
	CHECK(std::fabs(s.thumbTopRatio() - 0.5f) < 1e-5f);
	s.setFromThumbRatio(0.0f);
	CHECK(s.scrollOffset == 100);
	s.setFromThumbRatio(1.0f);
	CHECK(s.scrollOffset == 0);
}

void testFKeyShortcutStateTransitions()
{
	using namespace sampde::chat;

	ShortcutStates st {};

	// F7: 3-state cycle 2 (Normal) -> 1 (Light) -> 0 (Hidden) -> 2 (Normal).
	CHECK(st.chatMode == DisplayMode::Normal);
	CHECK(uint8_t(st.chatMode) == 2);
	CHECK(st.cycleChatMode() == DisplayMode::Light);
	CHECK(uint8_t(st.chatMode) == 1);
	CHECK(!st.shouldHideNativeHud(false));
	CHECK(st.cycleChatMode() == DisplayMode::Hidden);
	CHECK(uint8_t(st.chatMode) == 0);
	CHECK(st.shouldHideNativeHud(false));
	CHECK(st.cycleChatMode() == DisplayMode::Normal);
	CHECK(!st.shouldHideNativeHud(false));

	// F9: DeathWindow toggle.
	CHECK(st.deathWindowEnabled);
	CHECK(!st.toggleDeathWindow());
	CHECK(!st.deathWindowEnabled);
	CHECK(st.toggleDeathWindow());
	CHECK(st.deathWindowEnabled);

	// F1: HelpDialog toggle (blocked when a server dialog is open, toggles cleanly otherwise).
	CHECK(!st.helpDialogOpen);
	CHECK(!st.toggleHelpDialog(true));
	CHECK(!st.helpDialogOpen);
	CHECK(st.toggleHelpDialog(false));
	CHECK(st.helpDialogOpen);
	CHECK(!st.toggleHelpDialog(false));
	CHECK(!st.helpDialogOpen);

	// F5 & F10 hold + focus loss cleanup.
	st.netStatsHeld = true;
	CHECK(st.shouldHideNativeHud(false));
	st.onFocusLoss();
	CHECK(!st.netStatsHeld);
	CHECK(!st.shouldHideNativeHud(false));

	st.hudHiddenByF10 = true;
	CHECK(st.shouldHideNativeHud(false));
	st.onFocusLoss();
	CHECK(!st.hudHiddenByF10);
	CHECK(!st.shouldHideNativeHud(false));
}

void testStrictHexColorParsing()
{
	using namespace sampde::chat;

	uint32_t rgb = 0;
	// Valid 6-hex tags (upper, lower, mixed).
	CHECK(parseHexColor6("{FF00AA}", 0, rgb) && rgb == 0xFF00AAu);
	CHECK(parseHexColor6("{000000}", 0, rgb) && rgb == 0x000000u);
	CHECK(parseHexColor6("{abcdef}", 0, rgb) && rgb == 0xABCDEFu);
	CHECK(parseHexColor6("hi {12aB34}!", 3, rgb) && rgb == 0x12AB34u);

	// M-3: Reject strtoul quirks (leading spaces, +/-, 0x/0X), wrong lengths, non-hex, EOF.
	CHECK(!parseHexColor6("{  1234}", 0, rgb));
	CHECK(!parseHexColor6("{ 12345}", 0, rgb));
	CHECK(!parseHexColor6("{+12345}", 0, rgb));
	CHECK(!parseHexColor6("{-12345}", 0, rgb));
	CHECK(!parseHexColor6("{0x1234}", 0, rgb));
	CHECK(!parseHexColor6("{0X1234}", 0, rgb));
	CHECK(!parseHexColor6("{player}", 0, rgb));
	CHECK(!parseHexColor6("{12345}", 0, rgb));
	CHECK(!parseHexColor6("{1234567}", 0, rgb));
	CHECK(!parseHexColor6("{12345G}", 0, rgb));
	CHECK(!parseHexColor6("{FF00AA", 0, rgb));
	CHECK(!parseHexColor6("{FF00AA}", 1, rgb));

	// stripHexColors removes ONLY strict {RRGGBB} tags and preserves non-hex braces verbatim.
	CHECK(stripHexColors("{FF0000}Red {0x1234} {player} {+12345} {00ff00}Green")
		== "Red {0x1234} {player} {+12345} Green");
	CHECK(stripHexColors("plain text {12345} {1234567} {FF00AA")
		== "plain text {12345} {1234567} {FF00AA");
}

void testPlainTextFromSpansAndWrapping()
{
	using namespace sampde::chat;

	// plainTextFromSpans strips embedded {RRGGBB} tags by concatenating parsed spans.
	const std::string raw = "{FF0000}Hello {00FF00}world {0000FF}from sampDE";
	const std::vector<TextSpan> spans {
		TextSpan { 8, 6, 0xFF0000FFu },  // "Hello "
		TextSpan { 22, 6, 0xFF00FF00u }, // "world "
		TextSpan { 36, 11, 0xFFFF0000u } // "from sampDE"
	};
	CHECK(plainTextFromSpans(raw, spans) == "Hello world from sampDE");

	// Fixed-width monospace measure: 10px per UTF-8 byte (for ASCII tests).
	const auto mono = [](const char* b, const char* e) -> float {
		return float(e - b) * 10.0f;
	};

	// Short line fits on 1 visual line without wrapping.
	const WrappedLines single = wrapSpans(raw, spans, 0.0f, 300.0f, mono);
	CHECK(!single.hasLine2());
	CHECK(plainTextFromSpans(raw, single.line1) == "Hello world from sampDE");

	// Wrapping at 150px (15 chars) breaks at word boundary and preserves span colors.
	const WrappedLines wrapped = wrapSpans(raw, spans, 0.0f, 150.0f, mono);
	CHECK(wrapped.hasLine2());
	CHECK(plainTextFromSpans(raw, wrapped.line1) == "Hello world");
	CHECK(plainTextFromSpans(raw, wrapped.line2) == "from sampDE");
	CHECK(wrapped.line1.size() == 2);
	CHECK(wrapped.line1[0].color == 0xFF0000FFu);
	CHECK(wrapped.line1[1].color == 0xFF00FF00u);
	CHECK(wrapped.line2.size() == 1);
	CHECK(wrapped.line2[0].color == 0xFFFF0000u);

	// Timestamp offset (firstLineStartX = 110px) reduces line 1 budget and wraps earlier.
	const WrappedLines withTs = wrapSpans(raw, spans, 110.0f, 180.0f, mono);
	CHECK(withTs.hasLine2());
	CHECK(plainTextFromSpans(raw, withTs.line1) == "Hello");
	CHECK(plainTextFromSpans(raw, withTs.line2) == "world from sampDE");

	// Long unbroken word splits mid-word cleanly and caps at 2 visual lines.
	const std::string longWord = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	const std::vector<TextSpan> longSpans { TextSpan { 0, uint16_t(longWord.size()), 0xFFFFFFFFu } };
	const WrappedLines hardBreak = wrapSpans(longWord, longSpans, 0.0f, 100.0f, mono);
	CHECK(hardBreak.hasLine2());
	CHECK(plainTextFromSpans(longWord, hardBreak.line1) == "ABCDEFGHIJ");
	CHECK(plainTextFromSpans(longWord, hardBreak.line2) == "KLMNOPQRSTUVWXYZ");

	// UTF-8 multi-byte codepoints never split mid-sequence.
	const std::string utf8 = "caf\xC3\xA9\xC3\xA9"; // "caféé" (7 bytes, 5 codepoints)
	const std::vector<TextSpan> utf8Spans { TextSpan { 0, uint16_t(utf8.size()), 0xFFFFFFFFu } };
	const WrappedLines utf8Wrap = wrapSpans(utf8, utf8Spans, 0.0f, 40.0f, mono);
	CHECK(utf8Wrap.hasLine2());
	CHECK(plainTextFromSpans(utf8, utf8Wrap.line1) == "caf");
	CHECK(plainTextFromSpans(utf8, utf8Wrap.line2) == "\xC3\xA9\xC3\xA9");
}

void testWrapCacheSteadyStateAndInvalidation()
{
	using namespace sampde::chat;

	const std::string raw = "{FF0000}Hello {00FF00}world {0000FF}from sampDE";
	const std::vector<TextSpan> spans {
		TextSpan { 8, 6, 0xFF0000FFu },
		TextSpan { 22, 6, 0xFF00FF00u },
		TextSpan { 36, 11, 0xFFFF0000u }
	};
	const std::string ts = "[12:34:56] ";

	int measureCalls = 0;
	float charWidth = 10.0f;
	const auto measure = [&](const char* b, const char* e) -> float {
		++measureCalls;
		return float(e - b) * charWidth;
	};

	WrapCache cache {};
	CHECK(!cache.valid);

	// Initial population computes wrapped lines and cached span widths.
	WrapCacheKey key { 300.0f, 20.0f, 1, false };
	CHECK(cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(cache.valid);
	CHECK(measureCalls > 0);
	CHECK(cache.timestampWidth == 0.0f);
	CHECK(!cache.wrapped.hasLine2());
	CHECK(cache.wrapped.line1.size() == 3);
	CHECK(std::fabs(cache.wrapped.line1[0].width - 60.0f) < 1e-4f);
	CHECK(std::fabs(cache.wrapped.line1[1].width - 60.0f) < 1e-4f);
	CHECK(std::fabs(cache.wrapped.line1[2].width - 110.0f) < 1e-4f);

	// Steady-state frame with identical key performs zero measure calls.
	measureCalls = 0;
	CHECK(!cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls == 0);

	// Changing wrapWidth invalidates and re-wraps.
	key.wrapWidth = 150.0f;
	CHECK(cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls > 0);
	CHECK(cache.wrapped.hasLine2());
	CHECK(plainTextFromSpans(raw, cache.wrapped.line1) == "Hello world");
	CHECK(plainTextFromSpans(raw, cache.wrapped.line2) == "from sampDE");
	CHECK(std::fabs(cache.wrapped.line2[0].width - 110.0f) < 1e-4f);

	// Toggling showTimestamp invalidates and caches timestampWidth.
	measureCalls = 0;
	key.wrapWidth = 180.0f;
	key.showTimestamp = true;
	CHECK(cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls > 0);
	CHECK(std::fabs(cache.timestampWidth - 110.0f) < 1e-4f);
	CHECK(cache.wrapped.hasLine2());
	CHECK(plainTextFromSpans(raw, cache.wrapped.line1) == "Hello");
	CHECK(plainTextFromSpans(raw, cache.wrapped.line2) == "world from sampDE");

	// Steady-state with timestamp enabled: zero measure calls.
	measureCalls = 0;
	CHECK(!cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls == 0);

	// Changing fontSize invalidates.
	key.fontSize = 24.0f;
	charWidth = 12.0f;
	CHECK(cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls > 0);
	CHECK(std::fabs(cache.timestampWidth - 132.0f) < 1e-4f);

	// Bumping fontGeneration (e.g. font reload on resize/style change) invalidates.
	measureCalls = 0;
	key.fontGeneration = 2;
	CHECK(cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls > 0);

	// Steady-state again: zero measure calls.
	measureCalls = 0;
	CHECK(!cache.updateIfNeeded(raw, spans, ts, key, measure));
	CHECK(measureCalls == 0);
}

void testMouseWheelCaptureAndVehicleAudioIsolation()
{
	using namespace sampde::chat;
	using namespace sampde::audio;

	// WM_MOUSEWHEEL must NOT be captured when chat input is closed (driving radio / weapon wheel).
	CHECK(!shouldCaptureMouseWheel(false, DisplayMode::Normal, false, false, false));
	CHECK(!shouldCaptureMouseWheel(false, DisplayMode::Light, false, false, false));
	CHECK(!shouldCaptureMouseWheel(false, DisplayMode::Hidden, false, false, false));

	// WM_MOUSEWHEEL IS captured when chat input is open and chat is visible/unblocked.
	CHECK(shouldCaptureMouseWheel(true, DisplayMode::Normal, false, false, false));
	CHECK(shouldCaptureMouseWheel(true, DisplayMode::Light, false, false, false));

	// Hidden, paused, scoreboard, or menu states never capture WM_MOUSEWHEEL for chat.
	CHECK(!shouldCaptureMouseWheel(true, DisplayMode::Hidden, false, false, false));
	CHECK(!shouldCaptureMouseWheel(true, DisplayMode::Normal, true, false, false));
	CHECK(!shouldCaptureMouseWheel(true, DisplayMode::Normal, false, true, false));
	CHECK(!shouldCaptureMouseWheel(true, DisplayMode::Normal, false, false, true));

	// CAEVehicleAudioEntity::Service remote-driver isolation.
	int localPed = 0;
	int remotePed = 0;
	CHECK(!shouldMaskRemoteDriverForAudio(&localPed, &localPed, PedTypePlayer1));
	CHECK(!shouldMaskRemoteDriverForAudio(&localPed, &localPed, PedTypePlayer2));
	CHECK(shouldMaskRemoteDriverForAudio(&remotePed, &localPed, PedTypePlayer2));
	CHECK(shouldMaskRemoteDriverForAudio(&remotePed, &localPed, PedTypePlayer1));
	CHECK(!shouldMaskRemoteDriverForAudio(&remotePed, &localPed, PedTypeCivMale));
	CHECK(!shouldMaskRemoteDriverForAudio(nullptr, &localPed, PedTypePlayer2));
	CHECK(!shouldMaskRemoteDriverForAudio(&remotePed, nullptr, PedTypePlayer2));

	// Remote ped TurnOffRadioForVehicle suppression.
	CHECK(!shouldSuppressRemoteRadioShutdown(false));
	CHECK(shouldSuppressRemoteRadioShutdown(true));
}
}

int main()
{
	testScrollBasicsAndClamping();
	testScrollPreservationOnNewMessagesAndHistoryCap();
	testScrollbarThumbRatio();
	testFKeyShortcutStateTransitions();
	testStrictHexColorParsing();
	testPlainTextFromSpansAndWrapping();
	testWrapCacheSteadyStateAndInvalidation();
	testMouseWheelCaptureAndVehicleAudioIsolation();

	if (failures)
		return EXIT_FAILURE;
	std::printf("chat_scroll_test: all passed\n");
	return EXIT_SUCCESS;
}
