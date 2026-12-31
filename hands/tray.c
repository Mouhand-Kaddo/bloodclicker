#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "tray.h"

enum { REFRESH = WM_APP + 1, FROM_ICON, SHOW_WINDOW, SAY, FINISH };
enum { ICON_ID = 1, RETRY_TIMER = 1, RETRY_MS = 2000, READY_MS = 3000, KEY_CHARS = 64, TIP_CHARS = 128, TEXT_CHARS = 200, ALERT_CHARS = 500 };

static const wchar_t CLASS_NAME[] = L"BloodclickerTray";
static const wchar_t MUTEX_NAME[] = L"Local\\Bloodclicker window";

struct look {
    bool shown;
    bool beating;
    wchar_t key[KEY_CHARS];
    wchar_t tip[TIP_CHARS];
};

static SRWLOCK guard = SRWLOCK_INIT;
static struct look wanted;
static wchar_t message[TEXT_CHARS];
static atomic_uint asks;
static atomic_bool is_up;
static HWND host;
static HANDLE thread;
static HANDLE ready;
static HANDLE ending;
static HANDLE only_one;
static HICON still_icon;
static HICON beating_icon;
static UINT taskbar_created;

static void copy_text(wchar_t *into, int room, const uint8_t *text, size_t length) {
    int most = length < (size_t)room ? (int)length : room - 1;
    while (most > 0 && (size_t)most < length && (text[most] & 0xc0) == 0x80) most--;
    int wrote = most > 0 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, most, into, room - 1) : 0;
    into[wrote > 0 ? wrote : 0] = 0;
}

static struct look read_wanted(void) {
    AcquireSRWLockShared(&guard);
    struct look now = wanted;
    ReleaseSRWLockShared(&guard);
    return now;
}

static uint32_t blend(uint32_t over, uint32_t under, float share) {
    uint32_t mixed = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        float value = (float)((over >> shift) & 0xff) * share + (float)((under >> shift) & 0xff) * (1.0f - share);
        mixed |= (uint32_t)(value + 0.5f) << shift;
    }
    return mixed;
}

static float covered(float x, float y, float middle, float radius) {
    float dx = x + 0.5f - middle, dy = y + 0.5f - middle;
    float inside = (radius * radius - dx * dx - dy * dy) / (2.0f * radius) + 0.5f;
    return inside < 0.0f ? 0.0f : inside > 1.0f ? 1.0f : inside;
}

static void draw_dot(uint32_t *pixels, int size) {
    const uint32_t green = 0xff3fd46b, dark = 0xff120f0d;
    float radius = (float)size * 0.2f, ring = (float)size * 0.27f, middle = (float)size - ring;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            uint32_t *pixel = &pixels[y * size + x];
            *pixel = blend(dark, *pixel, covered((float)x, (float)y, middle, ring));
            *pixel = blend(green, *pixel, covered((float)x, (float)y, middle, radius));
        }
    }
}

static HICON with_dot(HICON base, int size) {
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = size, .biHeight = -size, .biPlanes = 1, .biBitCount = 32}};
    uint32_t *pixels = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP color = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0) : NULL;
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    HICON made = NULL;
    if (color && mask) {
        HGDIOBJ before = SelectObject(dc, color);
        DrawIconEx(dc, 0, 0, base, size, size, 0, NULL, DI_NORMAL);
        GdiFlush();
        draw_dot(pixels, size);
        SelectObject(dc, before);
        ICONINFO parts = {.fIcon = TRUE, .hbmMask = mask, .hbmColor = color};
        made = CreateIconIndirect(&parts);
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    if (dc) DeleteDC(dc);
    return made;
}

static void load_icons(void) {
    int size = GetSystemMetrics(SM_CXSMICON);
    still_icon = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_SHARED);
    if (!still_icon) still_icon = LoadIconW(NULL, IDI_APPLICATION);
    beating_icon = with_dot(still_icon, size);
}

