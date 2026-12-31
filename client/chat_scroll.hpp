#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

// Pure-logic chat scroll, history, and F-key UI state transitions (shared with unit tests).
namespace sampde::chat
{
constexpr size_t MaxHistoryLines = 1024;
constexpr size_t MinPageSize = 10;
constexpr size_t MaxPageSize = 20;

// Matches samp.dll CChat::m_nMode (0x100612C0): 2 = Normal (outlined), 1 = Light (no outline), 0 = Hidden (hides HUD).
enum class DisplayMode : uint8_t
{
	Hidden = 0,
	Light = 1,
	Normal = 2,
};

constexpr DisplayMode nextDisplayMode(DisplayMode mode) noexcept
{
	switch (mode)
	{
	case DisplayMode::Normal: return DisplayMode::Light;
	case DisplayMode::Light: return DisplayMode::Hidden;
	case DisplayMode::Hidden: return DisplayMode::Normal;
	}
	return DisplayMode::Normal;
}

struct ScrollState
{
	size_t totalLines = 0;
	size_t pageSize = MinPageSize;
	// Lines scrolled upward from the newest message: 0 = pinned at bottom, maxScroll() = at oldest message.
	size_t scrollOffset = 0;

	constexpr size_t maxScroll() const noexcept
	{
		return totalLines > pageSize ? totalLines - pageSize : 0;
	}

	constexpr size_t visibleCount() const noexcept
	{
		return std::min(pageSize, totalLines);
	}

	constexpr size_t firstVisibleIndex() const noexcept
	{
		const size_t count = visibleCount();
		const size_t clamped = std::min(scrollOffset, maxScroll());
		return totalLines - count - clamped;
	}

	constexpr bool isScrollable() const noexcept
	{
		return totalLines > pageSize;
	}

	constexpr bool atBottom() const noexcept
	{
		return scrollOffset == 0;
	}

	constexpr void clamp() noexcept
	{
		scrollOffset = std::min(scrollOffset, maxScroll());
	}

	constexpr void setPageSize(size_t size) noexcept
	{
		pageSize = std::clamp(size, MinPageSize, MaxPageSize);
		clamp();
	}

	// Called when a new line is appended (evicting the oldest when totalLines == maxHistory).
	// Preserves the user's visible window when scrolled up; auto-follows bottom when scrollOffset == 0.
	constexpr void onLineAdded(size_t maxHistory = MaxHistoryLines) noexcept
	{
		if (totalLines < maxHistory)
			++totalLines;
		if (scrollOffset > 0)
			++scrollOffset;
		clamp();
	}

	constexpr void pageUp() noexcept
	{
		scrollOffset = std::min(scrollOffset + pageSize, maxScroll());
	}

	constexpr void pageDown() noexcept
	{
		scrollOffset = scrollOffset > pageSize ? scrollOffset - pageSize : 0;
	}

	// Positive deltaLines scrolls UP (older messages); negative scrolls DOWN (newer messages).
	constexpr void scrollByLines(int deltaLines) noexcept
	{
		if (deltaLines > 0)
			scrollOffset = std::min(scrollOffset + size_t(deltaLines), maxScroll());
		else if (deltaLines < 0)
		{
			const size_t down = size_t(-int64_t(deltaLines));
			scrollOffset = scrollOffset > down ? scrollOffset - down : 0;
		}
	}

	constexpr void scrollToBottom() noexcept
	{
		scrollOffset = 0;
	}

	constexpr void scrollToTop() noexcept
	{
		scrollOffset = maxScroll();
	}

	// Maps scrollOffset to [0.0 (top/oldest) .. 1.0 (bottom/newest)] for scrollbar thumb positioning.
	constexpr float thumbTopRatio() const noexcept
	{
		const size_t maxS = maxScroll();
		if (maxS == 0)
			return 1.0f;
		const size_t clamped = std::min(scrollOffset, maxS);
		return float(maxS - clamped) / float(maxS);
	}

	// Sets scrollOffset from a scrollbar thumb top ratio in [0.0 (top/oldest) .. 1.0 (bottom/newest)].
	void setFromThumbRatio(float topRatio) noexcept
	{
		const size_t maxS = maxScroll();
		if (maxS == 0)
		{
			scrollOffset = 0;
			return;
		}
		const float r = std::clamp(topRatio, 0.0f, 1.0f);
		const size_t fromTop = size_t(std::lround(double(r) * double(maxS)));
		scrollOffset = fromTop >= maxS ? 0 : maxS - fromTop;
	}
};

// Pure-logic state machine for SA-MP F1/F5/F7/F9/F10 shortcut transitions.
struct ShortcutStates
{
	DisplayMode chatMode = DisplayMode::Normal;
	bool deathWindowEnabled = true;
	bool helpDialogOpen = false;
	bool netStatsHeld = false;
	bool hudHiddenByF10 = false;

	constexpr DisplayMode cycleChatMode() noexcept
	{
		return chatMode = nextDisplayMode(chatMode);
	}

	constexpr bool toggleDeathWindow() noexcept
	{
		return deathWindowEnabled = !deathWindowEnabled;
	}

	// Matches samp.dll CHelpDialog::Show: only opens when no server dialog is active; toggles off if already open.
	constexpr bool toggleHelpDialog(bool serverDialogOpen) noexcept
	{
		if (helpDialogOpen)
		{
			helpDialogOpen = false;
			return false;
		}
		if (serverDialogOpen)
			return false;
		helpDialogOpen = true;
		return true;
	}

	// Matches samp.dll Render2DStuff (0x10075730) CGame::DisplayHud(0) conditions.
	constexpr bool shouldHideNativeHud(bool scoreboardOpen) const noexcept
	{
		return hudHiddenByF10 || netStatsHeld || scoreboardOpen || chatMode == DisplayMode::Hidden;
	}

	constexpr void onFocusLoss() noexcept
	{
		netStatsHeld = false;
		hudHiddenByF10 = false;
	}
};

// Matches samp.dll WndProc (0x10061650): WM_MOUSEWHEEL only scrolls chat when chat input is open
// and the chat HUD is visible, so vehicle radio and weapon wheel scrolling are never swallowed
// during gameplay by a hidden cursor resting over the chat rectangle.
constexpr bool shouldCaptureMouseWheel(
	bool inputOpen, DisplayMode mode, bool paused, bool scoreboardActive, bool menuActive) noexcept
{
	return inputOpen && mode != DisplayMode::Hidden && !paused && !scoreboardActive && !menuActive;
}
}
