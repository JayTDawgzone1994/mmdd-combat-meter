#pragma once
#include <windows.h>
#include <strsafe.h>
#include <algorithm>
#include <optional>
#include <type_traits>

namespace combat::meter::placement {
// The UI thread is per-monitor aware. Store the offset in physical pixels
// relative to that display's work area, including the DPI it was measured at.
struct Position {
    DWORD version = 0x31504D4D; // MMP1
    LONG x = 0;
    LONG y = 0;
    UINT dpi = 0;
    wchar_t display[CCHDEVICENAME]{};

    bool valid() const {
        constexpr LONG max_offset = 1 << 20;
        return version == Position{}.version && dpi >= 48 && dpi <= 960 &&
               display[0] && display[CCHDEVICENAME - 1] == 0 &&
               x >= -max_offset && x <= max_offset && y >= -max_offset && y <= max_offset;
    }
};
static_assert(sizeof(Position) == 80);

// Keep the original MMP1 placement readable even when users change pin state.
struct Pin {
    char value = '0';
    bool valid() const { return value == '0' || value == '1'; }
};

inline bool pinned(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

inline POINT origin(const Position& saved, RECT work, UINT dpi, int width, int height) {
    // Size is always the meter's current default. On a small work area,
    // anchor the oversized dimension at the near edge so the caption is usable.
    const LONG dx = MulDiv(saved.x, dpi, saved.dpi);
    const LONG dy = MulDiv(saved.y, dpi, saved.dpi);
    return {work.left + std::clamp(dx, 0L, std::max(0L, work.right - work.left - width)),
            work.top + std::clamp(dy, 0L, std::max(0L, work.bottom - work.top - height))};
}

struct Display {
    const Position& saved;
    RECT work{};

    static BOOL CALLBACK find(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
        auto& target = *reinterpret_cast<Display*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info) && wcscmp(target.saved.display, info.szDevice) == 0) {
            target.work = info.rcWork;
            return FALSE;
        }
        return TRUE;
    }

    RECT resolve() {
        // The callback only borrows this object during synchronous enumeration.
        EnumDisplayMonitors(nullptr, nullptr, find, reinterpret_cast<LPARAM>(this));
        if (IsRectEmpty(&work)) {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        }
        return work;
    }
};

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }

    // Hold the directory without delete sharing during each file operation.
    bool directory(const wchar_t* path, bool create) {
        if (create && !CreateDirectoryW(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            return false;
        }
        value = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        return value != INVALID_HANDLE_VALUE && GetFileInformationByHandle(value, &info) &&
               (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
               !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    }
};

// Per-operation guards. Do not follow links or replace an unrecognized file,
// including one that appeared between window creation and shutdown.
struct Store {
    Handle root;
    Handle app;
    Handle folder;
    wchar_t path[MAX_PATH]{};

    bool open(const wchar_t* local, const wchar_t* file, bool create) {
        if (!local[0] || !root.directory(local, false)) {
            return false;
        }
        if (FAILED(StringCchPrintfW(path, MAX_PATH, L"%s\\MMDD-Combat-Meter", local)) || !app.directory(path, create)) {
            return false;
        }
        if (FAILED(StringCchCatW(path, MAX_PATH, L"\\WindowPositions")) || !folder.directory(path, create)) {
            return false;
        }
        return SUCCEEDED(StringCchCatW(path, MAX_PATH, file));
    }

    template<class Record>
    bool read(std::optional<Record>& result) const {
        static_assert(std::is_trivially_copyable_v<Record>);
        Handle input;
        input.value = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (input.value == INVALID_HANDLE_VALUE) {
            return GetLastError() == ERROR_FILE_NOT_FOUND;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(input.value, &info) || info.nNumberOfLinks != 1 ||
            info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY) ||
            info.nFileSizeHigh || info.nFileSizeLow != sizeof(Record)) {
            return false;
        }
        Record value{};
        DWORD count = 0;
        if (!ReadFile(input.value, &value, sizeof(value), &count, nullptr) ||
            count != sizeof(value) || !value.valid()) {
            return false;
        }
        result = value;
        return true;
    }

    template<class Record>
    bool save(const Record& value) const {
        std::optional<Record> previous;
        if (!read(previous)) {
            return false;
        }
        wchar_t temporary[MAX_PATH]{};
        if (FAILED(StringCchPrintfW(temporary, MAX_PATH, L"%s.%lu.tmp", path, GetCurrentProcessId()))) {
            return false;
        }
        // A short write leaves the last complete record intact.
        HANDLE output = CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD count = 0;
        const bool complete = WriteFile(output, &value, sizeof(value), &count, nullptr) &&
                              count == sizeof(value);
        const bool closed = CloseHandle(output);
        const DWORD flags = previous ? MOVEFILE_REPLACE_EXISTING : 0;
        if (!complete || !closed || !MoveFileExW(temporary, path, flags)) {
            DeleteFileW(temporary);
            return false;
        }
        return true;
    }
};