static NOTIFYICONDATAW icon_data(const struct look *now) {
    NOTIFYICONDATAW data = {.cbSize = sizeof(data), .hWnd = host, .uID = ICON_ID, .uVersion = NOTIFYICON_VERSION_4};
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = FROM_ICON;
    data.hIcon = now->beating && beating_icon ? beating_icon : still_icon;
    lstrcpynW(data.szTip, now->tip, ARRAYSIZE(data.szTip));
    return data;
}

static void take_down(void) {
    struct look nothing = {0};
    NOTIFYICONDATAW data = icon_data(&nothing);
    if (atomic_exchange(&is_up, false)) Shell_NotifyIconW(NIM_DELETE, &data);
}

static void refresh(void) {
    struct look now = read_wanted();
    KillTimer(host, RETRY_TIMER);
    if (!now.shown) {
        take_down();
        return;
    }
    NOTIFYICONDATAW data = icon_data(&now);
    if (atomic_load(&is_up) && Shell_NotifyIconW(NIM_MODIFY, &data)) return;
    bool added = Shell_NotifyIconW(NIM_ADD, &data);
    if (added) Shell_NotifyIconW(NIM_SETVERSION, &data);
    atomic_store(&is_up, added);
    if (!added) SetTimer(host, RETRY_TIMER, RETRY_MS, NULL);
}

static void say(void) {
    struct look now = read_wanted();
    if (!atomic_load(&is_up)) return;
    NOTIFYICONDATAW data = icon_data(&now);
    data.uFlags |= NIF_INFO;
    data.dwInfoFlags = NIIF_USER | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    lstrcpynW(data.szInfoTitle, L"Bloodclicker", ARRAYSIZE(data.szInfoTitle));
    AcquireSRWLockShared(&guard);
    lstrcpynW(data.szInfo, message, ARRAYSIZE(data.szInfo));
    ReleaseSRWLockShared(&guard);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

static void open_menu(int x, int y) {
    struct look now = read_wanted();
    wchar_t go[KEY_CHARS + 16];
    wsprintfW(go, now.beating ? L"&Stop\t%s" : L"&Start\t%s", now.key);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, BLOODCLICKER_ASK_OPEN, L"&Open Bloodclicker");
    AppendMenuW(menu, MF_STRING, BLOODCLICKER_ASK_GO, go);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, BLOODCLICKER_ASK_QUIT, L"&Quit");
    SetMenuDefaultItem(menu, BLOODCLICKER_ASK_OPEN, FALSE);
    SetForegroundWindow(host);
    UINT flags = TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN);
    atomic_fetch_or(&asks, (unsigned)TrackPopupMenuEx(menu, flags, x, y, host, NULL));
    PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

static LRESULT CALLBACK receive(HWND window, UINT what, WPARAM wide, LPARAM lng) {
    if (what == taskbar_created && taskbar_created) {
        atomic_store(&is_up, false);
        refresh();
        return 0;
    }
    switch (what) {
        case REFRESH: refresh(); return 0;
        case SAY: say(); return 0;
        case SHOW_WINDOW: atomic_fetch_or(&asks, BLOODCLICKER_ASK_OPEN); return 0;
        case FINISH: DestroyWindow(window); return 0;
        case WM_TIMER: refresh(); return 0;
        case WM_CLOSE: atomic_fetch_or(&asks, BLOODCLICKER_ASK_QUIT); return 0;
        case WM_ENDSESSION:
            if (wide) {
                atomic_fetch_or(&asks, BLOODCLICKER_ASK_QUIT);
                if (ending) WaitForSingleObject(ending, READY_MS);
            }
            return 0;
        case WM_DESTROY: take_down(); PostQuitMessage(0); return 0;
        case FROM_ICON:
            if (LOWORD(lng) == WM_CONTEXTMENU) open_menu(GET_X_LPARAM(wide), GET_Y_LPARAM(wide));
            if (LOWORD(lng) == NIN_SELECT || LOWORD(lng) == NIN_KEYSELECT || LOWORD(lng) == NIN_BALLOONUSERCLICK) atomic_fetch_or(&asks, BLOODCLICKER_ASK_OPEN);
            return 0;
        default: return DefWindowProcW(window, what, wide, lng);
    }
}

