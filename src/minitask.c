#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#define _WIN32_WINNT 0x0602
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <setupapi.h>
#include <winioctl.h>
#include <poclass.h>

#define MINI_TASK_ICON_RESOURCE 101

enum {
    SAMPLE_TIMER = 1,
    SAMPLE_MS = 500,
    TRAY_EVENT = WM_APP + 1,
    EXIT_COMMAND = 1,
    HISTORY_COMMAND,
    STARTUP_COMMAND,
    LOG_COMMAND,
    LOG_FOLDER_COMMAND,
    HISTORY_TIMER = 2,
    ICON_SIZE = 16
};

enum { HISTORY_CAPACITY = 128, HISTORY_SECONDS = 60 };
enum { BATTERY_TRANSIENT_MS = 2000, BATTERY_TRANSIENT_LIMIT_MW = 200000 };

typedef struct {
    ULONGLONG tick;
    unsigned value;
    BOOL valid;
    LONG battery_mw;
    BOOL battery_valid;
} Sample;

#ifdef MINITASK_VALIDATION_INSTANCE
static const WCHAR class_name[] = L"miniTask.Tray.Validation";
static const WCHAR history_class[] = L"miniTask.History.Validation";
#else
static const WCHAR class_name[] = L"miniTask.Tray";
static const WCHAR history_class[] = L"miniTask.History";
#endif
static NOTIFYICONDATAW tray;
static HWND tooltip_window;
static const WCHAR tooltip_class[] = L"miniTask.LiveTooltip";
static HICON icon;
static BOOL tray_added;
static BOOL shown_high_load;
static UINT taskbar_created;
static unsigned shown_level = 11;
static unsigned shown_cpu_percent = 101;
static ULONGLONG previous_total, previous_idle;
static BOOL has_baseline;
static HWND history_window;
static Sample history[HISTORY_CAPACITY];
static unsigned history_head, history_count;
static unsigned low_load_count;
static DWORD sample_period = SAMPLE_MS;
static BOOL startup_enabled = TRUE;
static const WCHAR startup_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR startup_value[] = L"miniTask";
static const WCHAR settings_key[] = L"Software\\miniTask";
static BOOL rank_enabled, log_enabled;
static HANDLE log_file = INVALID_HANDLE_VALUE;
static char *log_buffer;
static DWORD log_length;
static ULONGLONG last_log_flush;
static WCHAR log_path[MAX_PATH];
static unsigned peak_percent;
static SYSTEMTIME peak_time;
static WCHAR peak_name[64];
static WCHAR top_name[64];
static unsigned top_percent;

static LRESULT CALLBACK tooltip_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        RECT rect;
        GetClientRect(window, &rect);
        FillRect(dc, &rect, (HBRUSH)(COLOR_INFOBK + 1));
        SetTextColor(dc, GetSysColor(COLOR_INFOTEXT));
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        rect.left += 8;
        rect.right -= 8;
        DrawTextW(dc, tray.szTip, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static void refresh_live_tooltip(void)
{
    if (!tooltip_window)
        return;
    HDC dc = GetDC(tooltip_window);
    if (!dc)
        return;
    HGDIOBJ previous = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SIZE size = { 0 };
    GetTextExtentPoint32W(dc, tray.szTip, lstrlenW(tray.szTip), &size);
    SelectObject(dc, previous);
    ReleaseDC(tooltip_window, dc);
    POINT cursor;
    if (!GetCursorPos(&cursor))
        return;
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { 0 };
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info))
        return;
    int width = size.cx + 16, height = size.cy + 10;
    if (width > info.rcMonitor.right - info.rcMonitor.left)
        width = info.rcMonitor.right - info.rcMonitor.left;
    int x = cursor.x + 12;
    if (x + width > info.rcMonitor.right) x = cursor.x - width - 12;
    if (x < info.rcMonitor.left) x = info.rcMonitor.left;
    int y = cursor.y - height / 2;
    if (y < info.rcMonitor.top) y = info.rcMonitor.top;
    if (y + height > info.rcMonitor.bottom) y = info.rcMonitor.bottom - height;
    SetWindowPos(tooltip_window, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
    InvalidateRect(tooltip_window, NULL, TRUE);
}

static void show_live_tooltip(void)
{
    if (!tooltip_window)
        tooltip_window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            tooltip_class, L"", WS_POPUP | WS_BORDER, 0, 0, 1, 1,
            NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (tooltip_window) {
        refresh_live_tooltip();
        ShowWindow(tooltip_window, SW_SHOWNOACTIVATE);
    }
}

static void hide_live_tooltip(void)
{
    if (tooltip_window)
        ShowWindow(tooltip_window, SW_HIDE);
}

typedef struct {
    DWORD pid;
    ULONGLONG created, cpu;
} ProcessTime;
static ProcessTime *process_times[2];
static unsigned process_counts[2], process_slot;

static BOOL set_rank(BOOL enabled)
{
    if (enabled && !process_times[0]) {
        void *memory = VirtualAlloc(NULL, 2 * 512 * sizeof(ProcessTime),
                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!memory)
            return FALSE;
        process_times[0] = memory;
        process_times[1] = process_times[0] + 512;
    }
    if (!enabled && process_times[0]) {
        VirtualFree(process_times[0], 0, MEM_RELEASE);
        process_times[0] = process_times[1] = NULL;
    }
    process_counts[0] = process_counts[1] = 0;
    rank_enabled = enabled;
    return TRUE;
}

static BOOL read_setting(const WCHAR *name, DWORD *value)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, settings_key, 0, KEY_QUERY_VALUE,
                      &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type, size = sizeof(*value);
    LONG result = RegQueryValueExW(key, name, NULL, &type, (BYTE *)value, &size);
    RegCloseKey(key);
    return result == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(*value);
}

