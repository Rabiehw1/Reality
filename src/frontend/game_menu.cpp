#include "game_menu.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace game_menu
{
namespace
{
constexpr wchar_t window_class[] = L"RealityArcadiaGameMenu";
constexpr COLORREF paper = RGB(249, 246, 241), cobalt = RGB(17, 36, 170);
constexpr COLORREF text_color = RGB(26, 26, 27), border = RGB(179, 173, 163);
enum Pad : unsigned { Guide = 1, Up = 2, Down = 4, Left = 8, Right = 16, Accept = 32, Back = 64 };
enum class Page { Game, Controllers, Settings };
enum class Action
{
	Resume, Save, Load, Controllers, Settings, Screenshot, Restart, Library,
	Back, VolumeDown, VolumeUp, SlotDown, SlotUp, Limiter
};

struct Tile
{
	Action action;
	std::wstring label;
	RECT rect;
};

struct Menu
{
	ptr_CoreDoCommand command;
	HWND window = nullptr;
	Page page = Page::Game;
	std::vector<Tile> tiles;
	size_t focus = 0;
	unsigned held = 0;
	bool finished = false;
	bool wait_for_release = false;
	Action result = Action::Resume;
};

SDL_GameController *controller_at(int i)
{
	auto *pad = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
	return pad && SDL_GameControllerGetAttached(pad) ? pad : nullptr;
}

unsigned pad_buttons()
{
	constexpr std::array controls{
		SDL_CONTROLLER_BUTTON_GUIDE, SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN,
		SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
		SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B
	};
	unsigned state = 0;
	for (int i = 0; i < SDL_NumJoysticks(); ++i)
		if (auto *pad = controller_at(i))
			for (size_t k = 0; k < controls.size(); ++k)
				if (SDL_GameControllerGetButton(pad, controls[k])) state |= 1u << k;
	return state;
}

int query(const Menu &menu, m64p_core_param parameter)
{
	int value = 0;
	menu.command(M64CMD_CORE_STATE_QUERY, parameter, &value);
	return value;
}

void layout(Menu &menu)
{
	RECT bounds{};
	GetClientRect(menu.window, &bounds);
	const LONG left = 16, right = bounds.right - 16, middle = (left + right) / 2;
	const LONG height = std::clamp((bounds.bottom - 130) / 5, 25L, 46L);
	const auto tile = [&](Action action, std::wstring label, int row, int column = -1)
	{
		const LONG top = 64 + row * (height + 8);
		menu.tiles.push_back({action, std::move(label),
			{column == 1 ? middle + 4 : left, top, column == 0 ? middle - 4 : right, top + height}});
	};
	menu.tiles.clear();

	switch (menu.page)
	{
	case Page::Game:
		tile(Action::Resume, L"Resume game", 0);
		tile(Action::Save, L"Save state", 1, 0);
		tile(Action::Load, L"Load state", 1, 1);
		tile(Action::Controllers, L"Controllers", 2, 0);
		tile(Action::Settings, L"Settings", 2, 1);
		tile(Action::Screenshot, L"Screenshot", 3, 0);
		tile(Action::Restart, L"Restart game", 3, 1);
		tile(Action::Library, L"Return to library", 4);
		break;
	case Page::Controllers:
		tile(Action::Back, L"Back to game menu", 4);
		break;
	case Page::Settings:
		tile(Action::VolumeDown, L"Volume down", 0, 0);
		tile(Action::VolumeUp, L"Volume up", 0, 1);
		tile(Action::SlotDown, L"Previous save slot", 1, 0);
		tile(Action::SlotUp, L"Next save slot", 1, 1);
		tile(Action::Limiter, query(menu, M64CORE_SPEED_LIMITER) ? L"Speed limit on" : L"Speed limit off", 2);
		tile(Action::Back, L"Back to game menu", 4);
		break;
	}
}

void fill(HDC dc, const RECT &rect, COLORREF color)
{
	const HBRUSH brush = CreateSolidBrush(color);
	FillRect(dc, &rect, brush);
	DeleteObject(brush);
}

void label(HDC dc, const std::wstring &value, RECT rect, COLORREF color, UINT format)
{
	SetTextColor(dc, color);
	DrawTextW(dc, value.c_str(), static_cast<int>(value.size()), &rect, format | DT_NOPREFIX);
}

std::wstring device_name(const char *name)
{
	if (!name) return L"Controller";
	const int size = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
	if (size <= 1) return L"Controller";
	std::wstring result(static_cast<size_t>(size), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, name, -1, result.data(), size);
	result.pop_back();
	return result;
}

void paint(Menu &menu)
{
	PAINTSTRUCT ps{};
	HDC screen = BeginPaint(menu.window, &ps);
	RECT bounds{};
	GetClientRect(menu.window, &bounds);
	HDC dc = CreateCompatibleDC(screen);
	HBITMAP bitmap = CreateCompatibleBitmap(screen, bounds.right, bounds.bottom);
	const auto old_bitmap = SelectObject(dc, bitmap);
	fill(dc, bounds, paper);
	SetBkMode(dc, TRANSPARENT);
	const auto font = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
	const auto single = DT_SINGLELINE | DT_VCENTER;
	const wchar_t *title = menu.page == Page::Controllers ? L"Controllers" :
	                       menu.page == Page::Settings ? L"Settings" : L"Game menu";
	label(dc, title, {16, 8, bounds.right - 48, 32}, text_color, single);
	label(dc, L"\u00d7", {bounds.right - 40, 8, bounds.right - 12, 32}, text_color, single | DT_CENTER);
	label(dc, L"ARCADIA / REALITY", {16, 32, bounds.right - 16, 55}, RGB(98, 98, 98), single);
	for (size_t i = 0; i < menu.tiles.size(); ++i)
	{
		const Tile &tile = menu.tiles[i];
		const bool selected = i == menu.focus;
		fill(dc, tile.rect, selected ? cobalt : border);
		RECT inner = tile.rect;
		InflateRect(&inner, -1, -1);
		if (!selected) fill(dc, inner, paper);
		inner.left += 12;
		label(dc, tile.label, inner, selected ? RGB(255, 255, 255) :
		      tile.action == Action::Library ? cobalt : text_color, single | DT_END_ELLIPSIS);
	}
	if (menu.page == Page::Controllers)
	{
		LONG y = 64;
		for (int i = 0; i < SDL_NumJoysticks() && y + 24 <= menu.tiles.front().rect.top; ++i)
			if (auto *pad = controller_at(i))
			{
				label(dc, device_name(SDL_GameControllerName(pad)), {16, y, bounds.right - 16, y + 24},
				      text_color, single | DT_END_ELLIPSIS);
				y += 24;
			}
		if (y == 64)
			label(dc, L"No gamepad connected", {16, y, bounds.right - 16, y + 24}, text_color, single);
		label(dc, L"Configure button mappings in Arcadia's Reality controller settings.",
		      {16, y + 25, bounds.right - 16, menu.tiles.front().rect.top}, text_color, DT_WORDBREAK);
	}
	if (menu.page == Page::Settings)
	{
		const auto status = L"Volume " + std::to_wstring(query(menu, M64CORE_AUDIO_VOLUME)) + L"%   Save slot " +
		                    std::to_wstring(query(menu, M64CORE_SAVESTATE_SLOT));
		label(dc, status, {16, menu.tiles[4].rect.bottom, bounds.right - 16, menu.tiles.back().rect.top},
		      text_color, single);
	}
	label(dc, L"D-pad Move    A Select    B Back", {16, bounds.bottom - 29, bounds.right - 16, bounds.bottom},
	      RGB(98, 98, 98), single);
	BitBlt(screen, 0, 0, bounds.right, bounds.bottom, dc, 0, 0, SRCCOPY);
	SelectObject(dc, font);
	SelectObject(dc, old_bitmap);
	DeleteObject(bitmap);
	DeleteDC(dc);
	EndPaint(menu.window, &ps);
}

void redraw(Menu &menu)
{
	InvalidateRect(menu.window, nullptr, FALSE);
}

void change_page(Menu &menu, Page page, size_t focus = 0)
{
	menu.page = page;
	menu.focus = focus;
	layout(menu);
	redraw(menu);
}

void finish(Menu &menu, Action action)
{
	menu.result = action;
	menu.wait_for_release = true;
}

void activate(Menu &menu, Action action)
{
	switch (action)
	{
	case Action::Controllers: change_page(menu, Page::Controllers); return;
	case Action::Settings: change_page(menu, Page::Settings); return;
	case Action::Back: change_page(menu, Page::Game, menu.page == Page::Controllers ? 3 : 4); return;
	case Action::VolumeDown:
	case Action::VolumeUp:
	{
		int value = std::clamp(query(menu, M64CORE_AUDIO_VOLUME) + (action == Action::VolumeUp ? 10 : -10), 0, 100);
		menu.command(M64CMD_CORE_STATE_SET, M64CORE_AUDIO_VOLUME, &value);
		break;
	}
	case Action::SlotDown:
	case Action::SlotUp:
	{
		const int slot = (query(menu, M64CORE_SAVESTATE_SLOT) + (action == Action::SlotUp ? 1 : 9)) % 10;
		menu.command(M64CMD_STATE_SET_SLOT, slot, nullptr);
		break;
	}
	case Action::Limiter:
	{
		int value = !query(menu, M64CORE_SPEED_LIMITER);
		menu.command(M64CMD_CORE_STATE_SET, M64CORE_SPEED_LIMITER, &value);
		break;
	}
	default: finish(menu, action); return;
	}
	layout(menu);
	redraw(menu);
}

void navigate(Menu &menu, unsigned pressed)
{
	if (pressed & Guide) { finish(menu, Action::Resume); return; }
	if (pressed & Back)
	{
		activate(menu, menu.page == Page::Game ? Action::Resume : Action::Back);
		return;
	}
	if (pressed & Accept) { activate(menu, menu.tiles[menu.focus].action); return; }
	const RECT current = menu.tiles[menu.focus].rect;
	long best = LONG_MAX;
	for (size_t i = 0; i < menu.tiles.size(); ++i)
	{
		const RECT candidate = menu.tiles[i].rect;
		const long dx = candidate.left - current.left, dy = candidate.top - current.top;
		const bool vertical = (pressed & (Up | Down)) != 0;
		const bool match = vertical ? ((pressed & Down) ? dy > 0 : dy < 0) :
		                  dy == 0 && ((pressed & Right) ? dx > 0 : (pressed & Left) && dx < 0);
		if (!match) continue;
		const long cost = vertical ? 1000 * std::abs(dy) + std::abs(dx) : std::abs(dx);
		if (cost < best) { best = cost; menu.focus = i; }
	}
	if (best != LONG_MAX) redraw(menu);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_NCCREATE)
	{
		const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
		auto *menu = static_cast<Menu *>(create->lpCreateParams);
		menu->window = window;
		SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(menu));
	}
	auto *menu = reinterpret_cast<Menu *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!menu) return DefWindowProcW(window, message, wparam, lparam);
	switch (message)
	{
	case WM_PAINT: paint(*menu); return 0;
	case WM_ERASEBKGND: return 1;
	case WM_CLOSE: finish(*menu, Action::Resume); return 0;
	case WM_KEYDOWN:
		if (menu->wait_for_release) return 0;
		if (lparam & (1L << 30)) return 0;
		switch (wparam)
		{
		case VK_UP: navigate(*menu, Up); break;
		case VK_DOWN: navigate(*menu, Down); break;
		case VK_LEFT: navigate(*menu, Left); break;
		case VK_RIGHT: navigate(*menu, Right); break;
		case VK_RETURN: case VK_SPACE: navigate(*menu, Accept); break;
		case VK_ESCAPE: navigate(*menu, Back); break;
		case VK_F2: navigate(*menu, Guide); break;
		}
		return 0;
	case WM_LBUTTONUP:
	{
		const POINT mouse{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
		if (menu->wait_for_release) return 0;
		RECT bounds{};
		GetClientRect(window, &bounds);
		const RECT close{bounds.right - 40, 8, bounds.right - 12, 32};
		if (PtInRect(&close, mouse)) { finish(*menu, Action::Resume); return 0; }
		for (const Tile &tile : menu->tiles)
			if (PtInRect(&tile.rect, mouse)) { activate(*menu, tile.action); break; }
		return 0;
	}
	}
	return DefWindowProcW(window, message, wparam, lparam);
}