static DWORD WINAPI keep_host(void *unused) {
    (void)unused;
    WNDCLASSW kind = {.lpfnWndProc = receive, .hInstance = GetModuleHandleW(NULL), .lpszClassName = CLASS_NAME};
    RegisterClassW(&kind);
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    load_icons();
    host = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, L"Bloodclicker tray", WS_POPUP, 0, 0, 0, 0, NULL, NULL, kind.hInstance, NULL);
    if (host) {
        ChangeWindowMessageFilterEx(host, SHOW_WINDOW, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(host, taskbar_created, MSGFLT_ALLOW, NULL);
    }
    SetEvent(ready);
    MSG next;
    while (host && GetMessageW(&next, NULL, 0, 0) > 0) {
        TranslateMessage(&next);
        DispatchMessageW(&next);
    }
    if (beating_icon) DestroyIcon(beating_icon);
    return 0;
}

static bool show_the_other(void) {
    for (int waited = 0; waited < READY_MS; waited += 50) {
        HWND other = FindWindowW(CLASS_NAME, NULL);
        DWORD process = 0;
        if (other && GetWindowThreadProcessId(other, &process)) {
            AllowSetForegroundWindow(process);
            return PostMessageW(other, SHOW_WINDOW, 0, 0);
        }
        Sleep(50);
    }
    return false;
}

int32_t bloodclicker_tray_begin(void) {
    only_one = CreateMutexW(NULL, FALSE, MUTEX_NAME);
    bool is_second = GetLastError() == ERROR_ALREADY_EXISTS || GetLastError() == ERROR_ACCESS_DENIED;
    if (is_second && show_the_other()) return 0;
    ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    ending = CreateEventW(NULL, TRUE, FALSE, NULL);
    thread = ready ? CreateThread(NULL, 0, keep_host, NULL, 0, NULL) : NULL;
    if (thread) WaitForSingleObject(ready, READY_MS);
    return 1;
}

int32_t bloodclicker_tray_show(int32_t shown, int32_t beating, const uint8_t *key, size_t key_length, const uint8_t *tip, size_t tip_length) {
    struct look next = {.shown = shown != 0, .beating = beating != 0};
    copy_text(next.key, KEY_CHARS, key, key_length);
    copy_text(next.tip, TIP_CHARS, tip, tip_length);
    AcquireSRWLockExclusive(&guard);
    bool changed = next.shown != wanted.shown || next.beating != wanted.beating || wcscmp(next.key, wanted.key) != 0 || wcscmp(next.tip, wanted.tip) != 0;
    wanted = next;
    ReleaseSRWLockExclusive(&guard);
    if (changed && host) PostMessageW(host, REFRESH, 0, 0);
    return atomic_load(&is_up);
}

void bloodclicker_tray_say(const uint8_t *text, size_t length) {
    AcquireSRWLockExclusive(&guard);
    copy_text(message, TEXT_CHARS, text, length);
    ReleaseSRWLockExclusive(&guard);
    if (host) PostMessageW(host, SAY, 0, 0);
}

void bloodclicker_tray_alert(const uint8_t *text, size_t length) {
    wchar_t shown[ALERT_CHARS];
    copy_text(shown, ALERT_CHARS, text, length);
    MessageBoxW(NULL, shown, L"Bloodclicker", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

uint32_t bloodclicker_tray_asked(void) { return atomic_exchange(&asks, 0); }

void bloodclicker_tray_end(void) {
    if (ending) SetEvent(ending);
    if (host) PostMessageW(host, FINISH, 0, 0);
    if (thread) {
        WaitForSingleObject(thread, READY_MS);
        CloseHandle(thread);
        thread = NULL;
    }
    if (only_one) CloseHandle(only_one);
    only_one = NULL;
}