static BOOL write_setting(const WCHAR *name, DWORD value)
{
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settings_key, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return FALSE;
    LONG result = RegSetValueExW(key, name, 0, REG_DWORD,
                                 (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

static BOOL read_history_placement(RECT *placement)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, settings_key, 0, KEY_QUERY_VALUE,
                      &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type, size = sizeof(*placement);
    LONG result = RegQueryValueExW(key, L"HistoryWindow", NULL, &type,
                                   (BYTE *)placement, &size);
    RegCloseKey(key);
    return result == ERROR_SUCCESS && type == REG_BINARY &&
           size == sizeof(*placement);
}

static void save_history_placement(const RECT *placement)
{
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settings_key, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExW(key, L"HistoryWindow", 0, REG_BINARY,
                   (const BYTE *)placement, sizeof(*placement));
    RegCloseKey(key);
}

#ifdef MINITASK_DIAGNOSTICS
/* Read-only messages used by the external measurement script. */
static ULONGLONG last_tick, sample_count;
static DWORD interval_ms;
#endif
static unsigned cpu_percent;
static LONG battery_mw;
static LONG last_normal_battery_mw;
static BOOL battery_valid;
static BOOL has_normal_battery_sample;
static ULONGLONG last_battery_sample_tick;
static ULONGLONG battery_transient_until;
static ULONGLONG battery_spike_tick;
static BYTE last_ac_line_status = 0xff;
static BOOL battery_spike_pending;

static void draw_cpu_digit(DWORD *pixels, unsigned x, unsigned y, unsigned digit)
{
    static const BYTE glyphs[10][5] = {
        { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 },
        { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 },
        { 5, 5, 7, 1, 1 }, { 7, 4, 7, 1, 7 },
        { 7, 4, 7, 5, 7 }, { 7, 1, 2, 2, 2 },
        { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 }
    };
    for (unsigned row = 0; row < 5; ++row) {
        for (unsigned column = 0; column < 3; ++column) {
            if (glyphs[digit][row] & (4u >> column)) {
                unsigned px = x + column;
                unsigned py = y + row;
                if (px + 1 < ICON_SIZE && py + 1 < ICON_SIZE)
                    pixels[(py + 1) * ICON_SIZE + px + 1] = 0xff101010u;
            }
        }
    }
    for (unsigned row = 0; row < 5; ++row) {
        for (unsigned column = 0; column < 3; ++column) {
            if (glyphs[digit][row] & (4u >> column))
                pixels[(y + row) * ICON_SIZE + x + column] = 0xffffffffu;
        }
    }
}

static ULONGLONG file_time(FILETIME value)
{
    return ((ULONGLONG)value.dwHighDateTime << 32) | value.dwLowDateTime;
}

static HICON make_icon(unsigned level)
{
    static const BITMAPINFO bitmap_info = {
        .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER),
            .biWidth = ICON_SIZE,
            .biHeight = -ICON_SIZE,
            .biPlanes = 1,
            .biBitCount = 32,
            .biCompression = BI_RGB
        }
    };
    static const BYTE opaque_mask[ICON_SIZE * 2];
    DWORD *pixels;
    HBITMAP color = CreateDIBSection(NULL, &bitmap_info, DIB_RGB_COLORS,
                                    (void **)&pixels, NULL, 0);
    if (!color)
        return NULL;

    for (unsigned y = 0; y < ICON_SIZE; ++y) {
        for (unsigned x = 0; x < ICON_SIZE; ++x) {
            DWORD fill = 0xff101010u;
            if (x >= 1 && x < 15 && y >= 1 && y < 15) {
                if (x >= 2 && x < 14 && y >= 2 && y < 14) {
                    unsigned height = (level * 12 + 9) / 10;
                    DWORD active = cpu_percent > 85 ? 0xffff3030u : 0xff00f060u;
                    fill = y >= 14 - height ? active : 0xff65717au;
                } else {
                    fill = 0xff65717au;
                }
            }
            pixels[y * ICON_SIZE + x] = fill;
        }
    }

    unsigned digits = cpu_percent >= 100 ? 3 : cpu_percent >= 10 ? 2 : 1;
    unsigned first_x = (ICON_SIZE - (digits * 4 - 1)) / 2;
    unsigned divisor = digits == 3 ? 100 : digits == 2 ? 10 : 1;
    for (unsigned i = 0; i < digits; ++i) {
        draw_cpu_digit(pixels, first_x + i * 4, 3,
                       (cpu_percent / divisor) % 10);
        divisor /= 10;
    }

    HBITMAP mask = CreateBitmap(ICON_SIZE, ICON_SIZE, 1, 1, opaque_mask);
    HICON result = NULL;
    if (mask) {
        ICONINFO info = { TRUE, 0, 0, mask, color };
        result = CreateIconIndirect(&info);
        DeleteObject(mask);
    }
    DeleteObject(color);
    return result;
}