void open(HWND parent, unsigned held, ptr_CoreDoCommand command)
{
	const HINSTANCE instance = GetModuleHandleW(nullptr);
	WNDCLASSW wc{};
	wc.hInstance = instance;
	wc.lpfnWndProc = window_proc;
	wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
	wc.lpszClassName = window_class;
	if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

	RECT owner{};
	GetClientRect(parent, &owner);
	POINT origin{};
	ClientToScreen(parent, &origin);
	const int width = std::min(700L, owner.right - 16);
	const int height = std::min(402L, owner.bottom - 16);
	if (width < 280 || height < 292) return;

	Menu menu{command};
	menu.held = held;
	HWND panel = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, L"Reality Game menu", WS_POPUP | WS_BORDER,
	                            origin.x + (owner.right - width) / 2, origin.y + (owner.bottom - height) / 2,
	                            width, height, parent, nullptr, instance, &menu);
	if (!panel) return;
	layout(menu);
	EnableWindow(parent, FALSE);
	ShowWindow(panel, SW_SHOW);
	SetFocus(panel);

	// Holding at the frame boundary pauses the guest throughout the menu.
	while (!menu.finished && IsWindow(parent))
	{
		MSG message{};
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
		{
			if (message.message == WM_QUIT)
			{
				PostQuitMessage(static_cast<int>(message.wParam));
				menu.result = Action::Library;
				menu.finished = true;
				break;
			}
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
		SDL_GameControllerUpdate();
		const unsigned current = pad_buttons();
		if (menu.wait_for_release)
			menu.finished = !(current & (Accept | Back | Guide));
		else if (GetForegroundWindow() == panel)
			navigate(menu, current & ~menu.held);
		menu.held = current;
		if (!menu.finished) MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
	}

	EnableWindow(parent, TRUE);
	DestroyWindow(panel);
	SetActiveWindow(parent);
	SetFocus(parent);

	switch (menu.result)
	{
	case Action::Save:       command(M64CMD_STATE_SAVE, 0, nullptr); break;
	case Action::Load:       command(M64CMD_STATE_LOAD, 0, nullptr); break;
	case Action::Screenshot: command(M64CMD_TAKE_NEXT_SCREENSHOT, 0, nullptr); break;
	case Action::Restart:    command(M64CMD_RESET, 0, nullptr); break;
	case Action::Library:    command(M64CMD_STOP, 0, nullptr); break;
	default: break;
	}
}
} // namespace

void poll(ptr_CoreDoCommand command)
{
	static bool held_last_frame = false;
	SDL_PumpEvents();
	SDL_Window *window = SDL_GetKeyboardFocus();
	const unsigned held = pad_buttons();
	const bool trigger = (held & Guide) || SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F2];
	const bool opening = trigger && !held_last_frame;
	held_last_frame = trigger;
	if (!window || !opening) return;

	SDL_SysWMinfo info{};
	SDL_VERSION(&info.version);
	if (SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_WINDOWS)
		open(info.info.win.window, held, command);
}
} // namespace game_menu