// One instance belongs to one HWND. Storage failure never prevents opening
// or closing the meter, and no filesystem access happens during a drag.
class WindowPosition {
    wchar_t local_[MAX_PATH]{};
    const wchar_t* file_ = nullptr;
    const wchar_t* pin_file_ = nullptr;
    std::optional<Position> normal_;
    bool tracking_ = false;

    static bool set_pin(HWND hwnd, bool on) {
        return SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOSIZE) != FALSE;
    }

public:
    RECT load(const wchar_t* local, bool demo, bool replay) {
        if (FAILED(StringCchCopyW(local_, MAX_PATH, local))) {
            return {};
        }
        file_ = replay ? L"\\meter-replay.bin" : L"\\meter-live.bin";
        pin_file_ = replay ? L"\\meter-replay.pin" : L"\\meter-live.pin";
        if (demo) {
            file_ = L"\\meter-demo.bin";
            pin_file_ = L"\\meter-demo.pin";
        }
        Store store;
        if (store.open(local_, file_, false) && store.read(normal_) && normal_) {
            return Display{*normal_}.resolve();
        }
        return {};
    }

    std::optional<POINT> restore(RECT work, UINT dpi, int width, int height) const {
        if (!normal_ || IsRectEmpty(&work)) {
            return {};
        }
        return origin(*normal_, work, dpi, width, height);
    }

    void start(HWND hwnd) {
        Store store;
        std::optional<Pin> pin;
        if (pin_file_ && store.open(local_, pin_file_, false) && store.read(pin) && pin && pin->value == '1') {
            set_pin(hwnd, true);
        }
        // Ignore creation-time moves until the default DPI size is final.
        tracking_ = true;
        remember(hwnd);
    }

    void toggle_pin(HWND hwnd) const {
        const bool next = !pinned(hwnd);
        if (!set_pin(hwnd, next)) {
            return;
        }
        Store store;
        if (!pin_file_ || !store.open(local_, pin_file_, true) || !store.save(Pin{next ? '1' : '0'})) {
            OutputDebugStringW(L"MMDD: unable to save combat window pin state.\n");
        }
    }

    // WM_MOVE gives screen coordinates through GetWindowRect. Cache the
    // last normal state to avoid minimized coordinates and WINDOWPLACEMENT's
    // workspace-to-screen conversion on desktops with a top/left taskbar.
    void remember(HWND hwnd) {
        if (!tracking_ || IsIconic(hwnd) || IsZoomed(hwnd)) {
            return;
        }
        RECT bounds{};
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetWindowRect(hwnd, &bounds) ||
            !GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL), &info)) {
            return;
        }
        Position next{};
        next.dpi = GetDpiForWindow(hwnd);
        next.x = bounds.left - info.rcWork.left;
        next.y = bounds.top - info.rcWork.top;
        StringCchCopyW(next.display, CCHDEVICENAME, info.szDevice);
        if (next.valid()) {
            normal_ = next;
        }
    }

    void save() const {
        if (!tracking_ || !normal_ || !file_) {
            return;
        }
        Store store;
        if (!store.open(local_, file_, true) || !store.save(*normal_)) {
            OutputDebugStringW(L"MMDD: unable to save combat window position.\n");
        }
    }
};
} // namespace combat::meter::placement