static void update_tray(unsigned level)
{
    BOOL high_load = cpu_percent > 85;
    WCHAR tip[128];
    if (battery_valid) {
        unsigned long long magnitude = battery_mw < 0
            ? (unsigned long long)(-(long long)battery_mw)
            : (unsigned long long)battery_mw;
        unsigned tenths_watt = (unsigned)((magnitude + 50) / 100);
        const WCHAR *direction = battery_mw < 0 ? L"放电"
                               : battery_mw > 0 ? L"充电" : L"电池";
        if (top_name[0])
            wsprintfW(tip, L"CPU %u%% | %s %u.%uW | %s %u%%",
                      cpu_percent, direction, tenths_watt / 10,
                      tenths_watt % 10, top_name, top_percent);
        else
            wsprintfW(tip, L"CPU %u%% | %s %u.%uW",
                      cpu_percent, direction, tenths_watt / 10,
                      tenths_watt % 10);
    } else if (top_name[0]) {
        wsprintfW(tip, L"CPU %u%% | %s %u%%", cpu_percent, top_name, top_percent);
    } else {
        wsprintfW(tip, L"CPU %u%% | 进程数据暂不可用", cpu_percent);
    }
    lstrcpynW(tray.szTip, tip, sizeof(tray.szTip) / sizeof(tray.szTip[0]));
    tray.uFlags |= NIF_TIP;

    HICON next = icon;
    if (!icon || level != shown_level || high_load != shown_high_load ||
        cpu_percent != shown_cpu_percent) {
        next = make_icon(level);
        if (!next)
            return;
    }

    tray.hIcon = next;
    if (!Shell_NotifyIconW(tray_added ? NIM_MODIFY : NIM_ADD, &tray)) {
        if (next != icon)
            DestroyIcon(next);
        tray.hIcon = icon;
        tray_added = FALSE;
        return;
    }

    if (!tray_added) {
        tray.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &tray);
    }
    tray_added = TRUE;
    if (icon && icon != next)
        DestroyIcon(icon);
    icon = next;
    shown_level = level;
    shown_cpu_percent = cpu_percent;
    shown_high_load = high_load;
    refresh_live_tooltip();
}

#define BATTERY_DEVICE_LIMIT 8
typedef struct {
    HANDLE handle;
    ULONG tag;
    BOOL rate_is_relative;
} BatteryDevice;
static BatteryDevice battery_devices[BATTERY_DEVICE_LIMIT];
static unsigned battery_device_count;
static ULONGLONG last_battery_enumeration;
static const GUID battery_interface_guid = {
    0x72631e54, 0x78a4, 0x11d0, { 0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a }
};

static void close_battery_devices(void)
{
    for (unsigned i = 0; i < battery_device_count; ++i) {
        if (battery_devices[i].handle != INVALID_HANDLE_VALUE)
            CloseHandle(battery_devices[i].handle);
        battery_devices[i].handle = INVALID_HANDLE_VALUE;
        battery_devices[i].tag = BATTERY_TAG_INVALID;
    }
    battery_device_count = 0;
}

static void enumerate_battery_devices(void)
{
    last_battery_enumeration = GetTickCount64();
    close_battery_devices();
    HDEVINFO devices = SetupDiGetClassDevsW(&battery_interface_guid, NULL, NULL,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE)
        return;

    for (DWORD index = 0; index < BATTERY_DEVICE_LIMIT; ++index) {
        SP_DEVICE_INTERFACE_DATA interface_data = { 0 };
        interface_data.cbSize = sizeof(interface_data);
        if (!SetupDiEnumDeviceInterfaces(devices, NULL, &battery_interface_guid,
                                         index, &interface_data))
            break;
        union {
            ULONG_PTR alignment;
            BYTE bytes[1024];
        } detail_buffer;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail =
            (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)detail_buffer.bytes;
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, detail,
                                              sizeof(detail_buffer.bytes), NULL, NULL))
            continue;
        HANDLE handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (handle == INVALID_HANDLE_VALUE)
            continue;

        ULONG timeout = 0;
        ULONG tag = BATTERY_TAG_INVALID;
        DWORD returned = 0;
        if (!DeviceIoControl(handle, IOCTL_BATTERY_QUERY_TAG,
                             &timeout, sizeof(timeout),
                             &tag, sizeof(tag), &returned, NULL) ||
            tag == BATTERY_TAG_INVALID) {
            CloseHandle(handle);
            continue;
        }
        BATTERY_QUERY_INFORMATION query = { tag, BatteryInformation, 0 };
        BATTERY_INFORMATION information;
        if (!DeviceIoControl(handle, IOCTL_BATTERY_QUERY_INFORMATION, &query,
                             sizeof(query), &information, sizeof(information),
                             &returned, NULL) ||
            !(information.Capabilities & BATTERY_SYSTEM_BATTERY) ||
            (information.Capabilities & BATTERY_IS_SHORT_TERM)) {
            CloseHandle(handle);
            continue;
        }

        BatteryDevice *device = &battery_devices[battery_device_count++];
        device->handle = handle;
        device->tag = tag;
        device->rate_is_relative =
            (information.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0;
    }
    SetupDiDestroyDeviceInfoList(devices);
}

static BOOL sample_battery(LONG *power_mw)
{
    ULONGLONG now = GetTickCount64();
    if (!battery_device_count &&
        (!last_battery_enumeration || now - last_battery_enumeration >= 5000))
        enumerate_battery_devices();

    LONG total_rate = 0;
    unsigned valid_count = 0;
    BOOL refresh_devices = FALSE;
    for (unsigned i = 0; i < battery_device_count; ++i) {
        BatteryDevice *device = &battery_devices[i];
        ULONG timeout = 0;
        ULONG tag = BATTERY_TAG_INVALID;
        DWORD returned = 0;
        if (!DeviceIoControl(device->handle, IOCTL_BATTERY_QUERY_TAG,
                             &timeout, sizeof(timeout), &tag, sizeof(tag),
                             &returned, NULL) || tag == BATTERY_TAG_INVALID) {
            refresh_devices = TRUE;
            continue;
        }
        if (tag != device->tag) {
            BATTERY_QUERY_INFORMATION query = { tag,
                                                BatteryInformation, 0 };
            BATTERY_INFORMATION information;
            if (!DeviceIoControl(device->handle, IOCTL_BATTERY_QUERY_INFORMATION,
                                 &query, sizeof(query), &information,
                                 sizeof(information), &returned, NULL) ||
                !(information.Capabilities & BATTERY_SYSTEM_BATTERY) ||
                (information.Capabilities & BATTERY_IS_SHORT_TERM)) {
                refresh_devices = TRUE;
                continue;
            }
            device->tag = tag;
            device->rate_is_relative =
                (information.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0;
        }
        if (device->rate_is_relative)
            continue;

        BATTERY_WAIT_STATUS wait = { 0 };
        wait.BatteryTag = device->tag;
        wait.Timeout = 0;
        BATTERY_STATUS status;
        if (!DeviceIoControl(device->handle, IOCTL_BATTERY_QUERY_STATUS,
                             &wait, sizeof(wait), &status, sizeof(status),
                             &returned, NULL) ||
            status.Rate == (LONG)BATTERY_UNKNOWN_RATE) {
            refresh_devices = TRUE;
            continue;
        }
        total_rate += status.Rate;
        ++valid_count;
    }
    if (refresh_devices) {
        close_battery_devices();
        last_battery_enumeration = now > 5000 ? now - 5000 : 1;
        return FALSE;
    }
    if (!valid_count)
        return FALSE;
    *power_mw = total_rate;
    return TRUE;
}

static BOOL tray_icon_hovered(void)
{
    if (!tray_added)
        return FALSE;
    POINT cursor;
    RECT icon_rect;
    NOTIFYICONIDENTIFIER identifier = { 0 };
    identifier.cbSize = sizeof(identifier);
    identifier.hWnd = tray.hWnd;
    identifier.uID = tray.uID;
    return GetCursorPos(&cursor) &&
           SUCCEEDED(Shell_NotifyIconGetRect(&identifier, &icon_rect)) &&
           PtInRect(&icon_rect, cursor);
}

static void observe_ac_line(ULONGLONG now)
{
    SYSTEM_POWER_STATUS power_status;
    if (GetSystemPowerStatus(&power_status) && power_status.ACLineStatus <= 1) {
        if (last_ac_line_status <= 1 &&
            power_status.ACLineStatus != last_ac_line_status) {
            battery_transient_until = now + BATTERY_TRANSIENT_MS;
            battery_spike_pending = TRUE;
            battery_spike_tick = now;
        }
        last_ac_line_status = power_status.ACLineStatus;
    }
}

static void refresh_battery_state(void)
{
    ULONGLONG now = GetTickCount64();
    observe_ac_line(now);
    battery_valid = sample_battery(&battery_mw);
    now = GetTickCount64();
    observe_ac_line(now);
    if (battery_valid) {
        LONG sampled_mw = battery_mw;
        LONGLONG magnitude = sampled_mw < 0
            ? -(LONGLONG)sampled_mw : (LONGLONG)sampled_mw;
        if (magnitude > BATTERY_TRANSIENT_LIMIT_MW) {
            if (now < battery_transient_until ||
                (battery_spike_pending &&
                 now - battery_spike_tick < BATTERY_TRANSIENT_MS)) {
                battery_mw = last_normal_battery_mw;
                battery_valid = has_normal_battery_sample;
            } else if (!battery_spike_pending) {
                battery_spike_pending = TRUE;
                battery_spike_tick = now;
                battery_mw = last_normal_battery_mw;
                battery_valid = has_normal_battery_sample;
            } else {
                battery_spike_pending = FALSE;
                last_normal_battery_mw = sampled_mw;
                has_normal_battery_sample = TRUE;
            }
        } else {
            battery_spike_pending = FALSE;
            last_normal_battery_mw = sampled_mw;
            has_normal_battery_sample = TRUE;
        }
    }
    if (!battery_valid)
        battery_mw = 0;
    last_battery_sample_tick = now;
}

static void add_history(unsigned percent, BOOL valid, LONG battery_mw,
                        BOOL battery_valid)
{
    Sample *sample = &history[history_head];
    sample->tick = GetTickCount64();
    sample->value = percent;
    sample->valid = valid;
    sample->battery_mw = battery_mw;
    sample->battery_valid = battery_valid;
    history_head = (history_head + 1) % HISTORY_CAPACITY;
    if (history_count < HISTORY_CAPACITY)
        ++history_count;
    if (history_window)
        InvalidateRect(history_window, NULL, FALSE);
}

static BOOL set_startup(BOOL enabled)
{
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, startup_key, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return FALSE;
    BOOL success;
    if (enabled) {
        WCHAR path[MAX_PATH], command[MAX_PATH + 3];
        DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
        if (!length || length >= MAX_PATH) {
            RegCloseKey(key);
            return FALSE;
        }
        wsprintfW(command, L"\"%s\"", path);
        success = RegSetValueExW(key, startup_value, 0, REG_SZ,
                                 (const BYTE *)command,
                                 (lstrlenW(command) + 1) * sizeof(WCHAR)) == ERROR_SUCCESS;
    } else {
        LONG result = RegDeleteValueW(key, startup_value);
        success = result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
    }
    RegCloseKey(key);
    return success;
}

#ifndef MINITASK_VALIDATION_INSTANCE
static void load_startup(void)
{
    DWORD value;
    startup_enabled = !read_setting(L"Startup", &value) || value != 0;
    set_startup(startup_enabled);
}
#endif

static void flush_log(void)
{
    if (log_file == INVALID_HANDLE_VALUE || !log_buffer || !log_length)
        return;
    DWORD written;
    if (WriteFile(log_file, log_buffer, log_length, &written, NULL) &&
        written == log_length) {
        log_length = 0;
        last_log_flush = GetTickCount64();
        LARGE_INTEGER size;
        if (GetFileSizeEx(log_file, &size) && size.QuadPart >= 2 * 1024 * 1024) {
            CloseHandle(log_file);
            log_file = INVALID_HANDLE_VALUE;
            WCHAR old_path[MAX_PATH];
            lstrcpyW(old_path, log_path);
            lstrcatW(old_path, L".old");
            BOOL moved = MoveFileExW(log_path, old_path, MOVEFILE_REPLACE_EXISTING);
            log_file = CreateFileW(log_path, FILE_APPEND_DATA, FILE_SHARE_READ,
                                   NULL, moved ? CREATE_ALWAYS : OPEN_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
            if (moved && log_file != INVALID_HANDLE_VALUE) {
                static const char header[] =
                    "time,cpu_percent,battery_power_mw,battery_valid,top_process,top_percent,peak_percent,peak_time,peak_process\r\n";
                WriteFile(log_file, header, sizeof(header) - 1, &written, NULL);
            }
        }
    }
}

static void close_log(void)
{
    flush_log();
    if (log_file != INVALID_HANDLE_VALUE)
        CloseHandle(log_file);
    log_file = INVALID_HANDLE_VALUE;
    if (log_buffer) {
        VirtualFree(log_buffer, 0, MEM_RELEASE);
        log_buffer = NULL;
    }
}

static BOOL open_log(void)
{
    if (log_file != INVALID_HANDLE_VALUE)
        return TRUE;
    if (!log_buffer)
        log_buffer = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!log_buffer)
        return FALSE;
    WCHAR folder[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
    if (!length || length >= MAX_PATH || length + 22 >= MAX_PATH) {
        close_log();
        return FALSE;
    }
    lstrcatW(folder, L"\\miniTask");
    CreateDirectoryW(folder, NULL);
    lstrcpyW(log_path, folder);
    lstrcatW(log_path, L"\\cpu-v3.csv");
    log_file = CreateFileW(log_path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log_file == INVALID_HANDLE_VALUE) {
        close_log();
        return FALSE;
    }
    LARGE_INTEGER size;
    if (GetFileSizeEx(log_file, &size) && size.QuadPart == 0) {
        static const char header[] =
            "time,cpu_percent,battery_power_mw,battery_valid,top_process,top_percent,peak_percent,peak_time,peak_process\r\n";
        DWORD written;
        WriteFile(log_file, header, sizeof(header) - 1, &written, NULL);
    }
    return TRUE;
}

static void append_log(unsigned percent)
{
    if (!log_enabled || !open_log())
        return;
    SYSTEMTIME time;
    GetLocalTime(&time);
    WCHAR line[320];
    WCHAR battery_text[16];
    if (battery_valid)
        wsprintfW(battery_text, L"%ld", battery_mw);
    else
        battery_text[0] = 0;
    int chars = wsprintfW(line, L"%04u-%02u-%02u %02u:%02u:%02u.%03u,%u,%s,%u,%s,%u,%u,%04u-%02u-%02u %02u:%02u:%02u,%s\r\n",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
        time.wSecond, time.wMilliseconds, percent, battery_text, battery_valid,
        top_name, top_percent, peak_percent, peak_time.wYear, peak_time.wMonth,
        peak_time.wDay, peak_time.wHour, peak_time.wMinute, peak_time.wSecond,
        peak_name);
    char encoded[640];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, chars, encoded,
                                    sizeof(encoded), NULL, NULL);
    if (bytes <= 0 || bytes > 4096)
        return;
    if (log_length + bytes > 4096)
        flush_log();
    if (log_length + bytes <= 4096) {
        for (int i = 0; i < bytes; ++i)
            log_buffer[log_length + i] = encoded[i];
        log_length += bytes;
    }
    if (GetTickCount64() - last_log_flush >= 2000)
        flush_log();
}

static void sample_processes(ULONGLONG system_elapsed)
{
    top_name[0] = 0;
    top_percent = 0;
    if (!rank_enabled || !process_times[0])
        return;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;
    unsigned next = process_slot ^ 1;
    process_counts[next] = 0;
    ULONGLONG highest = 0;
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (!entry.th32ProcessID || process_counts[next] >= 512)
                continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                         FALSE, entry.th32ProcessID);
            if (!process)
                continue;
            FILETIME created, exited, kernel, user;
            BOOL read = GetProcessTimes(process, &created, &exited, &kernel, &user);
            CloseHandle(process);
            if (!read)
                continue;
            ProcessTime *current = &process_times[next][process_counts[next]++];
            current->pid = entry.th32ProcessID;
            current->created = file_time(created);
            current->cpu = file_time(kernel) + file_time(user);
            for (unsigned i = 0; i < process_counts[process_slot]; ++i) {
                ProcessTime *previous = &process_times[process_slot][i];
                if (previous->pid == current->pid &&
                    previous->created == current->created &&
                    current->cpu >= previous->cpu) {
                    ULONGLONG delta = current->cpu - previous->cpu;
                    if (delta > highest) {
                        highest = delta;
                        lstrcpynW(top_name, entry.szExeFile, 64);
                    }
                    break;
                }
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    process_slot = next;
    if (system_elapsed && highest)
        top_percent = (unsigned)((highest * 100 + system_elapsed / 2) /
                                 system_elapsed);
}

static LRESULT CALLBACK history_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_GETMINMAXINFO) {
        MINMAXINFO *limits = (MINMAXINFO *)lparam;
        limits->ptMinTrackSize.x = 400;
        limits->ptMinTrackSize.y = 230;
        return 0;
    }
    if (message == WM_EXITSIZEMOVE || message == WM_CLOSE ||
        message == WM_DESTROY) {
        RECT placement;
        if (GetWindowRect(window, &placement))
            save_history_placement(&placement);
        if (message == WM_CLOSE) {
            ShowWindow(window, SW_HIDE);
            return 0;
        }
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        RECT client;
        GetClientRect(window, &client);
        FillRect(dc, &client, (HBRUSH)(COLOR_WINDOW + 1));
        const int left = 38, top = 50, right = 42, bottom = 24;
        int width = client.right - left - right;
        int height = client.bottom - top - bottom;
        ULONGLONG max_battery_mw = 10000;
        ULONGLONG now = GetTickCount64();
        unsigned first = (history_head + HISTORY_CAPACITY - history_count) % HISTORY_CAPACITY;
        for (unsigned i = 0; i < history_count; ++i) {
            Sample *sample = &history[(first + i) % HISTORY_CAPACITY];
            if (!sample->battery_valid || now - sample->tick > HISTORY_SECONDS * 1000ULL)
                continue;
            ULONGLONG magnitude = sample->battery_mw < 0
                ? (ULONGLONG)(-(long long)sample->battery_mw)
                : (ULONGLONG)sample->battery_mw;
            if (magnitude > max_battery_mw)
                max_battery_mw = magnitude;
        }
        max_battery_mw = ((max_battery_mw + 9999) / 10000) * 10000;

        WCHAR live_cpu[32];
        wsprintfW(live_cpu, L"CPU %u%%", cpu_percent);
        SetTextColor(dc, RGB(32, 135, 76));
        TextOutW(dc, left, 5, live_cpu, lstrlenW(live_cpu));
        WCHAR live_battery[48];
        if (battery_valid) {
            ULONGLONG magnitude = battery_mw < 0
                ? (ULONGLONG)(-(long long)battery_mw)
                : (ULONGLONG)battery_mw;
            unsigned tenths_watt = (unsigned)((magnitude + 50) / 100);
            const WCHAR *sign = battery_mw < 0 ? L"-" : L"+";
            wsprintfW(live_battery, L"电池 %s%u.%uW", sign,
                      tenths_watt / 10, tenths_watt % 10);
        } else {
            lstrcpyW(live_battery, L"电池 暂无读数");
        }
        SetTextColor(dc, RGB(40, 105, 190));
        TextOutW(dc, left + 120, 5, live_battery, lstrlenW(live_battery));

        HPEN cpu_legend = CreatePen(PS_SOLID, 2, RGB(32, 135, 76));
        HGDIOBJ old_pen = SelectObject(dc, cpu_legend);
        MoveToEx(dc, left, 36, NULL);
        LineTo(dc, left + 18, 36);
        DeleteObject(SelectObject(dc, old_pen));
        SetTextColor(dc, RGB(32, 135, 76));
        TextOutW(dc, left + 23, 29, L"CPU (%)", 7);
        HPEN battery_legend = CreatePen(PS_SOLID, 2, RGB(40, 105, 190));
        old_pen = SelectObject(dc, battery_legend);
        MoveToEx(dc, left + 110, 36, NULL);
        LineTo(dc, left + 128, 36);
        DeleteObject(SelectObject(dc, old_pen));
        SetTextColor(dc, RGB(40, 105, 190));
        static const WCHAR battery_label[] = L"电池功率 (充电+ / 放电-)";
        TextOutW(dc, left + 133, 29, battery_label,
                 lstrlenW(battery_label));
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));

        HPEN grid = CreatePen(PS_SOLID, 1, RGB(220, 224, 228));
        old_pen = SelectObject(dc, grid);
        for (int line = 0; line <= 4; ++line) {
            int y = top + height * line / 4;
            MoveToEx(dc, left, y, NULL);
            LineTo(dc, client.right - right, y);
            WCHAR label[8];
            wsprintfW(label, L"%d%%", 100 - line * 25);
            TextOutW(dc, 2, y - 7, label, lstrlenW(label));
            long long battery_tick_mw = (long long)(2 - line) *
                                         (long long)max_battery_mw / 2000LL;
            wsprintfW(label, L"%dW", (int)battery_tick_mw);
            TextOutW(dc, client.right - right + 3, y - 7, label, lstrlenW(label));
        }
        DeleteObject(SelectObject(dc, old_pen));

        HPEN trace = CreatePen(PS_SOLID, 2, RGB(32, 135, 76));
        old_pen = SelectObject(dc, trace);
        POINT points[HISTORY_CAPACITY];
        int count = 0;
        for (unsigned i = 0; i < history_count; ++i) {
            Sample *sample = &history[(first + i) % HISTORY_CAPACITY];
            if (!sample->valid || now - sample->tick > HISTORY_SECONDS * 1000ULL) {
                if (count > 1)
                    Polyline(dc, points, count);
                count = 0;
                continue;
            }
            points[count].x = client.right - right -
                (int)((now - sample->tick) * (ULONGLONG)width /
                      (HISTORY_SECONDS * 1000ULL));
            points[count].y = top + height - (int)(sample->value * (ULONGLONG)height / 100);
            ++count;
        }
        if (count > 1)
            Polyline(dc, points, count);
        DeleteObject(SelectObject(dc, old_pen));

        trace = CreatePen(PS_SOLID, 2, RGB(40, 105, 190));
        old_pen = SelectObject(dc, trace);
        count = 0;
        for (unsigned i = 0; i < history_count; ++i) {
            Sample *sample = &history[(first + i) % HISTORY_CAPACITY];
            if (!sample->battery_valid || now - sample->tick > HISTORY_SECONDS * 1000ULL) {
                if (count > 1)
                    Polyline(dc, points, count);
                count = 0;
                continue;
            }
            points[count].x = client.right - right -
                (int)((now - sample->tick) * (ULONGLONG)width /
                      (HISTORY_SECONDS * 1000ULL));
            points[count].y = top + height / 2 -
                (int)((long long)sample->battery_mw * height /
                      (2LL * (long long)max_battery_mw));
            ++count;
        }
        if (count > 1)
            Polyline(dc, points, count);
        DeleteObject(SelectObject(dc, old_pen));
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_CLOSE) {
        ShowWindow(window, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static void toggle_history(void)
{
    if (history_window) {
        ShowWindow(history_window, IsWindowVisible(history_window) ? SW_HIDE : SW_SHOW);
        if (IsWindowVisible(history_window))
            SetForegroundWindow(history_window);
        return;
    }
    RECT placement = { 0 };
    BOOL saved = read_history_placement(&placement);
    LONG width = placement.right - placement.left;
    LONG height = placement.bottom - placement.top;
    saved = saved && width >= 400 && width <= 8192 &&
            height >= 230 && height <= 8192 &&
            MonitorFromRect(&placement, MONITOR_DEFAULTTONULL) != NULL;
    if (!saved) {
        RECT work;
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
            work.left = 0;
            work.top = 0;
            work.right = GetSystemMetrics(SM_CXSCREEN);
            work.bottom = GetSystemMetrics(SM_CYSCREEN);
        }
        width = 480;
        height = 270;
        placement.left = work.right - (LONG)width - 8;
        placement.top = work.top + 8;
        placement.right = placement.left + (LONG)width;
        placement.bottom = placement.top + (LONG)height;
    }
    history_window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED, history_class,
        L"miniTask - 最近 60 秒 CPU 与电池功率", WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
        placement.left, placement.top,
        placement.right - placement.left, placement.bottom - placement.top, NULL, NULL,
        GetModuleHandleW(NULL), NULL);
    if (history_window) {
        SetLayeredWindowAttributes(history_window, 0, 220, LWA_ALPHA);
        ShowWindow(history_window, SW_SHOW);
    }
}

static void sample_cpu(void)
{
    BOOL battery_needed = log_enabled ||
                          (history_window && IsWindowVisible(history_window)) ||
                          tray_icon_hovered();
    if (battery_needed)
        refresh_battery_state();
    else {
        battery_valid = FALSE;
        battery_mw = 0;
    }
    FILETIME idle_time, kernel_time, user_time;
    if (!GetSystemTimes(&idle_time, &kernel_time, &user_time)) {
        has_baseline = FALSE;
        return;
    }

    ULONGLONG idle = file_time(idle_time);
    ULONGLONG total = file_time(kernel_time) + file_time(user_time);
    ULONGLONG elapsed = total - previous_total;
    ULONGLONG idle_elapsed = idle - previous_idle;
    BOOL valid = has_baseline && total > previous_total &&
                 idle >= previous_idle && idle_elapsed <= elapsed;
    has_baseline = TRUE;
    previous_total = total;
    previous_idle = idle;
    if (!valid) {
        add_history(0, FALSE, battery_mw, battery_valid);
        return;
    }

    ULONGLONG busy = elapsed - idle_elapsed;
    unsigned percent = (unsigned)((100 * busy + elapsed / 2) / elapsed);
    sample_processes(elapsed);
    if (percent > peak_percent) {
        peak_percent = percent;
        GetLocalTime(&peak_time);
        lstrcpynW(peak_name, top_name, 64);
    }
    append_log(percent);
    cpu_percent = percent;
#ifdef MINITASK_DIAGNOSTICS
    ULONGLONG now = GetTickCount64();
    interval_ms = last_tick ? (DWORD)(now - last_tick) : 0;
    last_tick = now;
    ++sample_count;
#endif
    add_history(percent, TRUE, battery_mw, battery_valid);
    update_tray((percent + 9) / 10);

    if (percent < 3) {
        if (low_load_count < 20)
            ++low_load_count;
        if (sample_period == SAMPLE_MS && low_load_count >= 20) {
            sample_period = 2000;
            SetCoalescableTimer(tray.hWnd, SAMPLE_TIMER, sample_period, NULL, 100);
        }
    } else {
        low_load_count = 0;
        if (sample_period != SAMPLE_MS && percent >= 8) {
            sample_period = SAMPLE_MS;
            SetCoalescableTimer(tray.hWnd, SAMPLE_TIMER, sample_period, NULL, 20);
        }
    }
}

static void show_menu(HWND window, POINT position)
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING | (history_window && IsWindowVisible(history_window)
                                   ? MF_CHECKED : 0), HISTORY_COMMAND, L"\x5386\x53f2\x6ce2\x5f62");
    AppendMenuW(menu, MF_STRING | (startup_enabled ? MF_CHECKED : 0),
                STARTUP_COMMAND, L"\x767b\x5f55\x65f6\x542f\x52a8");
    AppendMenuW(menu, MF_STRING | (log_enabled ? MF_CHECKED : 0),
                LOG_COMMAND, L"\x8bb0\x5f55\x65e5\x5fd7");
    AppendMenuW(menu, MF_STRING, LOG_FOLDER_COMMAND,
                L"\x6253\x5f00\x65e5\x5fd7\x76ee\x5f55");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (!AppendMenuW(menu, MF_STRING, EXIT_COMMAND, L"\x9000\x51fa")) {
        DestroyMenu(menu);
        return;
    }

    SetForegroundWindow(window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY |
                                  TPM_RIGHTBUTTON | TPM_RIGHTALIGN | TPM_BOTTOMALIGN,
                                  position.x, position.y, 0, window, NULL);
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (command)
        SendMessageW(window, WM_COMMAND, command, 0);
}

static void execute_command(HWND window, UINT command)
{
    if (command == EXIT_COMMAND)
        DestroyWindow(window);
    else if (command == HISTORY_COMMAND)
        toggle_history();
    else if (command == STARTUP_COMMAND) {
        BOOL next = !startup_enabled;
        if (set_startup(next) && write_setting(L"Startup", next))
            startup_enabled = next;
    } else if (command == LOG_COMMAND) {
        if (log_enabled) {
            log_enabled = FALSE;
            close_log();
            write_setting(L"Log", 0);
        } else if (open_log()) {
            log_enabled = TRUE;
            write_setting(L"Log", 1);
        }
    } else if (command == LOG_FOLDER_COMMAND) {
        WCHAR folder[MAX_PATH];
        DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
        if (length && length < MAX_PATH && length + 10 < MAX_PATH) {
            lstrcatW(folder, L"\\miniTask");
            CreateDirectoryW(folder, NULL);
            ShellExecuteW(window, L"open", folder, NULL, NULL, SW_SHOWNORMAL);
        }
    }
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == taskbar_created && taskbar_created) {
        tray_added = FALSE;
        update_tray(icon ? shown_level : 0);
        return 0;
    }
    switch (message) {
    case WM_COMMAND:
        execute_command(window, LOWORD(wparam));
        return 0;
    case WM_TIMER:
        if (wparam == SAMPLE_TIMER)
            sample_cpu();
        return 0;
    case WM_POWERBROADCAST:
        if (wparam == PBT_APMSUSPEND || wparam == PBT_APMRESUMEAUTOMATIC) {
            has_baseline = FALSE;
#ifdef MINITASK_DIAGNOSTICS
            last_tick = 0;
#endif
        }
        return TRUE;
    case TRAY_EVENT:
        if (LOWORD(lparam) == NIN_POPUPOPEN) {
            show_live_tooltip();
        } else if (LOWORD(lparam) == NIN_POPUPCLOSE) {
            hide_live_tooltip();
        } else if (LOWORD(lparam) == WM_MOUSEMOVE) {
            ULONGLONG now = GetTickCount64();
            if (now - last_battery_sample_tick >= SAMPLE_MS) {
                refresh_battery_state();
                update_tray((cpu_percent + 9) / 10);
            }
        } else if (LOWORD(lparam) == WM_CONTEXTMENU) {
            POINT position;
            if (GetCursorPos(&position))
                show_menu(window, position);
        } else if (LOWORD(lparam) == WM_RBUTTONUP && HIWORD(lparam) == 0) {
            /* Legacy shell callback when NIM_SETVERSION is unavailable. */
            POINT position;
            if (GetCursorPos(&position))
                show_menu(window, position);
        }
        return 0;
#ifdef MINITASK_DIAGNOSTICS
    case WM_APP + 2:
        return (LRESULT)sample_count;
    case WM_APP + 3:
        return (LRESULT)((interval_ms << 8) | cpu_percent);
    case WM_APP + 4:
        return tray_added;
#endif
    case WM_DESTROY:
        KillTimer(window, SAMPLE_TIMER);
        if (tooltip_window)
            DestroyWindow(tooltip_window);
        if (tray_added)
            Shell_NotifyIconW(NIM_DELETE, &tray);
        if (icon)
            DestroyIcon(icon);
        close_log();
        close_battery_devices();
        set_rank(FALSE);
        if (history_window)
            DestroyWindow(history_window);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static DWORD run(void)
{
#ifdef MINITASK_VALIDATION_INSTANCE
    HANDLE instance_lock = CreateMutexW(NULL, FALSE, L"Local\\miniTask.Tray.Validation");
#else
    HANDLE instance_lock = CreateMutexW(NULL, FALSE, L"Local\\miniTask.Tray");
#endif
    if (!instance_lock)
        return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(instance_lock);
        return 0;
    }

    DWORD result = 1;
    const WCHAR *error = L"Cannot initialize the tray window.";
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = { 0, window_proc, 0, 0, instance, NULL, NULL, NULL, NULL, class_name };
    WNDCLASSW history_cls = { 0, history_proc, 0, 0, instance, NULL, NULL,
                              (HBRUSH)(COLOR_WINDOW + 1), NULL, history_class };
    WNDCLASSW tooltip_cls = { 0, tooltip_proc, 0, 0, instance, NULL, NULL,
                              NULL, NULL, tooltip_class };
    HICON app_icon = (HICON)LoadImageW(instance,
        MAKEINTRESOURCEW(MINI_TASK_ICON_RESOURCE), IMAGE_ICON, 32, 32,
        LR_DEFAULTCOLOR | LR_SHARED);
    cls.hIcon = history_cls.hIcon = app_icon;

    if (!SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS)) {
        error = L"Cannot set high process priority.";
        goto done;
    }
    if (GetActiveProcessorGroupCount() != 1) {
        error = L"This version supports a single processor group.";
        goto done;
    }

    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (!RegisterClassW(&cls))
        goto done;
    if (!RegisterClassW(&history_cls))
        goto done;
    if (!RegisterClassW(&tooltip_cls))
        goto done;
#ifndef MINITASK_VALIDATION_INSTANCE
    DWORD setting;
    load_startup();
    set_rank(TRUE);
    if (!read_setting(L"LogDefaultV03", &setting)) {
        write_setting(L"Log", 1);
        write_setting(L"LogDefaultV03", 1);
    }
    log_enabled = read_setting(L"Log", &setting) && setting != 0 && open_log();
#endif
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, class_name, L"miniTask",
                                  WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!window)
        goto done;

    tray.cbSize = sizeof(tray);
    tray.hWnd = window;
    tray.uID = 1; /* Nonzero to distinguish version 4 callbacks. */
    tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray.uCallbackMessage = TRAY_EVENT;
    lstrcpyW(tray.szTip, L"miniTask - CPU");
    update_tray(0);
    sample_cpu();
    if (!SetCoalescableTimer(window, SAMPLE_TIMER, SAMPLE_MS, NULL, 20)) {
        DestroyWindow(window);
        error = L"Cannot start the CPU sample timer.";
        goto done;
    }

    MSG message;
    BOOL status;
    while ((status = GetMessageW(&message, NULL, 0, 0)) > 0)
        DispatchMessageW(&message);
    if (status < 0)
        DestroyWindow(window);
    error = NULL;
    result = status < 0 ? 1 : (DWORD)message.wParam;

done:
    if (error)
        MessageBoxW(NULL, error, L"miniTask", MB_OK | MB_ICONERROR);
    CloseHandle(instance_lock);
    return result;
}

void WINAPI miniTaskStart(void)
{
    ExitProcess(run());
}
