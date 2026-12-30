// TaskDeck: a resizable dock that stands in for the Windows 11 taskbar, with app folders, running
// apps and live CPU/GPU/RAM/VRAM readings. The taskbar is only hidden; nothing is loaded into Explorer.
#include <unknwn.h>
#include <windowsx.h>
#include <appmodel.h>
#include <commctrl.h>
#include <commdlg.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <DispatcherQueue.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <dxgi.h>
#include <imm.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.composition.interop.h>
#include <winhttp.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <winrt/Windows.UI.Notifications.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <wrl/client.h>
#include <initguid.h>
#include <propkey.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "version.h"

#define TASKDECK L"TaskDeck"

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace composition = winrt::Windows::UI::Composition;
namespace effects = winrt::Windows::Graphics::Effects;
namespace notifications = winrt::Windows::UI::Notifications;

namespace {

constexpr UINT kMsgSample = WM_APP + 1;
constexpr UINT kMsgRefresh = WM_APP + 2;
constexpr UINT kMsgAppBar = WM_APP + 3;
constexpr UINT kMsgNameFolder = WM_APP + 4;
constexpr UINT kMsgSettings = WM_APP + 5;
constexpr UINT kMsgTick = WM_APP + 6;
constexpr UINT kMsgLatest = WM_APP + 7;
constexpr UINT_PTR kTimerReload = 1, kTimerAnimate = 2, kTimerShrink = 3, kTimerIme = 4, kTimerTray = 5, kTimerZoom = 6;
constexpr UINT_PTR kTimerEdge = 7, kTimerSlide = 8, kTimerSpring = 9, kTimerRoom = 10, kTimerUpdate = 11;
constexpr UINT_PTR kTimerPreview = 12;
constexpr UINT kEdgeInterval = 100, kSpringDelay = 600, kPreviewDelay = 400, kMinute = 60'000, kHour = 60 * kMinute;
const UINT kMsgDragImage = RegisterWindowMessageW(DI_GETDRAGIMAGE);
constexpr wchar_t kBarClass[] = L"TaskDeckBar";
constexpr wchar_t kPopupClass[] = L"TaskDeckPopup";
constexpr wchar_t kEditorClass[] = L"TaskDeckEditor";
constexpr wchar_t kTipClass[] = L"TaskDeckTip";
constexpr wchar_t kPreviewClass[] = L"TaskDeckPreview";
constexpr wchar_t kSettingsClass[] = L"TaskDeckSettings";
constexpr wchar_t kOrderFile[] = L".order", kColorFile[] = L".color";  // Hidden, inside the directory they are about.
constexpr wchar_t kPinned[] = L".pinned";  // As well: the shortcuts of apps that stay among the open ones.
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = TASKDECK;
constexpr wchar_t kApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kSettingsKey[] = L"Software\\" TASKDECK;
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" TASKDECK;
constexpr wchar_t kThemeKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr wchar_t kMutex[] = L"Local\\" TASKDECK, kGuardMutex[] = L"Local\\" TASKDECK L".Guard";
constexpr wchar_t kSite[] = L"github.com", kLatestRelease[] = L"/sj00c/window-task-bar/releases/latest";
constexpr wchar_t kProgram[] = TASKDECK L".exe", kBlurClass[] = L"TaskDeckBlur";
constexpr wchar_t kExplorerKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";

// All sizes below are DIPs at 100%.
constexpr float kBarHeight = 66, kFoldedH = 24, kSlot = 58, kApp = 46, kPlusW = 24, kSectionGap = 20;
constexpr float kDockMargin = 6, kEdgeW = 10, kTopH = 5;
// Icons grow by kZoomGain under the pointer, less so up to kZoomReach away. The window is larger than
// the visible dock by the pad and rise, so they have room to do it.
constexpr float kZoomGain = 0.5f, kZoomReach = 140, kZoomPad = 48, kZoomRise = 24, kIconBottom = 54;
constexpr float kTrayW = 32, kImeW = 34, kQuickW = 64, kClockW = 100, kClockH = 60;
constexpr float kMinSize = 0.6f, kMaxSize = 1.6f, kClear = 0.65f;
constexpr float kRingW = 58, kRingH = 62, kRing = 17, kEdgeGap = 8;
constexpr float kGripW = 16, kMiniBar = 5, kMiniGap = 4, kMiniPad = 8;
constexpr float kCellW = 100, kCellH = 104, kPopupPad = 20, kTitleH = 40, kIcon = 56, kMini = 18;
constexpr float kPickerW = 360, kSearchH = 42, kRowH = 42, kRowIcon = 28;
constexpr int kPickerRows = 9;
constexpr float kPictureW = 160, kPictureH = 100, kPreviewPad = 6, kPreviewTitleH = 26, kPreviewRowW = 240, kPreviewRowH = 32;
constexpr float kPreviewW = kPictureW + 2 * kPreviewPad, kPreviewH = kPreviewTitleH + kPictureH + kPreviewPad;
constexpr float kMenuItemH = 32, kMenuLineH = 11, kSwatchSize = 36;
constexpr float kSettingsW = 760, kSettingsH = 500, kSidebarW = 200, kPageX = kSidebarW + 24, kPageEnd = kSettingsW - 24;
constexpr float kSettingH = 46;
constexpr int kFolderRows = 8;

// Hit-test results; zero and above are indexes of folders, items or picker rows.
constexpr int kNone = -1, kStats = -2, kPlus = -3, kTitle = -4, kGrip = -5, kEdge = -6, kTop = -7;
constexpr int kStart = -8, kSearch = -9, kTray = -10, kIme = -11, kQuick = -12, kClock = -13;
constexpr int kOpen = -1000;  // And below: open apps.

// Dock widths: 0 shows the readings as rings, 1 as small meters; the last keeps only those meters.
constexpr int kFoldedLevel = 2;

struct Hue {
    UINT32 light, dark;
};
constexpr Hue kAccent{0x007AFF, 0x0A84FF}, kGreen{0x34C759, 0x30D158}, kAlert{0xFF3B30, 0xFF453A};

// Folder colors, in the order they are handed out: each as unlike the ones before it as possible.
constexpr std::array<int, 12> kPalette{0x0A84FF, 0xFF9500, 0x30B94E, 0xAF52DE, 0xFF3B30, 0x32B8C6,
                                       0xF2C200, 0xFF5C93, 0xA2845E, 0x5E5CE6, 0x8BC34A, 0x8E8E93};

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

// As one number, so that a later version is a larger one.
constexpr UINT64 Version(UINT64 major, UINT64 minor, UINT64 patch, UINT64 = 0) { return major << 32 | minor << 16 | patch; }
constexpr UINT64 kVersion = Version(VERSION_NUMBERS);

struct Alert {
    std::wstring app;  // Application ID.
    winrt::Windows::Foundation::DateTime time;
};

struct Sample {
    double cpu = -1, ghz = 0;
    double ramUsed = 0, ramTotal = 0;
    bool gpu = false;
    double gpuLoad = 0;
    unsigned gpuTemp = 0;                // Zero when unknown.
    double vramUsed = 0, vramTotal = 0;  // The total is zero when there is no memory of its own.
    std::vector<Alert> alerts;           // What is in the notification center.
    bool alertsAllowed = true;
};

struct Item {
    std::wstring name;
    fs::path path;
    fs::file_time_type written{};
    std::wstring iconFile;
    int iconIndex = 0;
    ComPtr<ID2D1Bitmap> rest, zoomed, big;  // On the dock at rest and under the pointer; in the popup.
    std::wstring exe, id;  // What it starts: program path and application ID, either may be empty.
    std::vector<HWND> windows;  // Open windows, most recently used first.
};

struct AppWindow {
    HWND hwnd;
    std::wstring exe, id;
};

struct OpenApp {
    std::wstring key, name, id;
    std::wstring launch;    // What to run for another one.
    std::wstring iconFile;
    int iconIndex = 0;
    bool kept = false;      // Has a shortcut on the dock or in a folder.
    bool pinned = false;    // Stays when it is closed.
    ComPtr<IShellItem> source;
    ComPtr<ID2D1Bitmap> icon, zoomed;
    std::vector<HWND> windows;  // Most recently used first.
    float room = 0;             // See Group.
};

// One place on the dock: a folder, or a single app.
struct Group {
    std::wstring name;
    fs::path path;
    std::vector<Item> items;
    bool single = false;
    int color = kNone;  // Of a folder, as 0xRRGGBB.
    float room = 0;     // Before it on the dock: some where others make way, less than none until it has grown into its place.
};

struct MenuEntry {
    enum Kind { Item, Header, Line, Swatch } kind;
    std::wstring text;
    const wchar_t* glyph = nullptr;
    int color = kNone;
    bool checked = false, danger = false, opens = false;
};

// Something in the settings window that can be clicked, or dragged along.
struct Zone {
    D2D1_RECT_F area;
    std::function<void(float)> act;  // Given the pointer's horizontal position.
    bool drags;
};

enum class Page { Folders, Look, Behavior, General };

struct PickerApp {
    std::wstring name;
    ComPtr<IShellItem> item;
    ComPtr<ID2D1Bitmap> icon;
};

enum class View { Folder, Picker };

// Pinned keeps other windows clear of the dock, floating lies over them, hidden waits beyond the screen edge.
enum class Mode : DWORD { Pinned, Floating, Hidden };

enum class Side : DWORD { Bottom, Left, Right };

struct Segment {
    int code;            // What a click on it means; kNone is a separator.
    float start, width;  // At rest, from the left end of the content.
    bool grows;
    float x, zoom;  // As drawn.

    float End() const { return x + width * zoom; }
    float Center() const { return x + width * zoom / 2; }
};

struct Layout {
    int level = 0;
    float width = 0, height = 0;
    std::vector<Segment> segments;
};

ComPtr<IWICImagingFactory> g_wic;
ComPtr<ID2D1Factory> g_d2d;
ComPtr<IDWriteFactory> g_dwrite;

// One Direct2D effect, described the way the Windows compositor wants it.
struct Effect : winrt::implements<Effect, effects::IGraphicsEffect, effects::IGraphicsEffectSource,
                                  ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
    using Values = std::vector<winrt::Windows::Foundation::IInspectable>;

    Effect(const GUID& id, Values values, effects::IGraphicsEffectSource source)
        : id_(id), values_(std::move(values)), source_(std::move(source)) {}

    winrt::hstring Name() const { return name_; }
    void Name(const winrt::hstring& name) { name_ = name; }

    HRESULT __stdcall GetEffectId(GUID* id) noexcept override {
        *id = id_;
        return S_OK;
    }
    HRESULT __stdcall GetNamedPropertyMapping(
        LPCWSTR, UINT*, ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING*) noexcept override {
        return E_INVALIDARG;
    }
    HRESULT __stdcall GetPropertyCount(UINT* count) noexcept override {
        *count = static_cast<UINT>(values_.size());
        return S_OK;
    }
    HRESULT __stdcall GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (index >= values_.size()) return E_BOUNDS;
        return values_[index].as(__uuidof(ABI::Windows::Foundation::IPropertyValue), reinterpret_cast<void**>(value));
    }
    HRESULT __stdcall GetSource(UINT index, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (index > 0) return E_BOUNDS;
        winrt::copy_to_abi(source_, *reinterpret_cast<void**>(source));
        return S_OK;
    }
    HRESULT __stdcall GetSourceCount(UINT* count) noexcept override {
        *count = 1;
        return S_OK;
    }

private:
    GUID id_;
    Values values_;
    effects::IGraphicsEffectSource source_;
    winrt::hstring name_;
};

// What lies behind the desktop at some place, blurred and a little more vivid.
composition::CompositionBrush MakeBlurBrush(const composition::Compositor& compositor) {
    using winrt::Windows::Foundation::PropertyValue;
    effects::IGraphicsEffectSource behind = composition::CompositionEffectSourceParameter(L"behind");
    auto vivid = winrt::make<Effect>(CLSID_D2D1Saturation, Effect::Values{PropertyValue::CreateSingle(1.6f)}, behind);
    auto blur = winrt::make<Effect>(CLSID_D2D1GaussianBlur,
                                    Effect::Values{PropertyValue::CreateSingle(30),
                                                   PropertyValue::CreateUInt32(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED),
                                                   PropertyValue::CreateUInt32(D2D1_BORDER_MODE_HARD)},
                                    vivid.as<effects::IGraphicsEffectSource>());
    auto brush = compositor.CreateEffectFactory(blur.as<effects::IGraphicsEffect>()).CreateBrush();
    brush.SetSourceParameter(L"behind", compositor.CreateBackdropBrush());
    return brush;
}

// The blurred background of a surface: a window of its own, right beneath the one drawn on, that takes no input.
class Backdrop {
public:
    // Throws when Windows cannot do it, which leaves the backdrop unused.
    void Init(HWND hwnd, HWND above, const composition::Compositor& compositor, const composition::CompositionBrush& brush) {
        namespace desktop = ABI::Windows::UI::Composition::Desktop;
        winrt::check_hresult(compositor.as<desktop::ICompositorDesktopInterop>()->CreateDesktopWindowTarget(
            hwnd, FALSE, reinterpret_cast<desktop::IDesktopWindowTarget**>(winrt::put_abi(target_))));
        panel_ = compositor.CreateRoundedRectangleGeometry();
        visual_ = compositor.CreateSpriteVisual();
        visual_.Brush(brush);
        visual_.Clip(compositor.CreateGeometricClip(panel_));
        target_.Root(visual_);
        above_ = above;
        hwnd_ = hwnd;
    }

    bool Ready() const { return hwnd_ != nullptr; }

    // The window's place on the screen and the panel's within it, in pixels.
    void Shape(const RECT& window, const D2D1_RECT_F& panel, float radius) {
        if (!hwnd_) return;
        window_ = window;
        visual_.Size({static_cast<float>(window.right - window.left), static_cast<float>(window.bottom - window.top)});
        panel_.Offset({panel.left, panel.top});
        panel_.Size({panel.right - panel.left, panel.bottom - panel.top});
        panel_.CornerRadius({radius, radius});
    }

    // Shows, moves or hides it along with the window above.
    void Follow(bool on) {
        if (!hwnd_) return;
        if (on && IsWindowVisible(above_))
            SetWindowPos(hwnd_, above_, window_.left, window_.top, window_.right - window_.left, window_.bottom - window_.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else
            ShowWindow(hwnd_, SW_HIDE);
    }

private:
    HWND hwnd_ = nullptr, above_ = nullptr;
    RECT window_{};
    composition::Desktop::DesktopWindowTarget target_{nullptr};
    composition::SpriteVisual visual_{nullptr};
    composition::CompositionRoundedRectangleGeometry panel_{nullptr};
};

// Software rendering keeps the widget off the GPU it measures and survives driver resets.
class Surface {
public:
    HWND hwnd = nullptr;
    Backdrop behind;
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    D2D1_COLOR_F shade{};  // Drawn under text to set it off from what shines through; clear for none.

    void Init() {
        auto properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        g_d2d->CreateDCRenderTarget(&properties, &rt);
        rt->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        dc_ = CreateCompatibleDC(nullptr);
    }

    void Begin(SIZE size, float scale) {
        if (size.cx != size_.cx || size.cy != size_.cy) {
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB};
            void* bits;
            HBITMAP next = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            SelectObject(dc_, next);
            if (bitmap_) DeleteObject(bitmap_);
            bitmap_ = next;
            size_ = size;
        }
        RECT bounds{0, 0, size.cx, size.cy};
        rt->BindDC(dc_, &bounds);
        rt->SetDpi(96 * scale, 96 * scale);
        rt->BeginDraw();
    }

    // Draws on a menu item instead of in a window of its own.
    void Begin(HDC dc, const RECT& area, float scale) {
        rt->BindDC(dc, &area);
        rt->SetDpi(96 * scale, 96 * scale);
        rt->BeginDraw();
    }

    void End(POINT position) { End(position, {position.x, position.y, position.x + size_.cx, position.y + size_.cy}); }

    // Shows only what lies within an area of the screen, and returns where that is.
    RECT End(POINT position, const RECT& area) {
        rt->EndDraw();
        const RECT whole{position.x, position.y, position.x + size_.cx, position.y + size_.cy};
        RECT part{};
        if (!IntersectRect(&part, &whole, &area)) return part;
        POINT corner{part.left, part.top}, source{part.left - position.x, part.top - position.y};
        SIZE size{part.right - part.left, part.bottom - part.top};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, nullptr, &corner, &size, dc_, &source, 0, &blend, ULW_ALPHA);
        return part;
    }

    void Fill(D2D1_RECT_F r, float radius, D2D1_COLOR_F color) {
        brush->SetColor(color);
        rt->FillRoundedRectangle({r, radius, radius}, brush.Get());
    }

    void Text(std::wstring_view text, IDWriteTextFormat* format, D2D1_RECT_F r, D2D1_COLOR_F color) {
        auto draw = [&](float down, D2D1_COLOR_F ink) {
            brush->SetColor(ink);
            rt->DrawText(text.data(), static_cast<UINT32>(text.size()), format, {r.left, r.top + down, r.right, r.bottom + down},
                         brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        if (shade.a > 0) draw(1, shade);
        draw(0, color);
    }

    void Line(D2D1_POINT_2F from, D2D1_POINT_2F to, float width, D2D1_COLOR_F color) {
        brush->SetColor(color);
        rt->DrawLine(from, to, brush.Get(), width);
    }

    void Plus(float x, float y, float reach, D2D1_COLOR_F color) {
        Line({x - reach, y}, {x + reach, y}, 1.5f, color);
        Line({x, y - reach}, {x, y + reach}, 1.5f, color);
    }

private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    SIZE size_{};
};

// The windows of an app to choose from, beside its place on the dock.
struct Preview {
    Surface surface;
    RECT area{};
    int place = kNone;
    std::vector<HWND> windows;
    bool pictures = true;  // Just titles when there are too many.
    int rows = 1;          // In a column.
    std::vector<HTHUMBNAIL> live;
    int hover = kNone;
    bool cross = false;    // The pointer is on the cross that closes a window.
    bool pressed = false;  // And has not moved to anything else since.
    int away = 0;          // For how many ticks the pointer has been elsewhere.
};

// An icon on its way under the pointer, held at the point where it was picked up.
struct Held {
    Surface* surface = nullptr;
    ComPtr<ID2D1Bitmap> icon;
    SIZE size{};
    POINT grip{};
};

struct App {
    HINSTANCE instance = nullptr;
    fs::path root;
    Surface bar, popup, tip, menu, settings;
    ComPtr<IDWriteTextFormat> title, heading, caption, hint, row, body, strong, figure, note, badge, glyph;
    ComPtr<ID2D1StrokeStyle> round;

    std::vector<Group> groups;
    std::vector<Item> pins;
    std::vector<OpenApp> openApps;  // And pinned ones, in their order on the dock.
    HWND front = nullptr;           // The window in use; stays while the dock itself is.
    float ui = 1;     // Display scaling, used by the popup.
    float size = 1;   // Dock thickness chosen by the user.
    float fit = 1;    // Below one when there are more apps than the screen has room for.
    float scale = 1;  // All together, used by the dock.
    float iconScale = 0;
    bool light = false, hangul = false;

    HWND tray = nullptr;
    bool showTaskbar = false, appBar = false;
    bool reported = false, fullscreen = false;  // A full-screen app: on any screen, as Windows says, and on the dock's.
    Mode mode = Mode::Pinned;
    Side side = Side::Bottom;
    bool revealed = false, watching = false;
    int edgeTicks = 0;
    float slide = 0;  // How far the dock has moved off the screen: 0 not at all, 1 completely.
    long reserved = -1;
    long dockCenter = 0;  // Along the screen edge the dock is on.
    long dockEdge = 0;    // The side of the dock facing that edge.
    RECT monitor{}, reservedOn{};
    Layout target, layout;  // While the width animates, layout is the wider of the old and new ones.
    float shown = 0, shownH = 0, fromW = 0, fromH = 0;
    ULONGLONG animateStart = 0;
    int level = 0;  // Widest layout the user wants.
    bool collapsed = false, peek = false, resizing = false, menuOpen = false;
    int outside = 0;
    RECT barRect{};
    int hover = kNone, press = kNone;
    int drop = kNone, dropGap = kNone;  // A drag is over this place, or before this one.
    float plusRoom = 0, endRoom = 0;  // The room before the plus, and after the open apps.
    float margin = 0;                 // On either side of the dock in its window.
    int roomGap = kNone;              // The place room is made before: the last gap the drag was over.
    POINT pressAt{};
    bool magnify = true, blur = true;
    float clear = kClear;  // How much of what is behind shines through the blurred panels.
    winrt::Windows::System::DispatcherQueueController queue{nullptr};  // The compositor needs one on this thread.
    float zoom = 0, zoomTo = 0, pointer = 0;
    float grip = 0;     // Where the place being moved along the dock is held, from its left.
    float trayStart = 0, trayEnd = 0;  // Of the open apps on the dock.
    fs::path nameNext;  // Folder just made by dropping, about to be named.
    bool tracking = false, pressedOpen = false, reordering = false;

    View view = View::Folder;
    int popupGroup = kNone, popupColumns = 1;
    int popupHover = kNone, popupPress = kNone, popupDrop = kNone;
    POINT popupPressAt{}, popupPos{};
    SIZE popupSize{};
    std::vector<D2D1_POINT_2F> spots;  // Where the items of the open folder are, on the way to their cells.
    bool sprung = false;  // Opened by a drag, and closes with it.
    fs::path dragged;     // Shortcut being dragged out of the popup or off the dock.
    Held held;
    std::atomic<bool> ticking = false;
    Preview preview;

    std::deque<MenuEntry> entries;  // Of the open menu, which points at them.

    Page page = Page::Folders;
    std::vector<Zone> zones;
    std::function<void(float)> sliding;  // Of the zone being dragged along, which drawing replaces meanwhile.
    D2D1_POINT_2F settingsAt{-1, -1};
    int zonePress = kNone, folderScroll = 0;

    std::vector<PickerApp> apps;
    std::vector<size_t> matches;  // Indexes into apps that fit the search text.
    std::wstring query;
    int scroll = 0;

    HWND editor = nullptr, edit = nullptr;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;
    bool editing = false;
    std::function<void(std::wstring)> commit;  // Empty while the editor is the search box.

    bool updates = true;  // Whether to look for them.
    UINT64 latest = 0;    // The version last released, once known.

    std::atomic<bool> badges = true;
    std::map<std::wstring, winrt::Windows::Foundation::DateTime> seen;  // When apps were last in use, by ID.

    std::mutex lock;
    Sample pending;  // Guarded by lock.
    Sample sample;
} g;

template <class List>
int Count(const List& list) { return static_cast<int>(list.size()); }

bool Contains(const D2D1_RECT_F& r, D2D1_POINT_2F at) {
    return at.x >= r.left && at.x < r.right && at.y >= r.top && at.y < r.bottom;
}

// Windows has a setting for people whom motion bothers.
bool Animated() {
    BOOL animated = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animated, 0);
    return animated;
}

// Moves a value part of the way, slower as it gets close; true once it is there.
bool Ease(float& value, float target, float close = 0.02f) {
    const float step = target - value;
    value = std::abs(step) < close || !Animated() ? target : value + step * 0.3f;
    return value == target;
}

std::wstring TextOf(HWND hwnd) {
    std::wstring text(GetWindowTextLengthW(hwnd), L'\0');
    text.resize(GetWindowTextW(hwnd, text.data(), Count(text) + 1));
    return text;
}

// Neither fails on text that is not valid, such as an order file from an old editor.
std::wstring FromUtf8(const std::string& text) {
    std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, text.data(), Count(text), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), Count(text), wide.data(), Count(wide));
    return wide;
}

std::string ToUtf8(const std::wstring& text) {
    std::string narrow(WideCharToMultiByte(CP_UTF8, 0, text.data(), Count(text), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), Count(text), narrow.data(), Count(narrow), nullptr, nullptr);
    return narrow;
}

fs::path ProgramPath() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

bool Vertical() { return g.side != Side::Bottom; }

RECT AreaOf(HMONITOR screen) {
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(screen, &info);
    return info.rcMonitor;
}

float ScalingOf(HMONITOR screen) {
    UINT dpi = 96, same = 96;
    GetDpiForMonitor(screen, MDT_EFFECTIVE_DPI, &dpi, &same);
    return dpi / 96.0f;
}

// The screen the dock is on: at the bottom the primary one, at a side the last one that way, so that it never lies
// between two screens.
HMONITOR HomeScreen() {
    HMONITOR home = MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY);
    if (!Vertical()) return home;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR screen, HDC, LPRECT area, LPARAM out) -> BOOL {
        auto& home = *reinterpret_cast<HMONITOR*>(out);
        const RECT best = AreaOf(home);
        if (g.side == Side::Left ? area->left < best.left : area->right > best.right) home = screen;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&home));
    return home;
}

D2D1_COLOR_F Ink(float alpha) { return g.light ? D2D1::ColorF(0, alpha) : D2D1::ColorF(0xFFFFFF, alpha); }
D2D1_COLOR_F Tint(const Hue& hue, float alpha = 1) { return D2D1::ColorF(g.light ? hue.light : hue.dark, alpha); }

void FillPanel(Surface& s, const D2D1_RECT_F& r, float radius) {
    const bool blurred = g.blur && s.behind.Ready();
    s.shade = blurred ? D2D1::ColorF(g.light ? 0xFFFFFF : 0x000000, 0.6f) : D2D1_COLOR_F{};
    s.Fill(r, radius, D2D1::ColorF(g.light ? 0xF2F2F5 : 0x232327, blurred ? 1 - g.clear : 0.88f));
}

// ---------------------------------------------------------------- readings

class Nvml {
public:
    ~Nvml() { Close(); }

    void Read(Sample& out) {
        // A driver update invalidates the session, so reopen it instead of failing until restart.
        if (!device_ && (GetTickCount64() < retryAt_ || !Open())) return;
        struct { unsigned gpu, memory; } load{};
        struct { unsigned version; unsigned long long total, reserved, free, used; } memory{};
        memory.version = sizeof(memory) | (2u << 24);
        unsigned temperature = 0;
        if (load_(device_, &load) || memory_(device_, &memory) || temperature_(device_, 0, &temperature)) {
            Close();
            return;
        }
        out.gpu = true;
        out.gpuLoad = load.gpu;
        out.gpuTemp = temperature;
        out.vramUsed = memory.used / kGiB;
        out.vramTotal = memory.total / kGiB;
    }

private:
    bool Open() {
        module_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (module_) {
            auto init = Get<int()>("nvmlInit_v2");
            auto handle = Get<int(unsigned, void**)>("nvmlDeviceGetHandleByIndex_v2");
            load_ = Get<int(void*, void*)>("nvmlDeviceGetUtilizationRates");
            memory_ = Get<int(void*, void*)>("nvmlDeviceGetMemoryInfo_v2");
            temperature_ = Get<int(void*, int, unsigned*)>("nvmlDeviceGetTemperature");
            if (init && handle && load_ && memory_ && temperature_ && init() == 0) {
                initialized_ = true;
                if (handle(0, &device_) == 0) return true;
            }
        }
        Close();
        return false;
    }

    void Close() {
        if (initialized_) {
            if (auto shutdown = Get<int()>("nvmlShutdown")) shutdown();
        }
        if (module_) FreeLibrary(module_);
        module_ = nullptr;
        device_ = nullptr;
        initialized_ = false;
        retryAt_ = GetTickCount64() + 15000;
    }

    template <class F>
    F* Get(const char* name) { return reinterpret_cast<F*>(GetProcAddress(module_, name)); }

    HMODULE module_ = nullptr;
    void* device_ = nullptr;
    bool initialized_ = false;
    ULONGLONG retryAt_ = 0;
    int (*load_)(void*, void*) = nullptr;
    int (*memory_)(void*, void*) = nullptr;
    int (*temperature_)(void*, int, unsigned*) = nullptr;
};

class Cpu {
public:
    Cpu() {
        PdhOpenQueryW(nullptr, 0, &query_);
        Add(L"\\Processor Information(_Total)\\% Processor Utility", utility_);
        Add(L"\\Processor Information(_Total)\\% Processor Performance", performance_);
        Add(L"\\Processor Information(_Total)\\Processor Frequency", frequency_);
        PdhCollectQueryData(query_);
    }
    ~Cpu() { PdhCloseQuery(query_); }

    void Read(Sample& out) {
        if (PdhCollectQueryData(query_)) return;
        double utility, performance, frequency;
        if (Value(utility_, utility)) out.cpu = std::clamp(utility, 0.0, 100.0);
        if (Value(performance_, performance) && Value(frequency_, frequency))
            out.ghz = frequency * performance / 100 / 1000;
    }

private:
    void Add(const wchar_t* path, PDH_HCOUNTER& counter) { PdhAddEnglishCounterW(query_, path, 0, &counter); }
    static bool Value(PDH_HCOUNTER counter, double& out) {
        PDH_FMT_COUNTERVALUE value;
        if (PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &value)) return false;
        out = value.doubleValue;
        return true;
    }

    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER utility_ = nullptr, performance_ = nullptr, frequency_ = nullptr;
};

// Any other graphics card: what Task Manager goes by, which has no temperature. Does not wake a sleeping card.
class WindowsGpu {
public:
    WindowsGpu() {
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        for (UINT i = 0; factory && factory->EnumAdapters1(i, &adapter) == S_OK; i++) {
            DXGI_ADAPTER_DESC1 card{};
            adapter->GetDesc1(&card);
            if ((card.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (!id_.empty() && card.DedicatedVideoMemory <= memory_)) continue;
            memory_ = card.DedicatedVideoMemory;
            id_ = std::format(L"luid_0x{:08X}_0x{:08X}_", card.AdapterLuid.HighPart, card.AdapterLuid.LowPart);
        }
        PdhOpenQueryW(nullptr, 0, &query_);
        PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engines_);
        PdhAddEnglishCounterW(query_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &usage_);
        PdhCollectQueryData(query_);
    }
    ~WindowsGpu() { PdhCloseQuery(query_); }
    WindowsGpu(const WindowsGpu&) = delete;
    WindowsGpu& operator=(const WindowsGpu&) = delete;

    void Read(Sample& out) {
        if (id_.empty() || PdhCollectQueryData(query_)) return;
        // Every process has its own share of every engine; the card is as busy as its busiest engine.
        std::map<std::wstring, double> busy;
        out.gpu = Each(engines_, [&](std::wstring_view name, double value) {
            auto engine = name.find(L"_eng_");
            if (engine != name.npos) busy[std::wstring(name.substr(engine))] += value;
        });
        for (auto& [engine, value] : busy) out.gpuLoad = std::max(out.gpuLoad, std::min(value, 100.0));
        if (memory_ < kGiB) return;  // Graphics that share the main memory.
        double used = 0;
        if (!Each(usage_, [&](std::wstring_view, double value) { used += value; })) return;
        out.vramUsed = used / kGiB;
        out.vramTotal = memory_ / kGiB;
    }

private:
    // Calls back with the readings that belong to the chosen card; false when there are none yet.
    template <class F>
    bool Each(PDH_HCOUNTER counter, F&& use) {
        DWORD size = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr) != PDH_MORE_DATA)
            return false;
        buffer_.resize(size);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer_.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items)) return false;
        for (DWORD i = 0; i < count; i++) {
            std::wstring_view name = items[i].szName;
            const auto& reading = items[i].FmtValue;
            if (name.find(id_) != name.npos && reading.CStatus <= PDH_CSTATUS_NEW_DATA) use(name, reading.doubleValue);
        }
        return true;
    }

    std::wstring id_;
    SIZE_T memory_ = 0;
    std::vector<std::byte> buffer_;
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER engines_ = nullptr, usage_ = nullptr;
};

// Only which app a notification is from and when it came. Windows tells just packaged programs of changes, so this
// has to be asked for.
void ReadAlerts(Sample& out) {
    using notifications::Management::UserNotificationListener;
    using notifications::Management::UserNotificationListenerAccessStatus;
    try {
        const auto listener = UserNotificationListener::Current();
        out.alertsAllowed = listener.GetAccessStatus() == UserNotificationListenerAccessStatus::Allowed;
        if (!out.alertsAllowed) return;
        const auto asked = listener.GetNotificationsAsync(notifications::NotificationKinds::Toast);
        if (asked.wait_for(std::chrono::seconds(2)) != winrt::Windows::Foundation::AsyncStatus::Completed) return;
        for (const auto& each : asked.GetResults())
            if (const auto app = each.AppInfo()) out.alerts.push_back({app.AppUserModelId().c_str(), each.CreationTime()});
    } catch (const winrt::hresult_error&) {
    }
}

// The address of the latest release leads to one that ends with its version. Zero when that cannot be found out.
UINT64 LatestVersion() {
    using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    const Handle session(WinHttpOpen(L"TaskDeck", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0), WinHttpCloseHandle);
    const Handle site(WinHttpConnect(session.get(), kSite, INTERNET_DEFAULT_HTTPS_PORT, 0), WinHttpCloseHandle);
    const Handle request(WinHttpOpenRequest(site.get(), L"HEAD", kLatestRelease, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE),
                         WinHttpCloseHandle);
    DWORD without = WINHTTP_DISABLE_COOKIES;
    wchar_t url[256]{};
    DWORD size = sizeof(url);
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &without, sizeof(without)) ||
        !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr) ||
        !WinHttpQueryOption(request.get(), WINHTTP_OPTION_URL, url, &size))
        return 0;
    const wchar_t* tag = wcsrchr(url, L'/');
    unsigned short major = 0, minor = 0, patch = 0;
    return tag && swscanf_s(tag, L"/v%hu.%hu.%hu", &major, &minor, &patch) == 3 ? Version(major, minor, patch) : 0;
}

// Answers with kMsgLatest.
void LookForUpdate() {
    KillTimer(g.bar.hwnd, kTimerUpdate);
    std::thread([bar = g.bar.hwnd] { PostMessageW(bar, kMsgLatest, LatestVersion(), 0); }).detach();
}

bool Outdated() { return g.latest > kVersion; }

std::wstring LatestName() {
    return std::format(L"{}.{}.{}", g.latest >> 32, g.latest >> 16 & 0xFFFF, g.latest & 0xFFFF);
}

void SampleLoop(HWND bar, HANDLE stop) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Cpu cpu;
        Nvml nvml;
        std::optional<WindowsGpu> other;
        for (;;) {
            Sample next;
            cpu.Read(next);
            // Asking NVIDIA's driver every second would keep a laptop's second graphics card from sleeping.
            SYSTEM_POWER_STATUS power{};
            if (!GetSystemPowerStatus(&power) || power.ACLineStatus != 0) nvml.Read(next);
            if (next.gpu) {
                other.reset();
            } else {
                if (!other) other.emplace();
                other->Read(next);
            }
            MEMORYSTATUSEX memory{sizeof(memory)};
            GlobalMemoryStatusEx(&memory);
            next.ramTotal = memory.ullTotalPhys / kGiB;
            next.ramUsed = (memory.ullTotalPhys - memory.ullAvailPhys) / kGiB;
            if (g.badges) ReadAlerts(next);
            {
                std::scoped_lock hold(g.lock);
                g.pending = next;
            }
            PostMessageW(bar, kMsgSample, 0, 0);
            if (WaitForSingleObject(stop, 1000) == WAIT_OBJECT_0) break;
        }
    }
    CoUninitialize();
}

// ---------------------------------------------------------------- app folders
// Every folder on the bar is a real directory of shortcuts under g.root, so Explorer can edit it too.

void Refresh();
void Reload();
void ClosePopup();
void ClosePreview();

bool Check(HRESULT result, const wchar_t* problem) {
    if (SUCCEEDED(result)) return true;
    wchar_t reason[512]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, result, 0, reason, 512, nullptr);
    ClosePopup();
    MessageBoxW(g.bar.hwnd, std::format(L"{}\n\n{}", problem, reason).c_str(), L"TaskDeck",
                MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    return false;
}

HRESULT Result(BOOL done) { return done ? S_OK : HRESULT_FROM_WIN32(GetLastError()); }

ComPtr<IShellItem> ShellItem(const fs::path& path) {
    ComPtr<IShellItem> item;
    SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

ComPtr<ID2D1Bitmap> ShellIcon(IShellItem* source, float dips, float scale, Surface& surface) {
    ComPtr<ID2D1Bitmap> result;
    ComPtr<IShellItemImageFactory> factory;
    HBITMAP image = nullptr;
    int px = static_cast<int>(std::lround(dips * scale));
    if (!source || FAILED(source->QueryInterface(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->GetImage({px, px}, SIIGBF_ICONONLY, &image)))
        return result;
    BITMAP shape;
    GetObjectW(image, sizeof(shape), &shape);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), shape.bmWidth, -shape.bmHeight, 1, 32, BI_RGB};
    std::vector<UINT32> pixels(static_cast<size_t>(shape.bmWidth) * shape.bmHeight);
    HDC screen = GetDC(nullptr);
    GetDIBits(screen, image, 0, shape.bmHeight, pixels.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    DeleteObject(image);
    surface.rt->CreateBitmap(
        D2D1::SizeU(shape.bmWidth, shape.bmHeight), pixels.data(), shape.bmWidth * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        &result);
    return result;
}

// Uses up the icon.
ComPtr<ID2D1Bitmap> ToBitmap(HICON icon, Surface& surface) {
    ComPtr<ID2D1Bitmap> result;
    if (!icon) return result;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(g_wic->CreateBitmapFromHICON(icon, &bitmap)) && SUCCEEDED(g_wic->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                        WICBitmapPaletteTypeCustom)))
        surface.rt->CreateBitmapFromWicBitmap(converter.Get(), &result);
    DestroyIcon(icon);
    return result;
}

HICON FileIcon(const std::wstring& file, int index, UINT px) {
    HICON icon = nullptr;
    if (!file.empty()) SHDefExtractIconW(file.c_str(), index, 0, &icon, nullptr, px);
    return icon;
}

// The icon an app names as its own, drawn anew.
HICON OwnIcon(IShellItem* source, UINT px) {
    ComPtr<IExtractIconW> extract;
    wchar_t file[MAX_PATH]{};
    int index = 0;
    UINT flags = 0;
    if (!source || FAILED(source->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&extract))) ||
        extract->GetIconLocation(0, file, MAX_PATH, &index, &flags) != S_OK)
        return nullptr;
    if (!(flags & GIL_NOTFILENAME)) return FileIcon(file, index, px);
    HICON icon = nullptr, other = nullptr;
    extract->Extract(file, index, &icon, &other, MAKELONG(px, 16));
    if (other) DestroyIcon(other);
    return icon;
}

// ShellIcon comes last: it answers from Windows' icon cache, where some apps are kept as a blank page.
ComPtr<ID2D1Bitmap> BestIcon(const std::wstring& file, int index, IShellItem* source, float dips, float scale,
                             Surface& surface) {
    const UINT px = std::lround(dips * scale);
    HICON icon = FileIcon(file, index, px);
    auto bitmap = ToBitmap(icon ? icon : OwnIcon(source, px), surface);
    return bitmap ? bitmap : ShellIcon(source, dips, scale, surface);
}

std::vector<std::wstring> ReadOrder(const fs::path& directory) {
    std::vector<std::wstring> names;
    std::ifstream file(directory / kOrderFile, std::ios::binary);
    for (std::string line; std::getline(file, line);) names.push_back(FromUtf8(line));
    return names;
}

void WriteHidden(const fs::path& path, const std::string& text) {
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);  // A hidden file cannot be truncated.
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN);
}

void WriteOrder(const fs::path& directory, const std::vector<std::wstring>& names) {
    std::string text;
    for (auto& name : names) text += ToUtf8(name) + '\n';
    WriteHidden(directory / kOrderFile, text);
}

int ReadColor(const fs::path& folder) {
    std::string text;
    std::ifstream file(folder / kColorFile);
    std::getline(file, text);
    return text.size() == 6 ? static_cast<int>(std::strtol(text.c_str(), nullptr, 16)) : kNone;
}

void PaintGroup(Group& group, int color) {
    group.color = color;
    WriteHidden(group.path / kColorFile, std::format("{:06X}", color));
}

// Gives every folder without a color the one fewest others have, so that they are easy to tell apart.
void PaintNewGroups() {
    for (auto& group : g.groups)
        if (!group.single && group.color == kNone)
            PaintGroup(group, *std::ranges::min_element(
                kPalette, {}, [](int color) { return std::ranges::count(g.groups, color, &Group::color); }));
}

bool IsShortcut(const fs::path& path) {
    auto extension = path.extension().wstring();
    return !_wcsicmp(extension.c_str(), L".lnk") || !_wcsicmp(extension.c_str(), L".url");
}

// Saved order first; anything added from Explorer follows in Explorer's name order.
std::vector<fs::path> OrderedEntries(const fs::path& directory) {
    std::error_code error;
    std::vector<fs::path> paths;
    // Written out because a range-for throws when the directory goes away meanwhile.
    for (fs::directory_iterator entry(directory, error), end; !error && entry != end; entry.increment(error)) {
        DWORD attributes = GetFileAttributesW(entry->path().c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_HIDDEN)) paths.push_back(entry->path());
    }
    auto order = ReadOrder(directory);
    auto rank = [&](const fs::path& path) { return std::ranges::find(order, path.filename().wstring()) - order.begin(); };
    std::ranges::sort(paths, [&](auto& a, auto& b) {
        auto left = rank(a), right = rank(b);
        return left != right ? left < right : StrCmpLogicalW(a.filename().c_str(), b.filename().c_str()) < 0;
    });
    return paths;
}

std::wstring Property(IShellItem* source, const PROPERTYKEY& key) {
    ComPtr<IShellItem2> item;
    PWSTR text = nullptr;
    if (!source || FAILED(source->QueryInterface(IID_PPV_ARGS(&item))) || FAILED(item->GetString(key, &text))) return {};
    std::wstring value = text;
    CoTaskMemFree(text);
    return value;
}

// Finds out what an item starts, so that its open windows can be recognised.
void Resolve(Item& item, IShellItem* source) {
    item.exe = item.path;
    item.id = Property(source, PKEY_AppUserModel_ID);
    if (!_wcsicmp(item.path.extension().c_str(), L".exe")) item.iconFile = item.path;
    if (!IsShortcut(item.path)) return;
    item.exe.clear();
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&file)) || FAILED(file->Load(item.path.c_str(), STGM_READ)))
        return;
    wchar_t exe[MAX_PATH]{}, icon[MAX_PATH]{}, expanded[MAX_PATH]{};
    if (link->GetPath(exe, MAX_PATH, nullptr, 0) == S_OK) item.exe = exe;
    item.iconFile = item.exe;
    if (link->GetIconLocation(icon, MAX_PATH, &item.iconIndex) == S_OK && icon[0]) {
        const DWORD length = ExpandEnvironmentStringsW(icon, expanded, MAX_PATH);  // More than fits when it is too long.
        if (length > 0 && length <= MAX_PATH) item.iconFile = expanded;
    }
    PIDLIST_ABSOLUTE id = nullptr;
    ComPtr<IShellItem> target;
    if (link->GetIDList(&id) == S_OK) SHCreateItemFromIDList(id, IID_PPV_ARGS(&target));
    CoTaskMemFree(id);
    if (item.id.empty()) item.id = Property(target.Get(), PKEY_AppUserModel_ID);
    // Shortcuts made from the app list point at the list's entry, which in turn knows the program.
    if (item.exe.empty()) item.exe = Property(target.Get(), PKEY_Link_TargetParsingPath);
}

Item LoadItem(const fs::path& path, bool single) {
    Item item;
    item.name = IsShortcut(path) ? path.stem() : path.filename();
    item.path = path;
    auto source = ShellItem(path);
    Resolve(item, source.Get());
    auto load = [&](float dips, float scale, Surface& surface) {
        return BestIcon(item.iconFile, item.iconIndex, source.Get(), dips, scale, surface);
    };
    float size = single ? kApp : kMini;
    item.rest = load(size, g.scale, g.bar);
    item.zoomed = load(size * (1 + kZoomGain), g.scale, g.bar);
    if (!single) item.big = load(kIcon, g.ui, g.popup);
    return item;
}

const std::wstring& KeyOf(const Group& group) { return group.path.native(); }
const std::wstring& KeyOf(const OpenApp& app) { return app.key; }

using Rooms = std::vector<std::pair<std::wstring, float>>;

template <class Place>
Rooms RoomsOf(const std::vector<Place>& places) {
    Rooms rooms;
    for (auto& place : places) rooms.push_back({KeyOf(place), place.room});
    return rooms;
}

// Hands the room between places on to what has become of them, so that nothing jumps on the dock: one that has come
// grows into its place, and the others close up on one that has gone. The one moved by hand has done both.
template <class Place>
void CarryRooms(const Rooms& before, std::vector<Place>& places, float& end, const std::wstring& moved = {}) {
    auto same = [](const auto& old, const Place& place) { return old.first == KeyOf(place); };
    if (before.empty()) return;
    if (std::ranges::equal(before, places, same)) {
        for (size_t i = 0; i < places.size(); i++) places[i].room = before[i].second;
        return;
    }
    const auto none = std::ssize(before);
    auto was = [&](const Place& place) {
        return std::ranges::find(before, KeyOf(place), &Rooms::value_type::first) - before.begin();
    };
    bool sorted = true;
    for (std::ptrdiff_t last = 0; auto& place : places) {
        if (was(place) == none) continue;
        sorted = sorted && was(place) >= last;
        last = was(place);
    }
    auto fresh = [&](const Place& place) { return was(place) == none || (!sorted && KeyOf(place) == moved); };
    float gone = 0;
    std::ptrdiff_t next = 0;
    auto skip = [&](std::ptrdiff_t until) {
        for (; next < until; next++) gone += kSlot + before[next].second;
    };
    for (auto& place : places) {
        if (fresh(place)) continue;
        const auto at = was(place);
        skip(at);
        next = std::max(next, at + 1);
        place.room = before[at].second + std::exchange(gone, 0.0f);
    }
    skip(none);
    end += gone;
    // From the end, as one that comes takes up the room there is before the next.
    float* after = &end;
    for (auto place = places.rbegin(); place != places.rend(); after = &place->room, ++place) {
        if (!fresh(*place)) continue;
        const float room = *after - kSlot;
        place->room = std::min(room, 0.0f);
        *after = room - place->room;
    }
    SetTimer(g.bar.hwnd, kTimerRoom, 10, nullptr);
}

// Reads the directories. Unchanged items are kept, because loading icons takes long enough to be felt.
void LoadGroups() {
    const auto rooms = RoomsOf(g.groups);
    auto before = std::exchange(g.groups, {});
    before.push_back({.items = std::exchange(g.pins, {})});
    auto load = [&](const fs::path& path, bool single) {
        std::error_code error;
        auto written = fs::last_write_time(path, error);
        for (auto& group : before)
            for (auto& item : group.items)
                if (item.path == path && item.written == written) return std::move(item);
        Item item = LoadItem(path, single);
        item.written = written;
        return item;
    };
    for (auto& path : OrderedEntries(g.root)) {
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) continue;  // Being deleted: neither a folder nor an app.
        Group group{path.filename(), path, {}, !(attributes & FILE_ATTRIBUTE_DIRECTORY)};
        if (group.single) {
            group.items.push_back(load(path, true));
            group.name = group.items[0].name;
        } else {
            group.color = ReadColor(path);
            for (auto& entry : OrderedEntries(path)) group.items.push_back(load(entry, false));
        }
        g.groups.push_back(std::move(group));
    }
    for (auto& path : OrderedEntries(g.root / kPinned)) g.pins.push_back(load(path, true));
    PaintNewGroups();
    CarryRooms(rooms, g.groups, g.plusRoom, g.dragged.native());
}

int GroupIndex(const fs::path& path) {
    auto found = std::ranges::find(g.groups, path, &Group::path);
    return found == g.groups.end() ? kNone : static_cast<int>(found - g.groups.begin());
}

template <class Entries>
std::vector<std::wstring> FileNames(const Entries& entries) {
    std::vector<std::wstring> names;
    for (auto& entry : entries) names.push_back(entry.path.filename());
    return names;
}

std::wstring CleanName(std::wstring name) {
    std::erase_if(name, [](wchar_t c) { return c < 32 || wcschr(L"<>:\"/\\|?*", c); });
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    name.erase(0, std::min(name.find_first_not_of(L' '), name.size()));
    return name;
}

fs::path FreePath(const fs::path& directory, const std::wstring& stem, const std::wstring& extension) {
    fs::path path = directory / (stem + extension);
    for (int n = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; n++)
        path = directory / std::format(L"{} ({}){}", stem, n, extension);
    return path;
}

std::wstring DisplayName(IShellItem* item, SIGDN kind) {
    PWSTR text = nullptr;
    if (FAILED(item->GetDisplayName(kind, &text))) return {};
    std::wstring name = text;
    CoTaskMemFree(text);
    return name;
}

HRESULT SaveShortcut(IShellItem* source, const fs::path& target) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    PIDLIST_ABSOLUTE id = nullptr;
    const fs::path file = DisplayName(source, SIGDN_FILESYSPATH);
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(result)) result = SHGetIDListFromObject(source, &id);
    if (SUCCEEDED(result)) result = link->SetIDList(id);
    if (SUCCEEDED(result) && !file.empty()) link->SetWorkingDirectory(file.parent_path().c_str());
    if (SUCCEEDED(result)) result = link.As(&persist);
    if (SUCCEEDED(result)) result = persist->Save(target.c_str(), TRUE);
    CoTaskMemFree(id);
    return result;
}

// Copies a shortcut, or creates one for anything else: a program, a document, a Store app.
std::wstring AddShortcut(IShellItem* source, const fs::path& directory) {
    constexpr wchar_t problem[] = L"바로가기를 추가하지 못했습니다.";
    fs::path file = DisplayName(source, SIGDN_FILESYSPATH);
    if (IsShortcut(file)) {
        fs::path target = FreePath(directory, file.stem(), file.extension());
        return Check(Result(CopyFileW(file.c_str(), target.c_str(), TRUE)), problem) ? target.filename().wstring() : L"";
    }
    auto name = CleanName(DisplayName(source, SIGDN_NORMALDISPLAY));
    fs::path target = FreePath(directory, name.empty() ? L"앱" : name, L".lnk");
    return Check(SaveShortcut(source, target), problem) ? target.filename().wstring() : L"";
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR text = nullptr;
    SHGetKnownFolderPath(id, 0, nullptr, &text);
    fs::path path = text ? text : L"";
    CoTaskMemFree(text);
    return path;
}

// A first dock holds what was pinned to the taskbar.
void AddPinnedApps() {
    std::error_code error;
    for (auto& entry : fs::directory_iterator(KnownFolder(FOLDERID_UserPinned) / L"TaskBar", error)) {
        auto source = ShellItem(entry.path());
        if (!source || !IsShortcut(entry.path())) continue;
        // Windows shows some of them under a translated name.
        fs::path name = CleanName(DisplayName(source.Get(), SIGDN_NORMALDISPLAY));
        if (IsShortcut(name)) name.replace_extension();
        CopyFileW(entry.path().c_str(), FreePath(g.root, name, entry.path().extension()).c_str(), TRUE);
    }
    if (!fs::is_empty(g.root, error)) return;
    if (auto explorer = ShellItem(KnownFolder(FOLDERID_Windows) / L"explorer.exe"))
        SaveShortcut(explorer.Get(), g.root / L"파일 탐색기.lnk");
}

std::vector<std::wstring> NamesIn(const fs::path& directory) {
    if (directory == g.root) return FileNames(g.groups);
    int group = GroupIndex(directory);
    return group < 0 ? std::vector<std::wstring>{} : FileNames(g.groups[group].items);
}

// The directory is g.root for the dock itself, or one of its folders. Taken by value: reloading replaces g.groups.
void AddItems(IShellItemArray* sources, fs::path directory, int index) {
    auto names = NamesIn(directory);
    DWORD count = 0;
    sources->GetCount(&count);
    for (DWORD i = 0; i < count; i++) {
        ComPtr<IShellItem> source;
        if (FAILED(sources->GetItemAt(i, &source))) continue;
        auto name = AddShortcut(source.Get(), directory);
        if (name.empty()) break;
        names.insert(names.begin() + std::min<size_t>(index++, names.size()), name);
    }
    WriteOrder(directory, names);
    Reload();
}

void MoveItem(fs::path path, fs::path directory, int index) {
    auto names = NamesIn(directory);
    std::wstring name = path.filename();
    if (path.parent_path() == directory) {
        auto from = std::ranges::find(names, name);
        if (from == names.end()) return;
        if (from - names.begin() < index) index--;
        names.erase(from);
    } else {
        fs::path target = FreePath(directory, path.stem(), path.extension());
        if (!Check(Result(MoveFileW(path.c_str(), target.c_str())), L"다른 폴더로 옮기지 못했습니다.")) return;
        name = target.filename();
    }
    names.insert(names.begin() + std::min<size_t>(index, names.size()), name);
    WriteOrder(directory, names);
    Reload();
}

int NewGroup() {
    fs::path directory = FreePath(g.root, L"새 폴더", L"");
    if (!Check(Result(CreateDirectoryW(directory.c_str(), nullptr)), L"폴더를 만들지 못했습니다.")) return kNone;
    auto names = FileNames(g.groups);
    names.push_back(directory.filename());
    WriteOrder(g.root, names);
    Reload();
    return GroupIndex(directory);
}

// Puts a folder where an app was, with the app in it.
int FolderFrom(int index) {
    fs::path app = g.groups[index].path, directory = FreePath(g.root, L"새 폴더", L"");
    auto names = FileNames(g.groups);
    if (!Check(Result(CreateDirectoryW(directory.c_str(), nullptr) &&
                      MoveFileW(app.c_str(), (directory / app.filename()).c_str())), L"폴더를 만들지 못했습니다."))
        return kNone;
    names[index] = directory.filename();
    WriteOrder(g.root, names);
    Reload();
    return GroupIndex(directory);
}

// Renames on disk and keeps the entry's place in its parent's saved order.
bool RenameEntry(const fs::path& path, const std::wstring& name, std::vector<std::wstring> names) {
    fs::path target = path.parent_path() / name;
    if (!Check(Result(MoveFileW(path.c_str(), target.c_str())), L"이름을 바꾸지 못했습니다.")) return false;
    std::ranges::replace(names, path.filename().wstring(), name);
    WriteOrder(path.parent_path(), names);
    return true;
}

void Recycle(const fs::path& path) {
    std::wstring from = path.wstring() + L'\0';  // The list of paths ends with an empty one.
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    // Windows asks before deleting for good, when there is no recycle bin or the item is too large for it.
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI;
    const bool failed = SHFileOperationW(&operation) != 0;
    Check(failed && !operation.fAnyOperationsAborted ? E_FAIL : S_OK, L"휴지통으로 보내지 못했습니다.");
    Reload();
}

void Open(std::wstring target, const wchar_t* verb = nullptr) {
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([target = std::move(target), verb] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW info{sizeof(info)};
        info.fMask = SEE_MASK_NOASYNC;
        info.lpVerb = verb;
        info.lpFile = target.c_str();
        info.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&info);
        CoUninitialize();
    }).detach();
}

void OpenLatestRelease() { Open(std::format(L"https://{}{}", kSite, kLatestRelease)); }

// ---------------------------------------------------------------- running apps

AppWindow Identify(HWND hwnd) {
    AppWindow app{hwnd, {}, {}};
    ComPtr<IPropertyStore> store;
    PROPVARIANT value;
    PropVariantInit(&value);
    if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) &&
        SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &value)) && value.vt == VT_LPWSTR)
        app.id = value.pwszVal;
    PropVariantClear(&value);

    DWORD process = 0;
    GetWindowThreadProcessId(hwnd, &process);
    if (HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process)) {
        wchar_t text[1024];
        DWORD size = 1024;
        if (QueryFullProcessImageNameW(handle, 0, text, &size)) app.exe = text;
        UINT32 length = 1024;
        if (app.id.empty() && GetApplicationUserModelId(handle, &length, text) == ERROR_SUCCESS) app.id = text;
        CloseHandle(handle);
    }
    if (app.id.empty() && !_wcsicmp(PathFindFileNameW(app.exe.c_str()), L"explorer.exe")) app.id = L"Microsoft.Windows.Explorer";
    return app;
}

bool Cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return cloaked != 0;
}

// The windows Windows itself would give a taskbar button, on the current virtual desktop.
std::vector<AppWindow> AppWindows() {
    std::vector<AppWindow> windows;
    EnumWindows([](HWND hwnd, LPARAM out) -> BOOL {
        auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (!IsWindowVisible(hwnd) || hwnd == GetShellWindow() || (style & WS_EX_TOOLWINDOW)) return TRUE;
        if (!(style & WS_EX_APPWINDOW) && ((style & WS_EX_NOACTIVATE) || GetWindow(hwnd, GW_OWNER))) return TRUE;
        if (!GetWindowTextLengthW(hwnd)) return TRUE;
        if (!Cloaked(hwnd)) reinterpret_cast<std::vector<AppWindow>*>(out)->push_back(Identify(hwnd));
        return TRUE;
    }, reinterpret_cast<LPARAM>(&windows));
    return windows;
}

// Whether the topmost program on the dock's screen has all of it to itself.
bool Covered() {
    bool covered = false;
    EnumWindows([](HWND hwnd, LPARAM out) -> BOOL {
        // Overlays, the desktop and the taskbar are none.
        constexpr LONG_PTR none = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetShellWindow() || Cloaked(hwnd)) return TRUE;
        if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & none) return TRUE;
        RECT area;
        GetWindowRect(hwnd, &area);
        const RECT& screen = g.monitor;
        const POINT middle{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
        const bool covers = area.left <= screen.left && area.top <= screen.top && area.right >= screen.right &&
                            area.bottom >= screen.bottom;
        if (!covers && !PtInRect(&screen, middle)) return TRUE;
        // A maximised window is as large where nothing is kept clear, but still has its frame.
        const bool framed = IsZoomed(hwnd) && (GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_DLGFRAME | WS_THICKFRAME));
        *reinterpret_cast<bool*>(out) = covers && !framed;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&covered));
    return covered;
}

// Web apps run in the browser's own process; only their IDs tell them apart from it.
bool IsWebApp(const std::wstring& id) { return id.find(L"_crx_") != std::wstring::npos; }

// The shortcut on the dock or in a folder that starts the app of this window.
Item* FindItem(const AppWindow& window) {
    auto find = [](auto matches) -> Item* {
        for (auto& group : g.groups)
            for (auto& item : group.items)
                if (matches(item)) return &item;
        return nullptr;
    };
    if (!window.id.empty())
        if (Item* item = find([&](Item& i) { return !_wcsicmp(i.id.c_str(), window.id.c_str()); })) return item;
    if (IsWebApp(window.id) || window.exe.empty()) return nullptr;
    const wchar_t* name = PathFindFileNameW(window.exe.c_str());
    return find([&](Item& i) {
        return !i.exe.empty() && !IsWebApp(i.id) && !_wcsicmp(PathFindFileNameW(i.exe.c_str()), name);
    });
}

const std::wstring& IdOf(const AppWindow& window, const Item* item) {
    return item && !item->id.empty() ? item->id : window.id;
}

// The window in use. Some apps stay in front when they are minimised.
HWND FrontWindow() {
    const HWND front = GetForegroundWindow();
    return IsIconic(front) ? nullptr : front;
}

// What came before or while an app was in use needs no badge.
void NoteFront() {
    const auto window = Identify(FrontWindow());
    const auto now = winrt::clock::now();
    if (const auto& id = IdOf(window, FindItem(window)); !id.empty()) g.seen[id] = now;
    for (auto& app : g.openApps)
        if (app.pinned && std::ranges::count(app.windows, window.hwnd)) g.seen[app.id] = now;
}

// How many notifications wait for the app with this ID. Browsers add the profile to the ID of a window.
int Alerts(const std::wstring& id) {
    if (id.empty() || !g.badges) return 0;
    const auto seen = g.seen.find(id);
    return static_cast<int>(std::ranges::count_if(g.sample.alerts, [&](const Alert& alert) {
        const auto& app = alert.app;
        const bool profile = id.size() > app.size() && id[app.size()] == L'.' && !IsWebApp(id);
        if (_wcsnicmp(id.c_str(), app.c_str(), profile ? app.size() : std::max(id.size(), app.size()))) return false;
        return !app.empty() && (seen == g.seen.end() || alert.time > seen->second);
    }));
}

// The app of a window, started by a shortcut if it has one.
OpenApp Describe(const std::wstring& key, const AppWindow& window, const Item* item) {
    OpenApp app;
    app.key = key;
    app.id = IdOf(window, item);
    if (item) {
        app.name = item->name;
        app.launch = item->path;
        app.iconFile = item->iconFile;
        app.iconIndex = item->iconIndex;
        app.source = ShellItem(item->path);
        return app;
    }
    if (!window.id.empty()) SHCreateItemInKnownFolder(FOLDERID_AppsFolder, 0, window.id.c_str(), IID_PPV_ARGS(&app.source));
    if (app.source) {
        app.launch = L"shell:AppsFolder\\" + window.id;
    } else {
        app.launch = app.iconFile = window.exe;
        app.source = ShellItem(window.exe);
    }
    if (app.source) app.name = DisplayName(app.source.Get(), SIGDN_NORMALDISPLAY);
    return app;
}

void UpdateWindows() {
    if (g.press <= kOpen) return;  // The app in hand is known by its number.
    for (auto& group : g.groups)
        for (auto& item : group.items) item.windows.clear();
    // A pin stands for the same windows as the shortcut it is a copy of. Without one it has to be the very program, as
    // others may share its name.
    std::vector<const Item*> originals;
    for (auto& pin : g.pins) originals.push_back(FindItem({nullptr, pin.exe, pin.id}));
    auto findPin = [&](const AppWindow& window, const Item* item) -> const Item* {
        for (int i = 0; i < Count(g.pins); i++) {
            const auto& pin = g.pins[i];
            const bool byId = !pin.id.empty() && !window.id.empty();
            const auto &wanted = byId ? pin.id : pin.exe, &found = byId ? window.id : window.exe;
            if (item ? originals[i] == item : !wanted.empty() && !_wcsicmp(wanted.c_str(), found.c_str())) return &pin;
        }
        return nullptr;
    };
    struct Seen {
        AppWindow window;
        const Item *pin, *item;
        std::wstring key;
    };
    std::vector<Seen> seen;
    const HWND front = FrontWindow();
    if (IsIconic(g.front)) g.front = nullptr;
    for (auto& window : AppWindows()) {
        Item* item = FindItem(window);
        if (item) item->windows.push_back(window.hwnd);
        if (item && item->id.empty()) item->id = window.id;
        if (window.hwnd == front) g.front = front;
        const Item* pin = findPin(window, item);
        std::wstring key = pin ? pin->path.native() : item ? item->path.native() : window.id.empty() ? window.exe : window.id;
        if (!key.empty()) seen.push_back({std::move(window), pin, item, std::move(key)});
    }

    auto find = [](const std::wstring& key) { return std::ranges::find(g.openApps, key, &OpenApp::key); };
    // One that has been pinned, or put in a folder, goes by another key from then on but stays where it is.
    for (auto& [window, pin, item, key] : seen) {
        if (find(key) != g.openApps.end()) continue;
        auto app = std::ranges::find_if(g.openApps, [&](auto& each) { return std::ranges::count(each.windows, window.hwnd) > 0; });
        if (app == g.openApps.end() || std::ranges::count(seen, app->key, &Seen::key) ||
            std::ranges::count(g.pins, fs::path(app->key), &Item::path))
            continue;
        const float room = app->room;
        *app = Describe(key, window, pin ? pin : item);
        app->room = room;
    }

    const auto rooms = RoomsOf(g.openApps);
    for (auto& app : g.openApps) {
        app.windows.clear();
        app.pinned = false;
    }
    auto next = g.openApps.begin();
    for (int i = 0; i < Count(g.pins); i++) {
        const auto& pin = g.pins[i];
        auto app = find(pin.path.native());
        if (app == g.openApps.end()) app = g.openApps.insert(next, Describe(pin.path.native(), {}, &pin));
        app->pinned = true;
        app->kept = originals[i] != nullptr;
        app->icon = pin.rest;
        app->zoomed = pin.zoomed;
        next = app + 1;
    }
    for (auto& [window, pin, item, key] : seen) {
        auto app = find(key);
        if (app == g.openApps.end()) app = g.openApps.insert(app, Describe(key, window, item));
        app->kept = item != nullptr;
        app->windows.push_back(window.hwnd);
        if (app->id.empty()) app->id = window.id;
    }
    std::erase_if(g.openApps, [](auto& app) { return app.windows.empty() && !app.pinned; });
    CarryRooms(rooms, g.openApps, g.endRoom);
    for (auto& app : g.openApps) {
        if (app.icon) continue;
        app.icon = BestIcon(app.iconFile, app.iconIndex, app.source.Get(), kApp, g.scale, g.bar);
        app.zoomed = BestIcon(app.iconFile, app.iconIndex, app.source.Get(), kApp * (1 + kZoomGain), g.scale, g.bar);
    }
}

void ShowAppWindow(HWND hwnd) {
    if (IsIconic(hwnd)) ShowWindowAsync(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

// Brings an app forward; again to go through its windows, or to minimise its only one.
void Activate(const std::vector<HWND>& windows) {
    if (windows.empty()) return;
    HWND front = FrontWindow();
    bool active = std::ranges::find(windows, front) != windows.end();
    HWND next = active ? windows.back() : windows.front();
    if (next == front) {
        ShowWindowAsync(front, SW_MINIMIZE);
        return;
    }
    ShowAppWindow(next);
}

void CloseWindows(const std::vector<HWND>& windows) {
    for (HWND hwnd : windows) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

void DrawRunning(Surface& s, D2D1_POINT_2F at) { s.Fill({at.x - 2, at.y - 2, at.x + 2, at.y + 2}, 2, Ink(0.8f)); }

// The number of waiting notifications, on the top right corner of an icon.
void DrawBadge(Surface& s, D2D1_POINT_2F corner, int count) {
    if (count == 0) return;
    const auto text = count > 99 ? std::wstring(L"99+") : std::to_wstring(count);
    const float width = 12 + Count(text) * 6.0f;
    const D2D1_RECT_F r{corner.x + 6 - width, corner.y - 6, corner.x + 6, corner.y + 12};
    s.Fill(r, 9, Tint(kAlert));
    const auto shade = std::exchange(s.shade, D2D1_COLOR_F{});
    s.Text(text, g.badge.Get(), r, D2D1::ColorF(0xFFFFFF));
    s.shade = shade;
}

// ---------------------------------------------------------------- popup

D2D1_RECT_F PopupCell(int index) {
    float x = kPopupPad + (index % g.popupColumns) * kCellW;
    float y = kPopupPad + kTitleH + (index / g.popupColumns) * kCellH;
    return {x, y, x + kCellW, y + kCellH};
}

D2D1_RECT_F CellIcon(const D2D1_RECT_F& cell) {
    const float x = cell.left + (kCellW - kIcon) / 2, y = cell.top + 9;
    return {x, y, x + kIcon, y + kIcon};
}

const Item* FindAdded(const Group& group, const PickerApp& app) {
    auto item = std::ranges::find(group.items, CleanName(app.name), &Item::name);
    return item == group.items.end() ? nullptr : &*item;
}

// The item of a folder that is being dragged, if it is one of them.
int HeldIn(const Group& group) {
    auto item = std::ranges::find(group.items, g.dragged, &Item::path);
    return item == group.items.end() ? kNone : static_cast<int>(item - group.items.begin());
}

// The cell an item of a folder belongs in, or none while it makes way; the one after the last adds another. What is
// dragged over the folder gets a cell to itself.
int CellOf(const Group& group, int index) {
    const int held = HeldIn(group), drop = g.popupDrop;
    if (drop < 0) return index;
    if (index == held || (index == Count(group.items) && held < 0)) return kNone;
    const int place = held >= 0 && index > held ? index - 1 : index;
    return place >= drop ? place + 1 : place;
}

void DrawFolder(const Group& group) {
    auto& s = g.popup;
    const int count = Count(group.items), held = HeldIn(group);
    auto mark = [&](const D2D1_RECT_F& cell) {
        s.Fill({cell.left + 3, cell.top + 2, cell.right - 3, cell.bottom - 2}, 12, Ink(0.10f));
    };
    if (g.popupDrop >= 0) mark(PopupCell(g.popupDrop));
    for (int i = 0; i <= count; i++) {
        if (CellOf(group, i) == kNone) continue;
        const bool add = i == count;
        const auto [x, y] = g.spots[i];
        const D2D1_RECT_F cell{x, y, x + kCellW, y + kCellH}, icon = CellIcon(cell);
        if (g.popupHover == (add ? kPlus : i)) mark(cell);
        s.Text(add ? L"앱 추가" : group.items[i].name, g.caption.Get(),
               {cell.left + 6, icon.bottom + 11, cell.right - 6, cell.bottom - 4}, Ink(add ? 0.6f : 0.92f));
        if (add) {
            s.Fill({icon.left + 4, icon.top + 4, icon.right - 4, icon.bottom - 4}, 11, Ink(0.08f));
            s.Plus((icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2, 8, Ink(0.6f));
            continue;
        }
        const auto& item = group.items[i];
        if (item.big) s.rt->DrawBitmap(item.big.Get(), icon, i == held ? 0.35f : 1.0f);
        if (!item.windows.empty()) DrawRunning(s, {(cell.left + cell.right) / 2, icon.bottom + 6});
        DrawBadge(s, {icon.right, icon.top}, Alerts(item.id));
    }
}

void DrawPicker(const Group& group, float width) {
    auto& s = g.popup;
    float top = kPopupPad + kTitleH + kSearchH;
    if (g.matches.empty())
        s.Text(L"일치하는 앱이 없습니다.", g.hint.Get(), {kPopupPad + 8, top + 10, width - kPopupPad, top + 30}, Ink(0.6f));
    int end = std::min(Count(g.matches), g.scroll + kPickerRows);
    for (int i = g.scroll; i < end; i++) {
        auto& app = g.apps[g.matches[i]];
        if (!app.icon) app.icon = BestIcon({}, 0, app.item.Get(), kRowIcon, g.ui, s);
        float y = top + (i - g.scroll) * kRowH;
        if (i == g.popupHover) s.Fill({kPopupPad, y + 1, width - kPopupPad, y + kRowH - 1}, 9, Ink(0.10f));
        float x = kPopupPad + 8, icon = y + (kRowH - kRowIcon) / 2;
        if (app.icon) s.rt->DrawBitmap(app.icon.Get(), D2D1::RectF(x, icon, x + kRowIcon, icon + kRowIcon));
        s.Text(app.name, g.row.Get(), {x + kRowIcon + 12, y, width - kPopupPad - 34, y + kRowH}, Ink(0.92f));
        if (FindAdded(group, app)) {
            float cx = width - kPopupPad - 20, cy = y + kRowH / 2;
            s.Line({cx - 5, cy}, {cx - 1, cy + 4}, 1.8f, Tint(kAccent));
            s.Line({cx - 1, cy + 4}, {cx + 6, cy - 4}, 1.8f, Tint(kAccent));
        }
    }
    if (auto total = static_cast<float>(g.matches.size()); total > kPickerRows) {
        float track = kPickerRows * kRowH, thumb = std::max(24.0f, track * kPickerRows / total);
        float y = top + (track - thumb) * g.scroll / (total - kPickerRows);
        s.Fill({width - 8, y, width - 5, y + thumb}, 1.5f, Ink(0.3f));
    }
}

void DrawPopup() {
    auto& group = g.groups[g.popupGroup];
    auto& s = g.popup;
    float w = g.popupSize.cx / g.ui, h = g.popupSize.cy / g.ui;
    s.Begin(g.popupSize, g.ui);
    s.rt->Clear(D2D1::ColorF(0, 0.0f));
    D2D1_RECT_F panel{0.5f, 0.5f, w - 0.5f, h - 0.5f};
    FillPanel(s, panel, 22);
    s.brush->SetColor(Ink(0.18f));
    s.rt->DrawRoundedRectangle({panel, 22, 22}, s.brush.Get(), 1);
    const D2D1_RECT_F title{kPopupPad, kPopupPad - 2, w - kPopupPad, kPopupPad + 24};
    if (g.popupHover == kTitle) s.Fill(title, 8, Ink(0.08f));
    if (g.view == View::Picker) s.Text(L" ‹", g.row.Get(), title, Ink(0.92f));
    s.Text(g.view == View::Picker ? std::format(L"{}에 앱 추가", group.name) : group.name, g.title.Get(), title, Ink(0.95f));
    if (g.view == View::Picker) DrawPicker(group, w);
    else DrawFolder(group);
    s.End(g.popupPos);
    s.behind.Shape({g.popupPos.x, g.popupPos.y, g.popupPos.x + g.popupSize.cx, g.popupPos.y + g.popupSize.cy},
                   {0, 0, static_cast<float>(g.popupSize.cx), static_cast<float>(g.popupSize.cy)}, 22 * g.ui);
    s.behind.Follow(g.blur);
}

// Moves the items of the open folder towards their cells; true once all are there.
bool GlideItems() {
    if (g.popupGroup < 0 || g.view != View::Folder) return true;
    bool there = true, moved = false;
    for (int i = 0; i < Count(g.spots); i++) {
        const int place = CellOf(g.groups[g.popupGroup], i);
        const auto cell = PopupCell(place == kNone ? i : place);
        auto& spot = g.spots[i];
        if (place == kNone) {
            spot = {cell.left, cell.top};
            continue;
        }
        moved = moved || spot.x != cell.left || spot.y != cell.top;
        const bool across = Ease(spot.x, cell.left, 1), down = Ease(spot.y, cell.top, 1);
        there = there && across && down;
    }
    if (moved) DrawPopup();
    return there;
}

void PlaceEditor(D2D1_RECT_F r) {
    auto px = [](float dips) { return static_cast<int>(std::lround(dips * g.ui)); };
    int width = px(r.right - r.left), height = px(r.bottom - r.top), line = px(19);
    SetWindowPos(g.editor, HWND_TOPMOST, g.popupPos.x + px(r.left), g.popupPos.y + px(r.top), width, height, SWP_NOACTIVATE);
    SetWindowPos(g.edit, nullptr, px(8), (height - line) / 2, width - px(16), line, SWP_NOZORDER | SWP_NOACTIVATE);
}

D2D1_RECT_F SearchBox() {
    return {kPopupPad, kPopupPad + kTitleH - 2, kPickerW - kPopupPad, kPopupPad + kTitleH + kSearchH - 8};
}

void LayoutPopup() {
    float width = kPickerW, height = 2 * kPopupPad + kTitleH + kSearchH + kPickerRows * kRowH;
    if (g.view == View::Folder) {
        int cells = Count(g.groups[g.popupGroup].items) + 1;
        g.popupColumns = cells <= 3 ? 3 : cells <= 12 ? 4 : cells <= 24 ? 6 : 8;
        g.spots.clear();
        for (int i = 0; i < cells; i++) {
            const auto cell = PopupCell(i);
            g.spots.push_back({cell.left, cell.top});
        }
        width = g.popupColumns * kCellW + 2 * kPopupPad;
        height = (cells + g.popupColumns - 1) / g.popupColumns * kCellH + kTitleH + 2 * kPopupPad;
    }
    g.popupSize = {std::lround(width * g.ui), std::lround(height * g.ui)};
    long gap = std::lround(8 * g.ui);
    auto place = std::ranges::find(g.target.segments, g.popupGroup, &Segment::code);
    float middle = place == g.target.segments.end() ? 0 : kGripW + place->start + place->width / 2 - g.target.width / 2;
    long center = g.dockCenter + std::lround(middle * g.scale);
    auto beside = [&](long size, long from, long to) {
        return std::clamp(center - size / 2, from + gap, std::max(from + gap, to - gap - size));
    };
    long inward = std::lround(kBarHeight * g.scale) + gap;
    if (Vertical()) {
        g.popupPos.x = g.side == Side::Left ? g.dockEdge + inward : g.dockEdge - inward - g.popupSize.cx;
        g.popupPos.y = beside(g.popupSize.cy, g.monitor.top, g.monitor.bottom);
    } else {
        g.popupPos.x = beside(g.popupSize.cx, g.monitor.left, g.monitor.right);
        g.popupPos.y = g.dockEdge - inward - g.popupSize.cy;
    }
    if (g.view == View::Picker && g.editing) PlaceEditor(SearchBox());
}

void EndEdit(bool save, bool refocus) {
    if (!g.editing) return;
    g.editing = false;
    auto commit = std::exchange(g.commit, nullptr);
    std::wstring text = TextOf(g.edit);
    if (refocus) SetActiveWindow(g.popup.hwnd);
    ShowWindow(g.editor, SW_HIDE);
    if (save && commit) commit(CleanName(std::move(text)));
}

// Layered windows cannot host controls, and Korean input needs a real edit box, so it floats on top.
void BeginEdit(D2D1_RECT_F r, const std::wstring& text, std::function<void(std::wstring)> commit) {
    if (g.editFont) DeleteObject(g.editFont);
    if (g.editBrush) DeleteObject(g.editBrush);
    g.editFont = CreateFontW(-static_cast<int>(std::lround(13 * g.ui)), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                             CLEARTYPE_QUALITY, 0, L"Malgun Gothic");
    g.editBrush = CreateSolidBrush(g.light ? RGB(255, 255, 255) : RGB(20, 20, 22));
    SendMessageW(g.edit, WM_SETFONT, reinterpret_cast<WPARAM>(g.editFont), FALSE);
    SendMessageW(g.edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(commit ? L"" : L"앱 검색"));
    SetWindowTextW(g.edit, text.c_str());
    g.commit = std::move(commit);
    PlaceEditor(r);
    g.editing = true;
    ShowWindow(g.editor, SW_SHOW);
    SetForegroundWindow(g.editor);
    SetFocus(g.edit);
    SendMessageW(g.edit, EM_SETSEL, 0, -1);
}

void ClosePopup() {
    ClosePreview();
    if (g.popupGroup < 0) return;
    g.popupGroup = kNone;
    g.sprung = false;
    EndEdit(false, false);
    g.view = View::Folder;
    g.apps.clear();
    g.matches.clear();
    ShowWindow(g.popup.hwnd, SW_HIDE);
    PostMessageW(g.bar.hwnd, kMsgRefresh, 0, 0);
}

void OpenPopup(int index, bool sprung = false) {
    ClosePopup();
    g.popupGroup = index;
    g.sprung = sprung;
    g.popupHover = g.popupPress = g.popupDrop = kNone;
    g.zoom = g.zoomTo = 0;
    LayoutPopup();
    DrawPopup();
    // The program something is dragged from stays the active one, and the picture of that, over the dock, in front.
    SetWindowPos(g.popup.hwnd, sprung ? g.bar.hwnd : HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | (sprung ? SWP_NOACTIVATE : 0));
    if (!sprung) SetForegroundWindow(g.popup.hwnd);
    PostMessageW(g.bar.hwnd, kMsgRefresh, 0, 0);
}

// Re-reads the directories while keeping whatever popup is open.
void Reload() {
    fs::path open = g.popupGroup >= 0 ? g.groups[g.popupGroup].path : fs::path{};
    LoadGroups();
    g.popupPress = kNone;
    if (!open.empty()) {
        int index = GroupIndex(open);
        if (index < 0) ClosePopup();
        else g.popupGroup = index;
    }
    Refresh();
    if (g.popupGroup >= 0) {
        LayoutPopup();
        DrawPopup();
    }
}

void RenameGroup() {
    fs::path path = g.groups[g.popupGroup].path;
    float width = g.popupSize.cx / g.ui;
    BeginEdit({kPopupPad, kPopupPad - 3, width - kPopupPad, kPopupPad + 25}, path.filename(), [path](std::wstring name) {
        int index = GroupIndex(path);
        if (index < 0 || name.empty() || name == path.filename()) return;
        if (!RenameEntry(path, name, FileNames(g.groups))) return;
        g.groups[index].path = path.parent_path() / name;
        Reload();
    });
}

// Opens a folder with its name ready to be typed over; does nothing for kNone.
void NameFolder(int index) {
    if (index < 0) return;
    OpenPopup(index);
    RenameGroup();
}

void RenameItem(int index) {
    auto& item = g.groups[g.popupGroup].items[index];
    auto cell = PopupCell(index);
    float width = g.popupSize.cx / g.ui, left = std::clamp(cell.left - 30, 6.0f, width - kCellW - 66);
    BeginEdit({left, cell.top + kIcon + 14, left + kCellW + 60, cell.bottom}, item.name, [path = item.path](std::wstring name) {
        int group = GroupIndex(path.parent_path());
        if (IsShortcut(path) && !name.empty()) name += path.extension();
        if (group < 0 || name.empty() || name == path.filename()) return;
        if (RenameEntry(path, name, FileNames(g.groups[group].items))) Reload();
    });
}

void Search() {
    g.matches.clear();
    for (size_t i = 0; i < g.apps.size(); i++)
        if (g.query.empty() || StrStrIW(g.apps[i].name.c_str(), g.query.c_str())) g.matches.push_back(i);
    g.scroll = 0;
    g.popupHover = kNone;
    DrawPopup();
}

void ShowPicker() {
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> items;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))))
        return;
    g.apps.clear();
    for (ComPtr<IShellItem> item; items->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK;)
        g.apps.push_back({DisplayName(item.Get(), SIGDN_NORMALDISPLAY), item, {}});
    std::ranges::sort(g.apps, [](auto& a, auto& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; });
    g.view = View::Picker;
    g.query.clear();
    LayoutPopup();
    Search();
    BeginEdit(SearchBox(), L"", nullptr);
}

void LeavePicker() {
    EndEdit(false, true);
    g.view = View::Folder;
    g.apps.clear();
    g.matches.clear();
    g.popupHover = g.popupPress = kNone;
    LayoutPopup();
    DrawPopup();
}

void ToggleApp(int row) {
    auto& group = g.groups[g.popupGroup];
    auto& app = g.apps[g.matches[row]];
    if (auto added = FindAdded(group, app)) {
        Recycle(added->path);
        return;
    }
    ComPtr<IShellItemArray> one;
    if (SUCCEEDED(SHCreateShellItemArrayFromShellItem(app.item.Get(), IID_PPV_ARGS(&one))))
        AddItems(one.Get(), group.path, Count(group.items));
}

// A context menu in the dock's own style. Windows still runs it, so keys and submenus work as in any other.
class Menu {
public:
    Menu() : handle_(CreatePopupMenu()) {}

    void Header(std::wstring text, int color = kNone) { Add({MenuEntry::Header, std::move(text), nullptr, color}, MFT_SEPARATOR); }
    void Line() { Add({MenuEntry::Line}, MFT_SEPARATOR); }
    void Item(int command, const wchar_t* glyph, std::wstring text) {
        Add({MenuEntry::Item, std::move(text), glyph}, 0, command);
    }
    void Danger(int command, const wchar_t* glyph, std::wstring text) {
        Add({MenuEntry::Item, std::move(text), glyph, kNone, false, true}, 0, command);
    }
    void Dot(int command, int color, std::wstring text) {
        Add({MenuEntry::Item, std::move(text), nullptr, color}, 0, command);
    }
    void Choice(int command, std::wstring text, bool checked) {
        Add({MenuEntry::Item, std::move(text), nullptr, kNone, checked}, 0, command);
    }
    void Swatch(int command, int color, bool checked, bool newColumn) {
        Add({MenuEntry::Swatch, {}, nullptr, color, checked}, newColumn ? MFT_MENUBREAK : 0, command);
    }
    void Sub(const wchar_t* glyph, std::wstring text, const Menu& menu) {
        Add({MenuEntry::Item, std::move(text), glyph, kNone, false, false, true}, 0, 0, menu.handle_);
    }

    // Returns the chosen command, or zero. The menu is gone afterwards.
    int Track(const Surface& owner) {
        HBRUSH back = CreateSolidBrush(g.light ? RGB(0xF6, 0xF6, 0xF8) : RGB(0x2B, 0x2B, 0x2F));
        MENUINFO info{sizeof(info), MIM_BACKGROUND | MIM_APPLYTOSUBMENUS};
        info.hbrBack = back;
        SetMenuInfo(handle_, &info);
        POINT cursor;
        GetCursorPos(&cursor);
        SetForegroundWindow(owner.hwnd);
        g.menuOpen = true;
        UINT flags = TPM_RETURNCMD | TPM_NONOTIFY | (&owner == &g.bar ? TPM_BOTTOMALIGN : TPM_TOPALIGN);
        int choice = TrackPopupMenu(handle_, flags, cursor.x, cursor.y, 0, owner.hwnd, nullptr);
        g.menuOpen = false;
        DestroyMenu(handle_);
        DeleteObject(back);
        g.entries.clear();
        return choice;
    }

private:
    void Add(MenuEntry entry, UINT type, int command = 0, HMENU sub = nullptr) {
        auto& kept = g.entries.emplace_back(std::move(entry));
        MENUITEMINFOW info{sizeof(info), MIIM_FTYPE | MIIM_ID | MIIM_DATA | MIIM_SUBMENU | MIIM_STRING};
        info.fType = MFT_OWNERDRAW | type;
        info.wID = command;
        info.hSubMenu = sub;
        info.dwItemData = reinterpret_cast<ULONG_PTR>(&kept);
        info.dwTypeData = kept.text.data();  // Not drawn; screen readers use it.
        InsertMenuItemW(handle_, GetMenuItemCount(handle_), TRUE, &info);
    }

    HMENU handle_;
};

D2D1_SIZE_F TextSize(std::wstring_view text, IDWriteTextFormat* format) {
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    g_dwrite->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, 400, 200, &layout);
    layout->GetMetrics(&metrics);
    return {std::ceil(metrics.width), std::ceil(metrics.height)};
}

void MeasureMenuItem(MEASUREITEMSTRUCT& item) {
    const auto& entry = *reinterpret_cast<const MenuEntry*>(item.itemData);
    float width = 0, height = kMenuItemH;
    if (entry.kind == MenuEntry::Line) height = kMenuLineH;
    else if (entry.kind == MenuEntry::Swatch) width = height = kSwatchSize;
    else width = TextSize(entry.text, entry.kind == MenuEntry::Header ? g.strong.Get() : g.row.Get()).width + 76;
    // Windows adds room for a check mark by itself.
    item.itemWidth = static_cast<UINT>(std::max(0l, std::lround(width * g.ui) - GetSystemMetrics(SM_CXMENUCHECK)));
    item.itemHeight = std::lround(height * g.ui);
}

void DrawMenuItem(const DRAWITEMSTRUCT& item) {
    const auto& entry = *reinterpret_cast<const MenuEntry*>(item.itemData);
    auto& s = g.menu;
    const float w = (item.rcItem.right - item.rcItem.left) / g.ui, h = (item.rcItem.bottom - item.rcItem.top) / g.ui;
    const float middle = h / 2;
    const bool selected = (item.itemState & ODS_SELECTED) && entry.kind != MenuEntry::Header;
    s.Begin(item.hDC, item.rcItem, g.ui);
    s.rt->Clear(D2D1::ColorF(g.light ? 0xF6F6F8 : 0x2B2B2F));
    auto dot = [&](float x, float radius) {
        s.Fill({x - radius, middle - radius, x + radius, middle + radius}, radius, D2D1::ColorF(entry.color));
    };
    auto ink = selected ? D2D1::ColorF(0xFFFFFF) : entry.danger ? Tint(kAlert) : Ink(0.92f);
    if (entry.kind == MenuEntry::Line) {
        s.Fill({12, middle - 0.5f, w - 12, middle + 0.5f}, 0, Ink(0.14f));
    } else if (entry.kind == MenuEntry::Swatch) {
        if (selected) s.Fill({w / 2 - 15, middle - 15, w / 2 + 15, middle + 15}, 9, Ink(0.16f));
        dot(w / 2, 10);
        if (entry.checked) s.Text(L"\uE73E", g.glyph.Get(), {0, 0, w, h}, D2D1::ColorF(0xFFFFFF));
    } else if (entry.kind == MenuEntry::Header) {
        if (entry.color != kNone) dot(20, 6);
        s.Text(entry.text, g.heading.Get(), {entry.color != kNone ? 36.0f : 14.0f, 0, w - 8, h}, Ink(0.95f));
    } else {
        if (selected) s.Fill({5, 1, w - 5, h - 1}, 7, Tint(kAccent));
        const wchar_t* mark = entry.checked ? L"\uE73E" : entry.glyph;
        if (mark) s.Text(mark, g.glyph.Get(), {8, 0, 32, h}, ink);
        if (entry.color != kNone) dot(20, 6);
        s.Text(entry.text, g.row.Get(), {40, 0, w - 20, h}, ink);
        if (entry.opens) {
            s.Line({w - 18, middle - 4}, {w - 14, middle}, 1.5f, ink);
            s.Line({w - 14, middle}, {w - 18, middle + 4}, 1.5f, ink);
        }
    }
    s.rt->EndDraw();
    // Otherwise Windows draws its own arrow over the one of a submenu.
    ExcludeClipRect(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom);
}

// What an app offers wherever its shortcut is. Menus add their own commands from kOwnCommands on.
enum AppCommand { kAnother = 1, kCloseApp, kAdmin, kOwnCommands };

Menu AppCommands(const std::wstring& name, const std::vector<HWND>& windows) {
    Menu menu;
    menu.Header(name);
    menu.Item(kAnother, L"\uE8A7", windows.empty() ? L"열기" : L"하나 더 실행");
    menu.Item(kAdmin, L"\uE7EF", L"관리자 권한으로 실행");
    menu.Line();
    return menu;
}

void AddClose(Menu& menu, const std::vector<HWND>& windows) {
    if (windows.empty()) return;
    menu.Line();
    menu.Item(kCloseApp, L"\uE711", windows.size() > 1 ? std::format(L"창 {}개 모두 닫기", windows.size()) : L"창 닫기");
}

bool RunAppCommand(int choice, const fs::path& path, const std::vector<HWND>& windows) {
    if (choice == kAnother) Open(path.wstring());
    else if (choice == kCloseApp) CloseWindows(windows);
    else if (choice == kAdmin) Open(path.wstring(), L"runas");
    else return false;
    return true;
}

void ItemMenu(int index) {
    enum { kRename = kOwnCommands, kRemove };
    fs::path path = g.groups[g.popupGroup].items[index].path;
    auto windows = g.groups[g.popupGroup].items[index].windows;
    Menu menu = AppCommands(g.groups[g.popupGroup].items[index].name, windows);
    menu.Item(kRename, L"\uE8AC", L"이름 바꾸기");
    menu.Danger(kRemove, L"\uE74D", L"폴더에서 제거");
    AddClose(menu, windows);
    int choice = menu.Track(g.popup);
    if (RunAppCommand(choice, path, windows)) {
        ClosePopup();
    } else if (choice == kRemove) {
        Recycle(path);
    } else if (choice == kRename && g.popupGroup >= 0) {
        // The folder may have been reloaded while the menu was open.
        auto& items = g.groups[g.popupGroup].items;
        if (auto item = std::ranges::find(items, path, &Item::path); item != items.end())
            RenameItem(static_cast<int>(item - items.begin()));
    }
}

// Picks up an icon of a surface where the pointer has it.
void Hold(Surface& surface, ComPtr<ID2D1Bitmap> icon, const D2D1_RECT_F& area, float scale, POINT at) {
    const SIZE size{std::lround((area.right - area.left) * scale), std::lround((area.bottom - area.top) * scale)};
    g.held = {&surface, std::move(icon), size,
              {std::clamp(at.x - std::lround(area.left * scale), 0l, size.cx),
               std::clamp(at.y - std::lround(area.top * scale), 0l, size.cy)}};
}

// Windows asks the window a drag starts from for the picture to show under the pointer.
LRESULT GiveDragImage(SHDRAGIMAGE& image) {
    const auto& [surface, icon, size, grip] = g.held;
    if (!icon) return FALSE;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB};
    HDC dc = CreateCompatibleDC(nullptr);
    BYTE* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
    HGDIOBJ before = SelectObject(dc, bitmap);
    surface->Begin(dc, {0, 0, size.cx, size.cy}, 1);
    surface->rt->Clear(D2D1::ColorF(0, 0.0f));
    surface->rt->DrawBitmap(icon.Get(), D2D1::RectF(0, 0, static_cast<float>(size.cx), static_cast<float>(size.cy)));
    surface->rt->EndDraw();
    SelectObject(dc, before);
    DeleteDC(dc);
    // It wants colors that are not yet multiplied by how opaque they are.
    for (BYTE *pixel = bits, *end = bits + 4ll * size.cx * size.cy; pixel != end; pixel += 4)
        for (int i = 0; i < 3 && pixel[3]; i++) pixel[i] = static_cast<BYTE>(std::min(255, pixel[i] * 255 / pixel[3]));
    image = {size, grip, bitmap, CLR_NONE};
    return TRUE;
}

void Drag(HWND from, IShellItem* item, DWORD allowed) {
    ComPtr<IDataObject> data;
    DWORD effect = 0;
    g.hover = kNone;
    if (item && SUCCEEDED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) {
        std::atomic<bool> over = false;
        std::thread ticker([&over, bar = g.bar.hwnd] {
            for (; !over; Sleep(10))
                if (!g.ticking.exchange(true)) SendNotifyMessageW(bar, kMsgTick, 0, 0);
        });
        SHDoDragDrop(from, data.Get(), nullptr, allowed, &effect);
        over = true;
        ticker.join();
    }
    g.held = {};
}

// Drags a shortcut out of the popup or off the dock.
void DragShortcut(HWND from, const fs::path& path) {
    g.dragged = path;
    g.popupHover = g.popupPress = kNone;
    if (g.popupGroup >= 0) DrawPopup();
    Drag(from, ShellItem(g.dragged).Get(), DROPEFFECT_MOVE | DROPEFFECT_COPY | DROPEFFECT_LINK);
    g.dragged.clear();
    SetTimer(g.bar.hwnd, kTimerRoom, 10, nullptr);
    if (g.popupGroup >= 0) DrawPopup();
}

int PopupHit(float x, float y) {
    if (g.popupGroup < 0) return kNone;
    float width = g.popupSize.cx / g.ui;
    if (y >= kPopupPad - 2 && y < kPopupPad + 24 && x >= kPopupPad && x < width - kPopupPad) return kTitle;
    if (g.view == View::Picker) {
        float top = kPopupPad + kTitleH + kSearchH;
        if (y < top || y >= top + kPickerRows * kRowH) return kNone;
        int row = g.scroll + static_cast<int>((y - top) / kRowH);
        return row < Count(g.matches) ? row : kNone;
    }
    int count = Count(g.groups[g.popupGroup].items);
    for (int i = 0; i <= count; i++) {
        if (Contains(PopupCell(i), {x, y})) return i == count ? kPlus : i;
    }
    return kNone;
}

bool Dragging(POINT from, POINT to) {
    return std::abs(to.x - from.x) > GetSystemMetrics(SM_CXDRAG) || std::abs(to.y - from.y) > GetSystemMetrics(SM_CYDRAG);
}

LRESULT CALLBACK PopupProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    POINT at{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    auto hit = [&] { return PopupHit(at.x / g.ui, at.y / g.ui); };
    if (message == kMsgDragImage) return GiveDragImage(*reinterpret_cast<SHDRAGIMAGE*>(lparam));
    switch (message) {
    case WM_WINDOWPOSCHANGED:
        g.popup.behind.Follow(g.blur);
        break;
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE && reinterpret_cast<HWND>(lparam) != g.editor) ClosePopup();
        return 0;
    case WM_MOUSEACTIVATE:
        // Keep typing in the search box while apps are being picked with the mouse.
        return g.view == View::Picker ? MA_NOACTIVATE : MA_ACTIVATE;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) ClosePopup();
        return 0;
    case WM_MOUSEWHEEL:
        if (g.view == View::Picker) {
            int last = std::max(0, Count(g.matches) - kPickerRows);
            g.scroll = std::clamp(g.scroll - GET_WHEEL_DELTA_WPARAM(wparam) * 3 / WHEEL_DELTA, 0, last);
            ScreenToClient(hwnd, &at);
            g.popupHover = hit();
            DrawPopup();
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (g.popupGroup < 0) return 0;
        if ((wparam & MK_LBUTTON) && g.view == View::Folder && g.popupPress >= 0 && Dragging(g.popupPressAt, at)) {
            const auto& item = g.groups[g.popupGroup].items[g.popupPress];
            Hold(g.popup, item.big, CellIcon(PopupCell(g.popupPress)), g.ui, at);
            DragShortcut(hwnd, item.path);
            return 0;
        }
        if (int now = hit(); now != g.popupHover) {
            g.popupHover = now;
            DrawPopup();
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
        g.popupPress = hit();
        g.popupPressAt = at;
        return 0;
    case WM_LBUTTONUP: {
        int now = hit();
        if (now == kNone || now != std::exchange(g.popupPress, kNone)) return 0;
        if (g.view == View::Picker) {
            if (now == kTitle) LeavePicker();
            else ToggleApp(now);
        } else if (now == kTitle) {
            RenameGroup();
        } else if (now == kPlus) {
            ShowPicker();
        } else {
            auto& item = g.groups[g.popupGroup].items[now];
            if (item.windows.empty()) Open(item.path.wstring());
            else Activate(item.windows);
            ClosePopup();
        }
        return 0;
    }
    case WM_RBUTTONUP:
        if (int now = hit(); now >= 0 && g.view == View::Folder) ItemMenu(now);
        return 0;
    case WM_MEASUREITEM:
        MeasureMenuItem(*reinterpret_cast<MEASUREITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_DRAWITEM:
        DrawMenuItem(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK EditorProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE && g.editing) {
            bool toPopup = reinterpret_cast<HWND>(lparam) == g.popup.hwnd;
            EndEdit(true, false);
            if (!toPopup) ClosePopup();
        }
        return 0;
    case WM_COMMAND:
        if (HIWORD(wparam) == EN_CHANGE && g.editing && !g.commit && g.view == View::Picker) {
            g.query = TextOf(g.edit);
            Search();
        }
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        SetTextColor(dc, g.light ? RGB(20, 20, 20) : RGB(245, 245, 245));
        SetBkColor(dc, g.light ? RGB(255, 255, 255) : RGB(20, 20, 22));
        return reinterpret_cast<LRESULT>(g.editBrush);
    }
    case WM_ERASEBKGND: {
        RECT area;
        GetClientRect(hwnd, &area);
        FillRect(reinterpret_cast<HDC>(wparam), &area, g.editBrush);
        return 1;
    }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK EditKeys(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
    if (message == WM_MOUSEWHEEL) return SendMessageW(g.popup.hwnd, message, wparam, lparam);
    if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE)) return 0;  // Silences the beep.
    if (message == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        bool enter = wparam == VK_RETURN;
        if (g.commit) {
            EndEdit(enter, true);
        } else if (!enter) {
            LeavePicker();
        } else if (!g.query.empty() && !g.matches.empty()) {
            ToggleApp(0);
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
        }
        return 0;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

// ---------------------------------------------------------------- dock

int MeterCount() { return 2 + (g.sample.gpu ? 1 : 0) + (g.sample.vramTotal > 0 ? 1 : 0); }
float MeterBarsWidth() { return MeterCount() * (kMiniBar + kMiniGap) - kMiniGap + 2 * kMiniPad; }

Layout LayoutAt(int level) {
    bool folded = level == kFoldedLevel;
    Layout next{level, 0, folded ? kFoldedH : kBarHeight, {}};
    float x = 0;
    auto add = [&](int code, float width, bool grows = false) {
        next.segments.push_back({code, x, width, grows, x, 1});
        x += width;
    };
    if (folded) {
        add(kStats, MeterBarsWidth());
    } else {
        add(kStart, kSlot, true);
        add(kSearch, kSlot, true);
        add(kNone, kSectionGap);
        for (int i = 0; i < Count(g.groups); i++) add(i, kSlot, true);
        add(kPlus, kPlusW);
        for (int i = 0; i < Count(g.openApps); i++) add(kOpen - i, kSlot, true);
        if (!g.openApps.empty()) add(kNone, kSectionGap);
        add(kStats, level > 0 ? MeterBarsWidth() : MeterCount() * (Vertical() ? kRingH : kRingW));
        add(kNone, kSectionGap);
        add(kTray, kTrayW);
        add(kIme, kImeW);
        add(kQuick, kQuickW);
        add(kClock, Vertical() ? kClockH : kClockW);
    }
    next.width = kGripW + x + (folded ? 0 : kEdgeW);
    return next;
}

// Folders and apps kept on the dock are numbered from zero up, open apps from kOpen down.
int IndexOf(int code) { return code <= kOpen ? kOpen - code : code; }
int Neighbors(int code) { return code <= kOpen ? Count(g.openApps) : Count(g.groups); }

// The place on the dock that is being dragged, if it is one of them.
int HeldPlace() { return g.reordering ? g.press : GroupIndex(g.dragged); }

float RoomBefore(int code) {
    if (code == kPlus) return g.plusRoom;
    if (code == kStats) return g.layout.level == kFoldedLevel ? 0 : g.endRoom;
    if (code >= 0) return code < Count(g.groups) ? g.groups[code].room : 0;
    return code <= kOpen && kOpen - code < Count(g.openApps) ? g.openApps[kOpen - code].room : 0;
}

// Icons near the pointer swell and push the others outwards, while the spot under the pointer stays put. Room made for
// what is dragged pushes to both sides.
void Arrange(Layout& layout) {
    float first = layout.width, last = 0;
    for (auto& segment : layout.segments) {
        segment.zoom = 1;
        if (!segment.grows) continue;
        first = std::min(first, segment.start);
        last = std::max(last, segment.start + segment.width);
        float distance = std::abs(segment.start + segment.width / 2 - g.pointer) / kZoomReach;
        if (distance >= 1) continue;
        float swell = std::cos(distance * std::numbers::pi_v<float> / 2);
        segment.zoom += kZoomGain * g.zoom * swell * swell;
    }
    float anchor = first < last ? std::clamp(g.pointer, first, last) : 0, x = 0, moved = 0, made = 0;
    for (auto& segment : layout.segments) {
        if (anchor >= segment.start) moved = x + std::min(anchor - segment.start, segment.width) * segment.zoom;
        made += RoomBefore(segment.code);
        segment.x = x + made;
        x += segment.width * segment.zoom;
    }
    g.trayStart = g.trayEnd = 0;
    for (auto& segment : layout.segments) {
        segment.x += anchor - moved - made / 2;
        if (segment.code > kOpen) continue;
        if (g.trayEnd == 0) g.trayStart = segment.x - RoomBefore(segment.code);
        g.trayEnd = segment.End() + g.endRoom;
    }
    if (!g.reordering) return;
    // A place being moved stays under the pointer while the others give way.
    auto held = std::ranges::find(layout.segments, g.press, &Segment::code);
    if (held == layout.segments.end()) return;
    const float begin = held->start - IndexOf(g.press) * kSlot;
    held->x = std::clamp(g.pointer - g.grip, begin, begin + (Neighbors(g.press) - 1) * kSlot);
}

Layout ChooseLayout(float available) {
    if (g.collapsed && !g.peek) return LayoutAt(kFoldedLevel);
    int level = g.level;
    while (level < kFoldedLevel - 1 && LayoutAt(level).width > available) level++;
    return LayoutAt(level);
}

// The dock is centered, so while it folds both sides close in on the content.
float ContentLeft() { return g.margin + kGripW + (g.shown - g.layout.width) / 2; }

// The visible dock within its window, wider than g.shown while icons are swollen or make room.
D2D1_RECT_F Panel() {
    const auto& segments = g.layout.segments;
    const auto& last = segments.back();
    return {g.margin + segments.front().x, kZoomRise, g.margin + g.shown + last.End() - (last.start + last.width),
            kZoomRise + g.shownH};
}

// The dock is worked out as if it lay at the bottom: a place along it, and a depth towards the screen edge.
// These turn that into a point in its window and back.
D2D1_POINT_2F ToWindow(float along, float depth) {
    if (g.side == Side::Left) return {kZoomRise + g.shownH - depth, along};
    return g.side == Side::Right ? D2D1::Point2F(depth, along) : D2D1::Point2F(along, depth);
}

D2D1_RECT_F ToWindow(const D2D1_RECT_F& r) {
    auto a = ToWindow(r.left, r.top), b = ToWindow(r.right, r.bottom);
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
}

// Where the icon of a place is drawn.
D2D1_RECT_F IconArea(const Segment& place) {
    const float middle = ContentLeft() + place.Center(), reach = kApp * place.zoom / 2;
    const float bottom = kZoomRise + g.shownH - g.layout.height + kIconBottom;
    return ToWindow({middle - reach, bottom - 2 * reach, middle + reach, bottom});
}

D2D1_POINT_2F FromWindow(POINT at) {
    float x = at.x / g.scale, y = at.y / g.scale;
    if (g.side == Side::Left) return {y, kZoomRise + g.shownH - x};
    return g.side == Side::Right ? D2D1::Point2F(y, x) : D2D1::Point2F(x, y);
}

double RamPercent() { return g.sample.ramTotal > 0 ? g.sample.ramUsed / g.sample.ramTotal * 100 : -1; }

struct Reading {
    const wchar_t* name;
    double percent;  // Below zero when unknown.
    std::wstring detail;
    bool hot;
    Hue hue;

    float Part() const { return static_cast<float>(std::clamp(percent, 0.0, 100.0) / 100); }
    D2D1_COLOR_F Color() const { return Tint(hot || percent >= 90 ? kAlert : hue); }
};

// As many as MeterCount says.
std::vector<Reading> Readings() {
    const auto& now = g.sample;
    std::vector<Reading> readings{
        {L"CPU", now.cpu, std::format(L"{:.1f} GHz", now.ghz), false, kAccent},
        {L"RAM", RamPercent(), std::format(L"{:.0f} / {:.0f} GB", now.ramUsed, now.ramTotal), false, kAccent}};
    if (now.gpu)
        readings.push_back({L"GPU", now.gpuLoad, now.gpuTemp ? std::format(L"{}°C", now.gpuTemp) : L"", now.gpuTemp >= 85, kGreen});
    if (now.vramTotal > 0)
        readings.push_back({L"VRAM", now.vramUsed / now.vramTotal * 100,
                            std::format(L"{:.1f} / {:.0f} GB", now.vramUsed, now.vramTotal), false, kGreen});
    return readings;
}

void DrawMini() {
    const bool folded = g.layout.level == kFoldedLevel;
    const float low = folded ? 6.0f : 17.0f, high = (folded ? kFoldedH : kBarHeight) - low;
    float at = kMiniPad;
    for (auto& reading : Readings()) {
        float filled = (high - low) * reading.Part();
        if (Vertical()) {
            g.bar.Fill({low, at, high, at + kMiniBar}, 2, Ink(0.18f));
            if (filled >= 1) g.bar.Fill({low, at, low + filled, at + kMiniBar}, 2, reading.Color());
        } else {
            g.bar.Fill({at, low, at + kMiniBar, high}, 2, Ink(0.18f));
            if (filled >= 1) g.bar.Fill({at, high - filled, at + kMiniBar, high}, 2, reading.Color());
        }
        at += kMiniBar + kMiniGap;
    }
}

void DrawRing(D2D1_POINT_2F center, float part, D2D1_COLOR_F color) {
    auto& s = g.bar;
    s.brush->SetColor(Ink(0.14f));
    s.rt->DrawEllipse({center, kRing, kRing}, s.brush.Get(), 4);
    if (part < 0.01f) return;
    float angle = 2 * std::numbers::pi_v<float> * std::min(part, 0.999f);  // An arc cannot end where it starts.
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    g_d2d->CreatePathGeometry(&path);
    path->Open(&sink);
    sink->BeginFigure({center.x, center.y - kRing}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc({{center.x + kRing * std::sin(angle), center.y - kRing * std::cos(angle)}, {kRing, kRing}, 0,
                  D2D1_SWEEP_DIRECTION_CLOCKWISE, part > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    s.brush->SetColor(color);
    s.rt->DrawGeometry(path.Get(), s.brush.Get(), 4, g.round.Get());
}

void DrawStats() {
    float at = 0;
    for (auto& reading : Readings()) {
        auto center = Vertical() ? D2D1::Point2F(kBarHeight / 2, at + 24) : D2D1::Point2F(at + kRingW / 2, 26);
        DrawRing(center, reading.Part(), reading.Color());
        g.bar.Text(reading.percent < 0 ? L"–" : std::format(L"{:.0f}", reading.percent), g.figure.Get(),
                   {center.x - kRing, center.y - 10, center.x + kRing, center.y + 10}, Ink(0.95f));
        g.bar.Text(reading.name, g.note.Get(), {center.x - 28, center.y + 21, center.x + 28, center.y + 35}, Ink(0.92f));
        at += Vertical() ? kRingH : kRingW;
    }
}

void DrawSeparator(float x, float y) {
    float w = Vertical() ? 18.0f : 0.5f, h = Vertical() ? 0.5f : 18.0f;
    g.bar.Fill({x - w, y - h, x + w, y + h}, 0.5f, Ink(0.22f));
}

// Looks like any other separator until it is of use.
void DrawPlus(float x, float y) {
    bool active = g.hover == kPlus || g.drop == kPlus;
    if (!active && (g.reordering || (g.drop == kNone && g.dropGap == kNone))) return DrawSeparator(x, y);
    float w = Vertical() ? 17 : kPlusW / 2, h = Vertical() ? kPlusW / 2 : 17;
    g.bar.Fill({x - w, y - h, x + w, y + h}, 8, Ink(active ? 0.24f : 0.10f));
    g.bar.Plus(x, y, 6, Ink(active ? 1.0f : 0.7f));
}

constexpr D2D1_RECT_F kTile{(kSlot - kApp) / 2, kIconBottom - kApp, (kSlot + kApp) / 2, kIconBottom};
constexpr float kTileRadius = 11;
constexpr D2D1_POINT_2F kTileCorner{kTile.right, kTile.top};

void DrawPlace(int index, bool zoomed) {
    auto& s = g.bar;
    const auto& group = g.groups[index];
    auto draw = [&](const Item& item, float x, float y, float size) {
        auto& icon = zoomed ? item.zoomed : item.rest;
        if (icon) s.rt->DrawBitmap(icon.Get(), D2D1::RectF(x, y, x + size, y + size), item.path == g.dragged ? 0.35f : 1.0f);
    };
    if (group.single) {
        draw(group.items[0], kTile.left, kTile.top, kApp);
    } else {
        s.Fill(kTile, kTileRadius, D2D1::ColorF(group.color, index == g.popupGroup ? 1.0f : 0.85f));
        // Four icons fit; running apps take precedence so an open one is always in sight.
        std::vector<const Item*> preview;
        for (bool running : {true, false})
            for (auto& item : group.items)
                if (item.windows.empty() != running) preview.push_back(&item);
        for (int n = 0; n < std::min(Count(preview), 4); n++)
            draw(*preview[n], kTile.left + 4 + (n % 2) * (kMini + 2), kTile.top + 4 + (n / 2) * (kMini + 2), kMini);
    }
    if (index == g.drop) {
        s.brush->SetColor(Ink(0.95f));
        s.rt->DrawRoundedRectangle({kTile, kTileRadius, kTileRadius}, s.brush.Get(), 2.5f);
    }
    int alerts = 0;
    for (auto& item : group.items) alerts += Alerts(item.id);
    DrawBadge(s, kTileCorner, alerts);
}

void DrawOpenApp(const OpenApp& app, bool zoomed) {
    if (std::ranges::count(app.windows, g.front))
        g.bar.Fill({kTile.left - 4, kTile.top - 3, kTile.right + 4, kTile.bottom + 3}, kTileRadius + 2, Ink(0.24f));
    if (auto& icon = zoomed ? app.zoomed : app.icon) g.bar.rt->DrawBitmap(icon.Get(), kTile);
    DrawBadge(g.bar, kTileCorner, Alerts(app.id));
}

void DrawClock() {
    auto& s = g.bar;
    wchar_t half[16]{}, time[64]{}, date[64]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"h:mm", time, 64);
    if (Vertical()) {
        GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"tt", half, 16);
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"M/d (ddd)", date, 64, nullptr);
        s.Text(half, g.note.Get(), {0, 4, kBarHeight, 18}, Ink(0.92f));
        s.Text(time, g.strong.Get(), {0, 18, kBarHeight, 38}, Ink(0.95f));
        s.Text(date, g.note.Get(), {0, 39, kBarHeight, 53}, Ink(0.92f));
        return;
    }
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, L"M월 d일 (ddd)", date, 64, nullptr);
    s.Text(time, g.strong.Get(), {0, 13, kClockW, 33}, Ink(0.95f));
    s.Text(date, g.note.Get(), {0, 35, kClockW, 51}, Ink(0.92f));
}

// While the dock shrinks it still has places for a folder or app that is already gone.
bool Exists(int code) { return code <= kOpen ? kOpen - code < Count(g.openApps) : code < Count(g.groups); }

// Draws one part of the dock, upright, with its own top left corner at zero.
void DrawSegment(const Segment& segment) {
    auto& s = g.bar;
    const float w = Vertical() ? g.layout.height : segment.width, h = Vertical() ? segment.width : g.layout.height;
    const D2D1_RECT_F box{0, 0, w, h};
    const int code = segment.code;
    const bool zoomed = segment.zoom > 1.02f;
    if (!segment.grows && code != kNone && code != kPlus && code == g.hover && g.layout.level != kFoldedLevel)
        s.Fill(Vertical() ? D2D1::RectF(6, 0, w - 6, h) : D2D1::RectF(0, 6, w, h - 6), 12, Ink(0.12f));
    if (code >= 0) {
        DrawPlace(code, zoomed);
    } else if (code <= kOpen) {
        DrawOpenApp(g.openApps[kOpen - code], zoomed);
    } else if (code == kNone) {
        DrawSeparator(w / 2, h / 2);
    } else if (code == kPlus) {
        DrawPlus(w / 2, h / 2);
    } else if (code == kStart) {
        s.Fill(kTile, kTileRadius, D2D1::ColorF(0xF5F5F7));
        for (int i = 0; i < 4; i++) {
            float x = kTile.left + 11 + (i % 2) * 12.5f, y = kTile.top + 11 + (i / 2) * 12.5f;
            s.Fill({x, y, x + 11.5f, y + 11.5f}, 1.5f, D2D1::ColorF(0x0078D4));
        }
    } else if (code == kSearch) {
        s.Fill(kTile, kTileRadius, D2D1::ColorF(0x5A5A60));
        const D2D1_POINT_2F lens{kTile.left + 20.5f, kTile.top + 20.5f};
        s.brush->SetColor(D2D1::ColorF(0xFFFFFF));
        s.rt->DrawEllipse({lens, 9, 9}, s.brush.Get(), 3);
        s.rt->DrawLine({lens.x + 7, lens.y + 7}, {lens.x + 14, lens.y + 14}, s.brush.Get(), 3.5f, g.round.Get());
    } else if (code == kStats) {
        if (g.layout.level == 0) DrawStats();
        else DrawMini();
    } else if (code == kTray) {
        s.Text(L"\uE70E", g.glyph.Get(), box, Ink(0.8f));
    } else if (code == kIme) {
        s.Text(g.hangul ? L"한" : L"A", g.strong.Get(), box, Ink(0.9f));
    } else if (code == kQuick) {
        s.Text(L"\uE839", g.glyph.Get(), Vertical() ? D2D1::RectF(0, 2, w, h / 2) : D2D1::RectF(2, 0, w / 2, h), Ink(0.9f));
        s.Text(L"\uE767", g.glyph.Get(), Vertical() ? D2D1::RectF(0, h / 2, w, h - 2) : D2D1::RectF(w / 2, 0, w - 2, h),
               Ink(0.9f));
    } else if (code == kClock) {
        DrawClock();
    }
}

std::vector<HWND> WindowsAt(int code) {
    if (code <= kOpen) return g.openApps[kOpen - code].windows;
    std::vector<HWND> windows;
    for (auto& item : g.groups[code].items) windows.insert(windows.end(), item.windows.begin(), item.windows.end());
    return windows;
}

int WindowCount(int code) {
    if (code <= kOpen) return Count(g.openApps[kOpen - code].windows);
    int count = 0;
    for (auto& item : g.groups[code].items) count += Count(item.windows);
    return count;
}

std::wstring TipText(int code) {
    if (!Exists(code)) return {};
    if (code >= 0) {
        const auto& group = g.groups[code];
        if (code != g.drop) return group.name;
        return group.single ? L"새 폴더로 묶기" : std::format(L"{}에 넣기", group.name);
    }
    if (code <= kOpen) {
        const auto& app = g.openApps[kOpen - code];
        if (app.windows.size() != 1) return app.name;
        const auto title = TextOf(app.windows[0]);
        return title == app.name ? title : app.name + L"\n" + title;
    }
    switch (code) {
    case kStart: return L"시작";
    case kSearch: return L"검색";
    case kPlus: return L"새 폴더";
    case kTray: return L"숨겨진 아이콘";
    case kIme: return L"한/영 전환";
    case kQuick: return L"네트워크, 소리";
    case kClock: return L"알림, 달력";
    case kStats: break;
    default: return {};
    }
    std::wstring text;
    for (auto& reading : Readings()) {
        if (reading.percent < 0) continue;
        text += std::format(L"{}{}  {:.0f}%", text.empty() ? L"" : L"\n", reading.name, reading.percent);
        if (!reading.detail.empty()) text += L"  ·  " + reading.detail;
    }
    return text;
}

// Where something of this size goes to lie beside a place on the dock, at this depth of it but on the screen.
POINT Beside(const Segment& place, float depth, float distance, SIZE size) {
    const auto at = ToWindow(ContentLeft() + place.Center(), depth);
    const long gap = std::lround(distance * g.ui);
    POINT corner{g.barRect.left + std::lround(at.x * g.scale), g.barRect.top + std::lround(at.y * g.scale)};
    corner.x += g.side == Side::Left ? gap : g.side == Side::Right ? -gap - size.cx : -size.cx / 2;
    corner.y -= Vertical() ? size.cy / 2 : gap + size.cy;
    const RECT& screen = g.monitor;
    return {std::clamp(corner.x, screen.left, std::max(screen.left, screen.right - size.cx)),
            std::clamp(corner.y, screen.top, std::max(screen.top, screen.bottom - size.cy))};
}

// What is under the pointer, floating beside it.
void UpdateTip() {
    const int code = g.drop != kNone ? g.drop : g.hover;
    const bool busy = g.popupGroup >= 0 || g.preview.place != kNone || g.menuOpen || g.reordering;
    const auto name = busy ? L"" : TipText(code);
    auto place = std::ranges::find(g.layout.segments, code, &Segment::code);
    if (name.empty() || place == g.layout.segments.end()) {
        ShowWindow(g.tip.hwnd, SW_HIDE);
        return;
    }
    const auto text = TextSize(name, g.body.Get());
    float width = text.width + 26, height = text.height + 12;
    SIZE size{std::lround(width * g.ui), std::lround(height * g.ui)};
    g.tip.Begin(size, g.ui);
    g.tip.rt->Clear(D2D1::ColorF(0, 0.0f));
    g.tip.Fill({0, 0, width, height}, 9, g.light ? D2D1::ColorF(0xFAFAFA, 0.97f) : D2D1::ColorF(0x3A3A3F, 0.97f));
    g.tip.Text(name, g.body.Get(), {4, 0, width - 4, height}, Ink(0.95f));
    g.tip.End(Beside(*place, kZoomRise + kIconBottom - (kIconBottom - 6) * place->zoom, 12, size));
    if (!IsWindowVisible(g.tip.hwnd))
        SetWindowPos(g.tip.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

D2D1_RECT_F PreviewCell(int index) {
    const auto& preview = g.preview;
    const float w = preview.pictures ? kPreviewW : kPreviewRowW, h = preview.pictures ? kPreviewH : kPreviewRowH;
    const float x = kPreviewPad + index / preview.rows * w, y = kPreviewPad + index % preview.rows * h;
    return {x, y, x + w, y + h};
}

D2D1_RECT_F PreviewCross(const D2D1_RECT_F& cell) { return {cell.right - 25, cell.top + 3, cell.right - 3, cell.top + 25}; }

void DrawPreview() {
    auto& preview = g.preview;
    auto& s = preview.surface;
    const SIZE size{preview.area.right - preview.area.left, preview.area.bottom - preview.area.top};
    const D2D1_RECT_F panel{0.5f, 0.5f, size.cx / g.ui - 0.5f, size.cy / g.ui - 0.5f};
    s.Begin(size, g.ui);
    s.rt->Clear(D2D1::ColorF(0, 0.0f));
    FillPanel(s, panel, 14);
    s.brush->SetColor(Ink(0.18f));
    s.rt->DrawRoundedRectangle({panel, 14, 14}, s.brush.Get(), 1);
    for (int i = 0; i < Count(preview.windows); i++) {
        const auto cell = PreviewCell(i), cross = PreviewCross(cell);
        const bool over = i == preview.hover;
        if (over) s.Fill(cell, 9, Ink(0.12f));
        const float top = cell.top + (preview.pictures ? 6 : 8);
        s.Text(TextOf(preview.windows[i]), g.hint.Get(),
               {cell.left + 8, top, (over ? cross.left : cell.right) - 4, top + 18}, Ink(0.92f));
        if (!over) continue;
        if (preview.cross) s.Fill(cross, 6, Tint(kAlert));
        const float x = (cross.left + cross.right) / 2, y = (cross.top + cross.bottom) / 2;
        const auto ink = preview.cross ? D2D1::ColorF(0xFFFFFF) : Ink(0.8f);
        s.Line({x - 4, y - 4}, {x + 4, y + 4}, 1.5f, ink);
        s.Line({x - 4, y + 4}, {x + 4, y - 4}, 1.5f, ink);
    }
    s.End({preview.area.left, preview.area.top});
    s.behind.Shape(preview.area, {0, 0, static_cast<float>(size.cx), static_cast<float>(size.cy)}, 14 * g.ui);
    s.behind.Follow(g.blur);
}

void EndPictures() {
    for (HTHUMBNAIL live : g.preview.live) DwmUnregisterThumbnail(live);
    g.preview.live.clear();
}

void ClosePreview() {
    auto& preview = g.preview;
    KillTimer(g.bar.hwnd, kTimerPreview);
    if (preview.place == kNone) return;
    EndPictures();
    ShowWindow(preview.surface.hwnd, SW_HIDE);
    preview.windows.clear();
    preview.place = preview.hover = kNone;
    preview.cross = false;
}

// Windows itself draws the pictures, live, over what is drawn here.
void ShowPictures() {
    auto& preview = g.preview;
    for (int i = 0; i < Count(preview.windows); i++) {
        HTHUMBNAIL live = nullptr;
        SIZE whole{};
        if (FAILED(DwmRegisterThumbnail(preview.surface.hwnd, preview.windows[i], &live))) continue;
        preview.live.push_back(live);
        if (FAILED(DwmQueryThumbnailSourceSize(live, &whole)) || whole.cx <= 0 || whole.cy <= 0) continue;
        const auto cell = PreviewCell(i);
        const float fit = std::min({kPictureW / whole.cx, kPictureH / whole.cy, 1 / g.ui});
        const float w = whole.cx * fit / 2, h = whole.cy * fit / 2;
        const float x = (cell.left + cell.right) / 2, y = cell.top + kPreviewTitleH + kPictureH / 2;
        DWM_THUMBNAIL_PROPERTIES look{DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY | DWM_TNP_VISIBLE};
        look.rcDestination = {std::lround((x - w) * g.ui), std::lround((y - h) * g.ui), std::lround((x + w) * g.ui),
                              std::lround((y + h) * g.ui)};
        look.opacity = 255;
        look.fVisible = TRUE;
        DwmUpdateThumbnailProperties(live, &look);
    }
}

void ShowPreview() {
    auto& preview = g.preview;
    auto place = std::ranges::find(g.layout.segments, preview.place, &Segment::code);
    if (place == g.layout.segments.end()) return ClosePreview();
    EndPictures();
    const RECT& screen = g.monitor;
    const float wide = (screen.right - screen.left) / g.ui - 2 * kPreviewPad;
    const float high = ((Vertical() ? screen.bottom : g.barRect.top) - screen.top) / g.ui - 2 * kPreviewPad;
    const int count = Count(preview.windows);
    preview.pictures = count * (Vertical() ? kPreviewH : kPreviewW) <= (Vertical() ? high : wide);
    preview.rows = !preview.pictures ? std::min(count, static_cast<int>(high / kPreviewRowH)) : Vertical() ? count : 1;
    const float right = PreviewCell(count - 1).right, bottom = PreviewCell(preview.rows - 1).bottom;
    const SIZE size{std::lround((right + kPreviewPad) * g.ui), std::lround((bottom + kPreviewPad) * g.ui)};
    // Clear of icons that are swollen.
    const POINT corner = Beside(*place, g.magnify ? 6 : kZoomRise, 8, size);
    preview.area = {corner.x, corner.y, corner.x + size.cx, corner.y + size.cy};
    DrawPreview();
    SetWindowPos(preview.surface.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (preview.pictures) ShowPictures();
}

// Whether a place on the dock is an app with several windows, and nothing is going on that they would be in the way of.
bool HasChoice(int code) {
    if (g.popupGroup >= 0 || g.menuOpen || g.press != kNone || !Exists(code)) return false;
    return (code <= kOpen || (code >= 0 && g.groups[code].single)) && WindowCount(code) > 1;
}

void OpenPreview(int code) {
    ClosePreview();
    g.preview.place = code;
    g.preview.windows = WindowsAt(code);
    g.preview.away = 0;
    ShowPreview();
    UpdateTip();
    SetTimer(g.bar.hwnd, kTimerPreview, 100, nullptr);
}

// The pointer has moved on to another place. Once the windows of one app are out, those of others follow at once.
void PreviewAt(int code) {
    const bool open = g.preview.place != kNone;
    if (!HasChoice(code)) {
        if (!open) KillTimer(g.bar.hwnd, kTimerPreview);
    } else if (!open) {
        SetTimer(g.bar.hwnd, kTimerPreview, kPreviewDelay, nullptr);
    } else if (code != g.preview.place) {
        OpenPreview(code);
    }
}

// Shows the windows of an app the pointer has come to rest on, until it has left both the app and them.
void WatchPreview() {
    auto& preview = g.preview;
    if (preview.place == kNone) {
        KillTimer(g.bar.hwnd, kTimerPreview);
        if (HasChoice(g.hover)) OpenPreview(g.hover);
        return;
    }
    auto now = Exists(preview.place) ? WindowsAt(preview.place) : std::vector<HWND>{};
    std::erase_if(now, [](HWND hwnd) { return !IsWindowVisible(hwnd); });
    if (std::ranges::find_first_of(now, preview.windows) == now.end()) return ClosePreview();
    POINT cursor;
    GetCursorPos(&cursor);
    // On the way from the app to its windows the pointer is over neither.
    RECT reach = preview.area;
    const long rise = std::lround(kZoomRise * g.scale);
    if (g.side == Side::Bottom) reach.bottom = g.barRect.top + rise;
    else if (g.side == Side::Left) reach.left = g.barRect.right - rise;
    else reach.right = g.barRect.left + rise;
    const bool on = g.hover == preview.place || (g.hover == kNone && PtInRect(&reach, cursor));
    preview.away = on ? 0 : preview.away + 1;
    if (preview.away == 3) return ClosePreview();
    if (std::ranges::is_permutation(now, preview.windows)) return;
    preview.windows = std::move(now);
    preview.hover = kNone;
    ShowPreview();
}

LRESULT CALLBACK PreviewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto& preview = g.preview;
    switch (message) {
    case WM_WINDOWPOSCHANGED:
        preview.surface.behind.Follow(g.blur);
        break;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        const D2D1_POINT_2F at{GET_X_LPARAM(lparam) / g.ui, GET_Y_LPARAM(lparam) / g.ui};
        int hover = kNone;
        for (int i = 0; i < Count(preview.windows); i++)
            if (Contains(PreviewCell(i), at)) hover = i;
        const bool cross = hover != kNone && Contains(PreviewCross(PreviewCell(hover)), at);
        if (hover == preview.hover && cross == preview.cross) return 0;
        preview.hover = hover;
        preview.cross = cross;
        preview.pressed = false;
        DrawPreview();
        return 0;
    }
    case WM_MOUSELEAVE:
        if (std::exchange(preview.hover, kNone) != kNone) DrawPreview();
        return 0;
    case WM_LBUTTONDOWN:
        preview.pressed = true;
        return 0;
    case WM_LBUTTONUP: {
        if (!std::exchange(preview.pressed, false) || preview.hover == kNone) return 0;
        const HWND chosen = preview.windows[preview.hover];
        if (preview.cross) {
            CloseWindows({chosen});
        } else {
            ClosePreview();
            ShowAppWindow(chosen);
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void DrawBar() {
    auto& s = g.bar;
    Arrange(g.layout);
    s.Begin({g.barRect.right - g.barRect.left, g.barRect.bottom - g.barRect.top}, g.scale);
    s.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    s.rt->Clear(D2D1::ColorF(0, 0.0f));
    const auto panel = Panel();
    const D2D1_RECT_F inner = ToWindow({panel.left + 0.5f, panel.top + 0.5f, panel.right - 0.5f, panel.bottom - 0.5f});
    const float radius = std::min(20.0f, g.shownH / 2);
    FillPanel(s, inner, radius);
    s.brush->SetColor(Ink(0.2f));
    s.rt->DrawRoundedRectangle({inner, radius, radius}, s.brush.Get(), 1);

    // The arrow that folds the dock stays out of sight until the pointer is near.
    if (g.collapsed || g.hover != kNone || g.resizing) {
        bool grip = g.hover == kGrip || g.hover == kEdge || g.hover == kTop || g.resizing;
        float middle = (panel.top + panel.bottom) / 2, reach = std::min(5.0f, g.shownH / 5);
        float tip = panel.left + (g.collapsed ? 6.0f : kGripW - 4), tail = panel.left + (g.collapsed ? kGripW - 4 : 6.0f);
        s.Line(ToWindow(tail, middle - reach), ToWindow(tip, middle), 1.5f, Ink(grip ? 1.0f : 0.45f));
        s.Line(ToWindow(tip, middle), ToWindow(tail, middle + reach), 1.5f, Ink(grip ? 1.0f : 0.45f));
    }

    // A folding dock is smaller than what is on it. Swollen icons rise above it as long as it is as high as ever.
    const bool folding = g.animateStart != 0;
    const float roof = g.shownH == g.layout.height ? 0 : panel.top;
    if (folding)
        s.rt->PushAxisAlignedClip(ToWindow({panel.left + kGripW, roof, panel.right, panel.bottom}), D2D1_ANTIALIAS_MODE_ALIASED);
    const float left = ContentLeft(), top = kZoomRise + g.shownH - g.layout.height;
    const int held = HeldPlace();
    // What a place that has just come is short of.
    auto lack = [&](const Segment& segment) {
        return segment.grows && (held == kNone || segment.code != held) ? std::max(-RoomBefore(segment.code), 0.0f) : 0;
    };
    // Open apps lie in a tray of their own.
    if (!g.openApps.empty() && g.trayEnd > g.trayStart)
        s.Fill(ToWindow({left + g.trayStart, top + 3, left + g.trayEnd, top + kBarHeight - 3}), 15, Ink(0.17f));

    using Matrix = D2D1::Matrix3x2F;
    auto draw = [&](const Segment& segment) {
        const D2D1_SIZE_F zoom{segment.zoom, segment.zoom};
        // One that something is about to be dropped into reaches out for it.
        const float lift = segment.code >= 0 && segment.code == g.drop ? 1.18f : 1.0f;
        const float grown = std::max(1 - lack(segment) / kSlot, 0.01f), x = left + segment.x + lack(segment) / 2;
        Matrix at = Matrix::Scale({lift * grown, lift * grown}, {kSlot / 2, kIconBottom - kApp / 2});
        if (Vertical()) {
            // An icon is drawn in a place kSlot wide and kBarHeight high; upright those trade places.
            constexpr float depth = kIconBottom - kApp / 2;
            auto corner = ToWindow({0, top, 0, top + g.layout.height});
            bool mirrored = g.side == Side::Left;
            float across = mirrored ? kBarHeight - depth : depth, fixed = mirrored ? kBarHeight - kIconBottom : kIconBottom;
            if (segment.grows) at = at * Matrix::Translation(across - kSlot / 2, kSlot / 2 - depth);
            at = at * Matrix::Scale(zoom, {fixed, 0}) * Matrix::Translation(corner.left, x);
        } else {
            at = at * Matrix::Scale(zoom, {0, kIconBottom}) * Matrix::Translation(x, top);
        }
        s.rt->SetTransform(at);
        DrawSegment(segment);
    };
    // A place being moved comes last, over the others. One that is off the dock is under the pointer.
    for (auto& segment : g.layout.segments)
        if (Exists(segment.code) && (held == kNone || segment.code != held)) draw(segment);
    if (g.reordering)
        for (auto& segment : g.layout.segments)
            if (segment.code == held) draw(segment);
    s.rt->SetTransform(Matrix::Identity());
    for (auto& segment : g.layout.segments) {
        const bool here = (g.reordering || held == kNone || segment.code != held) && lack(segment) == 0;
        if ((segment.code >= 0 || segment.code <= kOpen) && Exists(segment.code) && here) {
            // One dot for a place that is open; among the open apps, one for every window up to three.
            const int dots = std::min(WindowCount(segment.code), segment.code <= kOpen ? 3 : 1);
            for (int i = 0; i < dots; i++)
                DrawRunning(s, ToWindow(left + segment.Center() + (i - (dots - 1) / 2.0f) * 7, top + kIconBottom + 6));
        }
    }
    if (folding) s.rt->PopAxisAlignedClip();
    // Nothing may stick out onto a screen below, least of all while the dock slides away.
    const RECT part = s.End({g.barRect.left, g.barRect.top}, g.monitor);
    const float x = static_cast<float>(g.barRect.left - part.left), y = static_cast<float>(g.barRect.top - part.top);
    s.behind.Shape(part, {x + inner.left * g.scale, y + inner.top * g.scale, x + inner.right * g.scale,
                          y + inner.bottom * g.scale}, radius * g.scale);
    s.behind.Follow(g.blur);
    UpdateTip();
}

void PlaceBar() {
    // Enough for icons to swell and make room, in steps so that the window seldom changes size.
    float made = 0;
    for (auto& segment : g.layout.segments) made += RoomBefore(segment.code);
    g.margin = kZoomPad + std::ceil(std::max(made, 0.0f) / (2 * kSlot)) * kSlot;
    long length = std::lround((g.shown + 2 * g.margin) * g.scale), depth = std::lround((g.shownH + kZoomRise) * g.scale);
    long away = std::lround(g.slide * (g.shownH * g.scale + 2 * kDockMargin * g.ui));
    g.dockCenter = Vertical() ? (g.monitor.top + g.monitor.bottom) / 2 : (g.monitor.left + g.monitor.right) / 2;
    long from = g.dockCenter - length / 2, to = from + length;
    if (g.side == Side::Left) g.barRect = {g.dockEdge - away, from, g.dockEdge - away + depth, to};
    else if (g.side == Side::Right) g.barRect = {g.dockEdge + away - depth, from, g.dockEdge + away, to};
    else g.barRect = {from, g.dockEdge + away - depth, to, g.dockEdge + away};
    DrawBar();
}

// In a full-screen app the dock is out of the way in every mode. While its settings are open it shows what they do.
bool OutOfWay() {
    return (g.fullscreen || (g.mode == Mode::Hidden && !IsWindowVisible(g.settings.hwnd))) && !g.revealed;
}

// Moves the places on the dock apart where what is dragged would go, and together everywhere else. True once done.
bool MakeRoom() {
    const int held = HeldPlace();
    bool done = true;
    auto ease = [&](float& room, bool gap, bool hole = false) {
        done = Ease(room, (gap ? kSlot : 0) - (hole ? kSlot : 0), 0.5f) && done;
    };
    for (int i = 0; i < Count(g.groups); i++) ease(g.groups[i].room, i == g.roomGap, i == held);
    ease(g.plusRoom, g.roomGap == Count(g.groups));
    for (int i = 0; i < Count(g.openApps); i++) ease(g.openApps[i].room, kOpen - i == g.roomGap, kOpen - i == held);
    ease(g.endRoom, kOpen - Count(g.openApps) == g.roomGap);
    PlaceBar();
    return done;
}

void StepRoom() {
    const bool dock = MakeRoom(), folder = GlideItems();
    if (dock && folder) KillTimer(g.bar.hwnd, kTimerRoom);
}

// Windows keeps timers waiting while the mouse moves, and does without them while it has a drag in hand.
void RunTimers() {
    for (MSG timer; PeekMessageW(&timer, g.bar.hwnd, WM_TIMER, WM_TIMER, PM_REMOVE);) DispatchMessageW(&timer);
}

void StepSlide() {
    if (Ease(g.slide, OutOfWay() ? 1.0f : 0.0f)) KillTimer(g.bar.hwnd, kTimerSlide);
    PlaceBar();
    if (g.slide == 1) ShowWindow(g.bar.hwnd, SW_HIDE);
}

void ZoomTo(float amount) {
    if (g.zoomTo == amount) return;
    g.zoomTo = amount;
    SetTimer(g.bar.hwnd, kTimerZoom, 10, nullptr);
}

void StepZoom() {
    if (Ease(g.zoom, g.zoomTo)) KillTimer(g.bar.hwnd, kTimerZoom);
    DrawBar();
}

void SetTarget(const Layout& next) {
    const bool folds = next.level != g.target.level;
    g.target = next;
    if (!IsWindowVisible(g.bar.hwnd) || !Animated() || (!folds && !g.animateStart)) {
        KillTimer(g.bar.hwnd, kTimerAnimate);
        g.animateStart = 0;
        g.layout = next;
        g.shown = next.width;
        g.shownH = next.height;
        return;
    }
    if (!folds) return;
    if (next.width > g.layout.width) g.layout = next;
    g.fromW = g.shown;
    g.fromH = g.shownH;
    g.animateStart = GetTickCount64();
    SetTimer(g.bar.hwnd, kTimerAnimate, 10, nullptr);
}

void Animate() {
    float progress = std::min(1.0f, (GetTickCount64() - g.animateStart) / 180.0f), eased = 1 - std::pow(1 - progress, 3.0f);
    g.shown = g.fromW + (g.target.width - g.fromW) * eased;
    g.shownH = g.fromH + (g.target.height - g.fromH) * eased;
    if (progress >= 1) {
        KillTimer(g.bar.hwnd, kTimerAnimate);
        g.animateStart = 0;
        g.layout = g.target;
        g.shown = g.target.width;
        g.shownH = g.target.height;
    }
    PlaceBar();
}

// ---------------------------------------------------------------- the Windows taskbar

DWORD ReadSetting(const wchar_t* name, DWORD fallback = 0, const wchar_t* key = kSettingsKey) {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value
                                                                                                                 : fallback;
}

void WriteSetting(const wchar_t* name, DWORD value, const wchar_t* key = kSettingsKey) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &value, sizeof(value));
}

UINT_PTR TaskbarState(DWORD message, LPARAM state = 0) {
    APPBARDATA data{sizeof(data)};
    data.hWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    data.lParam = state;
    return SHAppBarMessage(message, &data);
}

// Start opens where the taskbar's icons are aligned: 0 left, 1 center.
void AlignTaskbar(DWORD alignment) {
    WriteSetting(L"TaskbarAl", alignment, kExplorerKey);
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"TraySettings"));
}

// Calls back with the taskbar of every screen.
template <class Act>
void EachTaskbar(Act&& act) {
    for (auto name : {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd"})
        for (HWND bar = nullptr; (bar = FindWindowExW(nullptr, bar, name, nullptr)) != nullptr;) act(bar);
}

// Auto-hide gives a taskbar's space back, but may leave it standing there and lets it slide in. So it is also made
// invisible and lets the mouse through. Explorer would soon show it again if its window were hidden instead.
constexpr LONG_PTR kGhost = WS_EX_LAYERED | WS_EX_TRANSPARENT;

void HideTaskbars() {
    EachTaskbar([](HWND bar) {
        const auto style = GetWindowLongPtrW(bar, GWL_EXSTYLE);
        if ((style & kGhost) == kGhost) return;
        SetWindowLongPtrW(bar, GWL_EXSTYLE, style | kGhost);
        SetLayeredWindowAttributes(bar, 0, 0, LWA_ALPHA);
    });
}

void TakeOverTaskbar() {
    if (!ReadSetting(L"Managed")) {
        WriteSetting(L"OldState", static_cast<DWORD>(TaskbarState(ABM_GETSTATE)));
        WriteSetting(L"OldAlignment", ReadSetting(L"TaskbarAl", 1, kExplorerKey));
        WriteSetting(L"Managed", 1);
    }
    AlignTaskbar(1);
    TaskbarState(ABM_SETSTATE, ABS_AUTOHIDE);
    HideTaskbars();
}

void RestoreTaskbar() {
    if (!ReadSetting(L"Managed")) return;
    EachTaskbar([](HWND bar) {
        SetWindowLongPtrW(bar, GWL_EXSTYLE, GetWindowLongPtrW(bar, GWL_EXSTYLE) & ~kGhost);
        RedrawWindow(bar, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
    });
    TaskbarState(ABM_SETSTATE, ReadSetting(L"OldState"));
    AlignTaskbar(ReadSetting(L"OldAlignment", 1));
    WriteSetting(L"Managed", 0);
}

// A second copy of the program waits for the first to end, however it ends, and brings the taskbar back.
int Guard(DWORD parent) {
    CreateMutexW(nullptr, FALSE, kGuardMutex);
    if (HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, parent)) WaitForSingleObject(process, INFINITE);
    Sleep(1000);
    if (!FindWindowW(kBarClass, nullptr)) RestoreTaskbar();
    return 0;
}

std::wstring QuotedProgramPath() { return std::format(L"\"{}\"", ProgramPath().wstring()); }

void StartGuard() {
    auto command = std::format(L"{} --guard {}", QuotedProgramPath(), GetCurrentProcessId());
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

// Keeps maximised windows clear of a pinned dock, the same way the taskbar does. In the other modes the
// registration stays, with no height, because it also reports full-screen apps.
void Reserve(float height) {
    long margin = std::lround(kDockMargin * g.ui);
    long wanted = g.mode == Mode::Pinned ? std::lround(height * g.scale) + 2 * margin : 0;
    auto edgeOf = [&](const RECT& r) {
        return g.side == Side::Left ? r.left + margin : (g.side == Side::Right ? r.right : r.bottom) - margin;
    };
    if (!g.tray) {
        g.dockEdge = edgeOf(g.monitor);
        return;
    }
    if (g.appBar && (g.resizing || g.peek || (wanted == g.reserved && EqualRect(&g.monitor, &g.reservedOn)))) return;
    APPBARDATA data{sizeof(data)};
    data.hWnd = g.bar.hwnd;
    data.uCallbackMessage = kMsgAppBar;
    if (!g.appBar) g.appBar = SHAppBarMessage(ABM_NEW, &data) != 0;
    data.uEdge = g.side == Side::Left ? ABE_LEFT : g.side == Side::Right ? ABE_RIGHT : ABE_BOTTOM;
    data.rc = g.monitor;
    for (DWORD message : {ABM_QUERYPOS, ABM_SETPOS}) {
        if (g.side == Side::Left) data.rc.right = data.rc.left + wanted;
        else if (g.side == Side::Right) data.rc.left = data.rc.right - wanted;
        else data.rc.top = data.rc.bottom - wanted;
        SHAppBarMessage(message, &data);
    }
    g.reserved = wanted;
    g.reservedOn = g.monitor;
    g.dockEdge = edgeOf(data.rc);
}

void Refresh() {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (tray != g.tray) {  // First run, or Explorer restarted and knows nothing about the dock.
        g.tray = tray;
        g.appBar = false;
        if (tray && !g.showTaskbar) TakeOverTaskbar();
    }
    if (!g.showTaskbar) HideTaskbars();
    const HMONITOR screen = HomeScreen();
    const RECT area = AreaOf(screen);
    if (IsRectEmpty(&area)) return;  // All of them asleep.
    g.monitor = area;
    if (const float ui = ScalingOf(screen); ui != g.ui) {
        g.ui = ui;
        g.iconScale = 0;
    }
    // Windows does not say which screen its report is about.
    g.fullscreen = GetSystemMetrics(SM_CMONITORS) > 1 ? Covered() : g.reported;
    if (bool watch = g.fullscreen || g.mode == Mode::Hidden; watch != g.watching) {
        g.watching = watch;
        g.revealed = false;
        g.edgeTicks = 0;
        if (watch) SetTimer(g.bar.hwnd, kTimerEdge, kEdgeInterval, nullptr);
        else KillTimer(g.bar.hwnd, kTimerEdge);
    }
    if (OutOfWay()) {
        ClosePopup();
        if (g.fullscreen) g.slide = 1;  // Off a full-screen app at once.
        if (g.slide == 1) {
            ShowWindow(g.bar.hwnd, SW_HIDE);
            ShowWindow(g.tip.hwnd, SW_HIDE);
            if (g.appBar) return;  // Nothing to draw, but a first run still has to register.
        }
    }
    g.scale = g.ui * g.size * g.fit;
    g.light = ReadSetting(L"SystemUsesLightTheme", 0, kThemeKey) != 0;
    if (g.scale != g.iconScale && !g.resizing) {
        ClosePopup();
        g.iconScale = g.scale;
        g.groups.clear();  // Every icon is needed in the new size.
        g.pins.clear();
        for (auto& app : g.openApps) app.icon = app.zoomed = nullptr;
        LoadGroups();
    }
    UpdateWindows();
    long room = Vertical() ? g.monitor.bottom - g.monitor.top : g.monitor.right - g.monitor.left;
    // More apps than fit at any width make everything smaller, in steps so that icons are not loaded again each time.
    float fit = (room / (g.ui * g.size) - 2 * kEdgeGap) / LayoutAt(kFoldedLevel - 1).width;
    fit = std::clamp(std::floor(fit * 20) / 20, 0.3f, 1.0f);
    if (fit != g.fit && !g.resizing) {
        g.fit = fit;
        return Refresh();
    }
    Layout next = ChooseLayout(room / g.scale - 2 * kEdgeGap);
    if (next.level == kFoldedLevel) ClosePopup();
    Reserve(next.height);
    SetTarget(next);
    PlaceBar();
    if (g.slide != (OutOfWay() ? 1.0f : 0.0f)) SetTimer(g.bar.hwnd, kTimerSlide, 10, nullptr);
    if (!IsWindowVisible(g.bar.hwnd) && !(OutOfWay() && g.slide == 1))
        SetWindowPos(g.bar.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// A game that hides the pointer, holds a button or owns the screen is not reaching for the dock.
bool Playing() {
    CURSORINFO cursor{sizeof(cursor)};
    QUERY_USER_NOTIFICATION_STATE state{};
    if (!GetCursorInfo(&cursor) || !(cursor.flags & CURSOR_SHOWING)) return true;
    if (GetAsyncKeyState(VK_LBUTTON) < 0 || GetAsyncKeyState(VK_RBUTTON) < 0) return true;
    return SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN;
}

// Whether something is being dragged from one window to another, for which Windows lends the source a window.
bool DragUnderway() {
    GUITHREADINFO info{sizeof(info)};
    wchar_t name[32]{};
    return GetGUIThreadInfo(0, &info) && GetClassNameW(info.hwndCapture, name, 32) && !wcscmp(name, L"CLIPBRDWNDCLASS");
}

// Slides the dock in when the pointer rests on its edge of the screen, and out after it has left.
void WatchEdge() {
    POINT cursor;
    GetCursorPos(&cursor);
    bool edge = false;
    if (PtInRect(&g.monitor, cursor)) switch (g.side) {
        case Side::Bottom: edge = cursor.y >= g.monitor.bottom - 2; break;
        case Side::Left: edge = cursor.x < g.monitor.left + 2; break;
        // Scroll bars are at the right edge, and dragging one is not reaching for the dock.
        case Side::Right:
            edge = cursor.x >= g.monitor.right - 2 && (GetAsyncKeyState(VK_LBUTTON) >= 0 || DragUnderway());
            break;
    }
    bool busy = g.popupGroup >= 0 || g.preview.place != kNone || g.menuOpen || !g.dragged.empty() ||
                GetCapture() == g.bar.hwnd;
    bool change = g.revealed ? !edge && !busy && !PtInRect(&g.barRect, cursor) : edge && !(g.fullscreen && Playing());
    g.edgeTicks = change ? g.edgeTicks + 1 : 0;
    if (g.edgeTicks < (g.revealed ? 4 : g.fullscreen || Vertical() ? 3 : 2)) return;
    g.edgeTicks = 0;
    g.revealed = !g.revealed;
    // Leaving a full-screen app hides at once in Refresh; here the pointer just moved away, so slide.
    if (g.revealed) Refresh();
    else SetTimer(g.bar.hwnd, kTimerSlide, 10, nullptr);
}

// ---------------------------------------------------------------- dock input

int BarHit(POINT at) {
    auto [x, y] = FromWindow(at);
    const auto panel = Panel();
    const bool inside = x >= panel.left && x < panel.right && y >= panel.top && y < panel.bottom;
    if (inside && x < panel.left + kGripW) return kGrip;
    if (inside && g.layout.level == kFoldedLevel) return kStats;
    if (inside && x >= panel.right - kEdgeW) return kEdge;
    int code = kNone;
    for (auto& segment : g.layout.segments) {
        float from = x - ContentLeft() - segment.x;
        if (from < 0 || from >= segment.width * segment.zoom || !Exists(segment.code)) continue;
        // A swollen icon also counts where it sticks out above the panel.
        if (segment.grows && y < panel.bottom && y >= kZoomRise + kIconBottom - (kIconBottom - 6) * segment.zoom)
            return segment.code;
        code = segment.code;
    }
    if (!inside) return kNone;
    return y < panel.top + kTopH ? kTop : code;
}

void SaveDockSize() {
    WriteSetting(L"Collapsed", g.collapsed);
    WriteSetting(L"Level", g.level);
    WriteSetting(L"Size", std::lround(g.size * 100));
}

void SetCollapsed(bool collapsed) {
    g.collapsed = collapsed;
    g.peek = false;
    KillTimer(g.bar.hwnd, kTimerShrink);
    Refresh();
    SaveDockSize();
}

// Opens a folded dock while something is dragged over it, so it can be dropped on a folder.
void Peek() {
    if (!g.collapsed || g.peek) return;
    g.peek = true;
    g.outside = 0;
    SetTimer(g.bar.hwnd, kTimerShrink, 250, nullptr);
    Refresh();
}

void ShrinkWhenLeft() {
    POINT cursor;
    GetCursorPos(&cursor);
    bool busy = g.popupGroup >= 0 || g.preview.place != kNone || g.menuOpen || GetCapture() == g.bar.hwnd;
    g.outside = busy || PtInRect(&g.barRect, cursor) ? 0 : g.outside + 1;
    if (g.outside < 2) return;
    KillTimer(g.bar.hwnd, kTimerShrink);
    g.peek = false;
    Refresh();
}

// The edge facing the screen sets the thickness; the ends step through the lengths.
void ResizeTo(POINT at) {
    if (g.press == kTop) {
        long depth = g.side == Side::Left ? at.x - g.dockEdge : g.dockEdge - (g.side == Side::Right ? at.x : at.y);
        float size = depth / (kBarHeight * g.ui);
        size = std::clamp(std::round(size * 20) / 20, kMinSize, kMaxSize);
        if (size == g.size) return;
        g.size = size;
    } else {
        float wanted = 2 * std::abs((Vertical() ? at.y : at.x) - g.dockCenter) / g.scale;
        int best = 0;
        for (int level = 1; level <= kFoldedLevel; level++)
            if (std::abs(LayoutAt(level).width - wanted) < std::abs(LayoutAt(best).width - wanted)) best = level;
        bool collapsed = best == kFoldedLevel;
        if (collapsed == g.collapsed && (collapsed || best == g.level)) return;
        g.collapsed = collapsed;
        g.peek = false;
        if (!collapsed) g.level = best;
    }
    Refresh();
}

void Press(std::initializer_list<WORD> keys) {
    std::vector<INPUT> inputs;
    auto add = [&](WORD key, DWORD flags) {
        INPUT input{INPUT_KEYBOARD};
        input.ki.wVk = key;
        input.ki.dwFlags = flags;
        inputs.push_back(input);
    };
    for (WORD key : keys) add(key, 0);
    for (auto key = std::rbegin(keys); key != std::rend(keys); ++key) add(*key, KEYEVENTF_KEYUP);
    SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

void UpdateIme() {
    if (!IsWindowVisible(g.bar.hwnd)) return;
    constexpr WPARAM kGetConversionMode = 1;
    DWORD_PTR mode = 0;
    HWND ime = ImmGetDefaultIMEWnd(GetForegroundWindow());
    if (!ime || !SendMessageTimeoutW(ime, WM_IME_CONTROL, kGetConversionMode, 0, SMTO_ABORTIFHUNG, 40, &mode)) return;
    bool hangul = (mode & IME_CMODE_NATIVE) != 0;
    if (std::exchange(g.hangul, hangul) != hangul) DrawBar();
}

void DeleteGroup(const fs::path& path) {
    int index = GroupIndex(path);
    if (index < 0) return;
    auto& group = g.groups[index];
    auto question = std::format(L"'{}' 폴더와 안의 항목 {}개를 휴지통으로 보낼까요?\n원래 앱은 삭제되지 않습니다.",
                                group.name, group.items.size());
    if (group.items.empty() || MessageBoxW(g.bar.hwnd, question.c_str(), L"TaskDeck",
                                           MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND) == IDYES)
        Recycle(path);
}

ComPtr<IShellItemArray> DroppedItems(IDataObject* data) {
    ComPtr<IShellItemArray> items;
    if (SUCCEEDED(SHCreateShellItemArrayFromDataObject(data, IID_PPV_ARGS(&items)))) return items;
    // That call needs Explorer's own format; other programs offer just a list of file paths.
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&format, &medium))) return nullptr;
    std::vector<PIDLIST_ABSOLUTE> ids;
    if (auto drop = static_cast<HDROP>(GlobalLock(medium.hGlobal))) {
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; i++) {
            std::wstring path(DragQueryFileW(drop, i, nullptr, 0), L'\0');
            DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()) + 1);
            PIDLIST_ABSOLUTE id = nullptr;
            if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &id, 0, nullptr))) ids.push_back(id);
        }
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    if (!ids.empty())
        SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), const_cast<PCIDLIST_ABSOLUTE*>(ids.data()), &items);
    for (auto id : ids) CoTaskMemFree(id);
    return items;
}

// What a drag over this spot along the dock would drop into, or else the place it would go before.
std::pair<int, int> DropAt(float along) {
    const int held = HeldPlace();
    for (auto& place : g.layout.segments) {
        const int code = place.code;
        if (code == kPlus) {
            if (along < place.x) return {kNone, held >= 0 && held == Count(g.groups) - 1 ? held : Count(g.groups)};
            return {along < place.End() ? kPlus : kNone, kNone};
        }
        if (code < 0 || !Exists(code)) continue;
        if (code == 0 && along < place.x - RoomBefore(0) - kSectionGap / 2) break;
        if (code == held) {
            if (along < place.End()) return {kNone, held};
            continue;
        }
        // The middle of a place drops into it, its sides drop beside it.
        const float side = 0.3f * (place.End() - place.x);
        if (along < place.x + side) return {kNone, held >= 0 && code == held + 1 ? held : code};
        if (along < place.End() - side) return {code, kNone};
    }
    return {kNone, kNone};
}

// A drag that rests on a folder opens it, so that the place in there can be chosen. It closes soon after the drag has
// left it or ended.
void Spring() {
    KillTimer(g.bar.hwnd, kTimerSpring);
    if (g.drop >= 0 && Exists(g.drop) && !g.groups[g.drop].single) {
        if (g.drop != g.popupGroup) OpenPopup(g.drop, true);
    } else if (g.sprung && g.popupDrop == kNone) {
        ClosePopup();
    }
}

// Accepts files and apps from other windows, and shortcuts dragged out of the popup or off the dock.
class DropTarget final : public IDropTarget {
public:
    explicit DropTarget(Surface& surface) : surface_(surface) {}

    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        bool known = id == IID_IUnknown || id == IID_IDropTarget;
        *out = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    // Lives in wWinMain for the whole run, so references are not counted.
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP DragEnter(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        items_ = DroppedItems(data);
        if (!helper_) CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
        POINT point{at.x, at.y};
        *effect = Track(point, *effect);
        if (helper_) helper_->DragEnter(surface_.hwnd, data, &point, *effect);
        return S_OK;
    }
    STDMETHODIMP DragOver(DWORD, POINTL at, DWORD* effect) override {
        POINT point{at.x, at.y};
        *effect = Track(point, *effect);
        if (helper_) helper_->DragOver(&point, *effect);
        return S_OK;
    }
    STDMETHODIMP DragLeave() override {
        if (helper_) helper_->DragLeave();
        Mark(kNone);
        items_.Reset();
        return S_OK;
    }
    STDMETHODIMP Drop(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        POINT point{at.x, at.y};
        *effect = Track(point, *effect);
        if (helper_) helper_->Drop(data, &point, *effect);
        const int target = OnPopup() ? g.popupDrop : g.drop, gap = g.dropGap;
        auto items = std::exchange(items_, nullptr);
        Mark(kNone);
        if (*effect == DROPEFFECT_NONE) return S_OK;

        fs::path directory = g.root;
        int index = gap;
        if (OnPopup()) {
            const auto& group = g.groups[g.popupGroup];
            const int before = HeldIn(group);
            directory = group.path;
            index = before >= 0 && before < target ? target + 1 : target;  // Counted with the one that moves.
        } else if (gap == kNone) {
            // Dropping one app on another makes a folder of the two.
            bool fresh = target == kPlus || g.groups[target].single;
            int group = target == kPlus ? NewGroup() : fresh ? FolderFrom(target) : target;
            if (group < 0) return S_OK;
            directory = g.groups[group].path;
            index = Count(g.groups[group].items);
            if (fresh) g.nameNext = directory;
        }
        if (!g.dragged.empty()) MoveItem(g.dragged, directory, index);
        else AddItems(items.Get(), directory, index);
        // Once the drag is over, so that the name box can take the focus.
        if (!g.nameNext.empty()) PostMessageW(g.bar.hwnd, kMsgNameFolder, 0, 0);
        return S_OK;
    }

private:
    bool OnPopup() const { return &surface_ == &g.popup; }

    void Mark(int target, int gap = kNone) {
        if (OnPopup()) {
            if (std::exchange(g.popupDrop, target) == target) return;
            if (g.popupGroup >= 0) DrawPopup();
        } else {
            if (g.drop == target && g.dropGap == gap) return;
            g.drop = target;
            g.dropGap = gap;
            if (target == kNone) g.roomGap = gap;  // Otherwise the target would dodge what is about to be dropped into it.
            DrawBar();
        }
        SetTimer(g.bar.hwnd, kTimerRoom, 10, nullptr);
        SetTimer(g.bar.hwnd, kTimerSpring, kSpringDelay, nullptr);
    }

    DWORD Track(POINT at, DWORD allowed) {
        const POINT corner = OnPopup() ? g.popupPos : POINT{g.barRect.left, g.barRect.top};
        at = {at.x - corner.x, at.y - corner.y};
        int target = kNone, gap = kNone;
        if (items_ && OnPopup() && g.popupGroup >= 0 && g.view == View::Folder) {
            float x = at.x / g.ui - kPopupPad, y = at.y / g.ui - kPopupPad - kTitleH;
            const auto& group = g.groups[g.popupGroup];
            int column = std::clamp(static_cast<int>(x / kCellW), 0, g.popupColumns - 1);
            int row = std::max(0, static_cast<int>(y / kCellH));
            target = std::min(row * g.popupColumns + column, Count(group.items) - (HeldIn(group) >= 0 ? 1 : 0));
        } else if (items_ && !OnPopup()) {
            Peek();
            ZoomTo(0);
            const auto [x, y] = FromWindow(at);
            const auto panel = Panel();
            if (y >= panel.top && y < panel.bottom) std::tie(target, gap) = DropAt(x - ContentLeft());
        }
        Mark(target, gap);
        if (target == kNone && gap == kNone) return DROPEFFECT_NONE;
        if (!g.dragged.empty()) return allowed & DROPEFFECT_MOVE;
        // Never report a move for outside files: the source would delete the original.
        return allowed & DROPEFFECT_LINK ? DROPEFFECT_LINK : allowed & DROPEFFECT_COPY;
    }

    Surface& surface_;
    ComPtr<IShellItemArray> items_;
    ComPtr<IDropTargetHelper> helper_;
};

// Task Manager and Windows' settings leave the entry in place and note separately, by an odd first byte, that it is off.
bool StartsWithWindows() {
    BYTE state[12]{};
    DWORD size = sizeof(state);
    RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue, RRF_RT_REG_BINARY, nullptr, state, &size);
    return !(state[0] & 1) &&
           RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void SetMode(Mode mode) {
    g.mode = mode;
    WriteSetting(L"Mode", static_cast<DWORD>(mode));
    Refresh();
}

void SetSide(Side side) {
    ShowWindow(g.bar.hwnd, SW_HIDE);  // Appears in its new place instead of morphing into it.
    ShowWindow(g.tip.hwnd, SW_HIDE);
    g.side = side;
    WriteSetting(L"Side", static_cast<DWORD>(side));
    g.reserved = -1;
    g.zoom = g.zoomTo = 0;
    g.revealed = g.watching;  // Show where it went, even when it hides itself.
    Refresh();
}

void SetMagnify(bool magnify) {
    g.magnify = magnify;
    WriteSetting(L"Magnify", magnify);
}

void SetBlur(bool blur) {
    g.blur = blur;
    WriteSetting(L"Blur", blur);
    DrawBar();
}

void SetClear(float clear) {
    g.clear = clear;
    WriteSetting(L"Clear", std::lround(clear * 100));
    DrawBar();
}

void SetBadges(bool badges) {
    g.badges = badges;
    WriteSetting(L"Badges", badges);
    DrawBar();
}

void SetUpdates(bool updates) {
    g.updates = updates;
    WriteSetting(L"Updates", updates);
    if (updates) return LookForUpdate();
    KillTimer(g.bar.hwnd, kTimerUpdate);
    g.latest = 0;
}

void SetShowTaskbar(bool show) {
    g.showTaskbar = show;
    WriteSetting(L"ShowTaskbar", show);
    if (show) RestoreTaskbar();
    else TakeOverTaskbar();
    g.reserved = -1;
    Refresh();
}

void WriteText(const wchar_t* key, const wchar_t* name, const std::wstring& text) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, text.c_str(), static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
}

void SetStartsWithWindows(bool start) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue);
    if (start) WriteText(kRunKey, kRunValue, QuotedProgramPath());
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
}

void SetColor(const fs::path& folder, int color) {
    if (int index = GroupIndex(folder); index >= 0) PaintGroup(g.groups[index], color);
    DrawBar();
}

// ---------------------------------------------------------------- settings

void DrawSettings();

// Notes where something can be clicked while it is drawn; true when the pointer is over it.
bool AddZone(D2D1_RECT_F r, std::function<void(float)> act, bool drags = false) {
    g.zones.push_back({r, std::move(act), drags});
    return Contains(r, g.settingsAt);
}

int ZoneAt(D2D1_POINT_2F at) {
    for (int i = Count(g.zones) - 1; i >= 0; i--)
        if (Contains(g.zones[i].area, at)) return i;
    return kNone;
}

void DrawCard(float y, int rows) {
    g.settings.Fill({kPageX, y, kPageEnd, y + rows * kSettingH}, 10, Ink(0.06f));
    for (int i = 1; i < rows; i++) {
        float line = y + i * kSettingH;
        g.settings.Line({kPageX + 14, line}, {kPageEnd - 14, line}, 1, Ink(0.08f));
    }
}

void DrawSettingName(float y, std::wstring_view name, std::wstring_view detail = {}) {
    float x = kPageX + 14, end = kPageEnd - 14;
    if (detail.empty()) return g.settings.Text(name, g.row.Get(), {x, y, end, y + kSettingH}, Ink(0.95f));
    g.settings.Text(name, g.row.Get(), {x, y + 5, end, y + 25}, Ink(0.95f));
    g.settings.Text(detail, g.hint.Get(), {x, y + 25, end, y + 43}, Ink(0.55f));
}

void DrawSwitch(float y, bool on, std::function<void()> flip) {
    const float right = kPageEnd - 14, left = right - 40, top = y + (kSettingH - 24) / 2, knob = on ? right - 12 : left + 12;
    g.settings.Fill({left, top, right, top + 24}, 12, on ? Tint(kGreen) : Ink(0.2f));
    g.settings.Fill({knob - 10, top + 2, knob + 10, top + 22}, 10, D2D1::ColorF(0xFFFFFF));
    AddZone({kPageX, y, kPageEnd, y + kSettingH}, [flip = std::move(flip)](float) { flip(); });
}

void DrawSegments(float y, std::span<const wchar_t* const> names, int chosen, std::function<void(int)> choose) {
    constexpr float width = 78;
    const float left = kPageEnd - 14 - width * Count(names), top = y + 9, bottom = y + kSettingH - 9;
    g.settings.Fill({left - 2, top - 2, kPageEnd - 12, bottom + 2}, 9, Ink(0.09f));
    for (int i = 0; i < Count(names); i++) {
        D2D1_RECT_F r{left + i * width, top, left + (i + 1) * width, bottom};
        bool over = AddZone(r, [choose, i](float) { choose(i); });
        if (i == chosen) g.settings.Fill(r, 7, Tint(kAccent));
        else if (over) g.settings.Fill(r, 7, Ink(0.08f));
        g.settings.Text(names[i], g.body.Get(), r, i == chosen ? D2D1::ColorF(0xFFFFFF) : Ink(0.85f));
    }
}

// Runs from low to high in steps of 5%.
void DrawSlider(float y, float value, float low, float high, std::function<void(float)> change) {
    constexpr float right = kPageEnd - 70, left = right - 200;
    auto& s = g.settings;
    const float middle = y + kSettingH / 2, knob = left + (right - left) * (value - low) / (high - low);
    s.Fill({left, middle - 2, right, middle + 2}, 2, Ink(0.18f));
    s.Fill({left, middle - 2, knob, middle + 2}, 2, Tint(kAccent));
    s.Fill({knob - 9, middle - 9, knob + 9, middle + 9}, 9, D2D1::ColorF(0xFFFFFF));
    s.Text(std::format(L"{:.0f}%", value * 100), g.body.Get(), {right + 10, y, kPageEnd - 8, y + kSettingH}, Ink(0.8f));
    AddZone({left - 10, y, right + 10, y + kSettingH}, [low, high, change = std::move(change)](float x) {
        change(std::clamp(std::round((low + (high - low) * (x - left) / (right - left)) * 20) / 20, low, high));
    }, true);
}

void DrawButton(D2D1_RECT_F r, const wchar_t* text, bool danger, std::function<void()> press) {
    bool over = AddZone(r, [press = std::move(press)](float) { press(); });
    g.settings.Fill(r, 7, Ink(over ? 0.2f : 0.12f));
    g.settings.Text(text, g.body.Get(), r, danger ? Tint(kAlert) : Ink(0.92f));
}

void PickColor(const fs::path& folder, int color) {
    static COLORREF custom[16]{};
    auto swap = [](DWORD c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); };  // RGB and BGR.
    CHOOSECOLORW choice{sizeof(choice), g.settings.hwnd};
    choice.rgbResult = swap(color);
    choice.lpCustColors = custom;
    choice.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&choice)) SetColor(folder, static_cast<int>(swap(choice.rgbResult)));
}

void DrawFolderPage(float y) {
    auto& s = g.settings;
    std::vector<const Group*> folders;
    for (auto& group : g.groups)
        if (!group.single) folders.push_back(&group);
    s.Text(L"폴더마다 색을 달리해 두면 바로 구분됩니다. 흐린 색은 다른 폴더가 쓰는 색입니다.", g.hint.Get(),
           {kPageX, y, kPageEnd, y + 18}, Ink(0.6f));
    DrawButton({kPageEnd - 150, y - 38, kPageEnd, y - 10}, L"겹치지 않게 배정", false, [] {
        for (auto& group : g.groups) group.color = kNone;
        PaintNewGroups();
        DrawBar();
    });
    y += 28;
    if (folders.empty()) return s.Text(L"아직 폴더가 없습니다.", g.row.Get(), {kPageX, y, kPageEnd, y + kSettingH}, Ink(0.6f));
    g.folderScroll = std::clamp(g.folderScroll, 0, std::max(0, Count(folders) - kFolderRows));
    const int rows = std::min(Count(folders), kFolderRows);
    DrawCard(y, rows);
    for (int row = 0; row < rows; row++, y += kSettingH) {
        const auto& folder = *folders[g.folderScroll + row];
        const float middle = y + kSettingH / 2;
        s.Fill({kPageX + 12, middle - 14, kPageX + 40, middle + 14}, 7, D2D1::ColorF(folder.color));
        s.Text(L"\uE8D5", g.glyph.Get(), {kPageX + 12, middle - 14, kPageX + 40, middle + 14}, D2D1::ColorF(0xFFFFFF));
        s.Text(folder.name, g.row.Get(), {kPageX + 50, y, kPageX + 186, y + kSettingH}, Ink(0.95f));
        auto swatch = [&](int place, int color, bool chosen, std::function<void(float)> act) {
            const float x = kPageEnd - 22 - (Count(kPalette) - place) * 24;
            const bool over = AddZone({x - 12, y, x + 12, y + kSettingH}, std::move(act));
            const bool taken = !chosen && std::ranges::count(folders, color, &Group::color);
            const float radius = over ? 9.5f : 8.0f;
            s.Fill({x - radius, middle - radius, x + radius, middle + radius}, radius, D2D1::ColorF(color, taken ? 0.25f : 1.0f));
            if (!chosen) return;
            s.brush->SetColor(Ink(0.9f));
            s.rt->DrawEllipse({{x, middle}, 11, 11}, s.brush.Get(), 1.5f);
        };
        for (int i = 0; i < Count(kPalette); i++)
            swatch(i, kPalette[i], folder.color == kPalette[i], [path = folder.path, i](float) { SetColor(path, kPalette[i]); });
        const bool own = !std::ranges::count(kPalette, folder.color);
        auto pick = [path = folder.path, color = folder.color](float) { PickColor(path, color); };
        const float x = kPageEnd - 22;
        if (own) swatch(Count(kPalette), folder.color, true, pick);
        else s.Plus(x, middle, 5, Ink(AddZone({x - 12, y, x + 12, y + kSettingH}, pick) ? 1.0f : 0.6f));
    }
}

void DrawLookPage(float y) {
    DrawCard(y, g.blur ? 6 : 5);
    DrawSettingName(y, L"크기");
    DrawSlider(y, g.size, kMinSize, kMaxSize, [](float size) {
        g.size = size;
        Refresh();
    });
    y += kSettingH;
    DrawSettingName(y, L"마우스를 올리면 아이콘 확대");
    DrawSwitch(y, g.magnify, [] { SetMagnify(!g.magnify); });
    y += kSettingH;
    DrawSettingName(y, L"배경 흐리게");
    DrawSwitch(y, g.blur, [] { SetBlur(!g.blur); });
    y += kSettingH;
    if (g.blur) {
        DrawSettingName(y, L"투명도");
        DrawSlider(y, g.clear, 0, 1, SetClear);
        y += kSettingH;
    }
    const bool blocked = g.badges && !g.sample.alertsAllowed;
    DrawSettingName(y, L"알림 개수 표시", blocked ? L"Windows가 알림 액세스를 막고 있습니다." : L"");
    if (blocked)
        DrawButton({kPageEnd - 190, y + 8, kPageEnd - 70, y + 38}, L"허용하러 가기", false,
                   [] { Open(L"ms-settings:privacy-notifications"); });
    DrawSwitch(y, g.badges, [] { SetBadges(!g.badges); });
    y += kSettingH;
    DrawSettingName(y, L"CPU · RAM · GPU 표시");
    constexpr const wchar_t* looks[]{L"링", L"막대"};
    DrawSegments(y, looks, g.level, [](int level) {
        g.level = level;
        SaveDockSize();
        Refresh();
    });
    y += kSettingH + 16;
    DrawButton({kPageEnd - 130, y, kPageEnd, y + 30}, L"기본값으로", false, [] {
        g.size = 1;
        g.level = 0;
        SetMagnify(true);
        SetBlur(true);
        SetClear(kClear);
        SetBadges(true);
        SaveDockSize();
        Refresh();
    });
}

void DrawBehaviorPage(float y) {
    DrawCard(y, 2);
    DrawSettingName(y, L"화면에서의 위치");
    constexpr const wchar_t* sides[]{L"왼쪽", L"아래", L"오른쪽"};
    constexpr Side order[]{Side::Left, Side::Bottom, Side::Right};
    DrawSegments(y, sides, static_cast<int>(std::ranges::find(order, g.side) - order), [order](int i) { SetSide(order[i]); });
    DrawSettingName(y + kSettingH, L"작게 접기");
    DrawSwitch(y + kSettingH, g.collapsed, [] { SetCollapsed(!g.collapsed); });
    y += 2 * kSettingH + 16;
    constexpr const wchar_t* modes[][2]{{L"항상 표시", L"다른 창이 Dock을 피해 자리 잡습니다."},
                                        {L"항상 위에 띄우기", L"다른 창 위에 겹쳐 보입니다."},
                                        {L"자동 숨기기", L"화면 끝에 마우스를 대면 나타납니다."}};
    DrawCard(y, 3);
    for (int i = 0; i < 3; i++, y += kSettingH) {
        DrawSettingName(y, modes[i][0], modes[i][1]);
        if (static_cast<int>(g.mode) == i)
            g.settings.Text(L"\uE73E", g.glyph.Get(), {kPageEnd - 44, y, kPageEnd - 14, y + kSettingH}, Tint(kAccent));
        AddZone({kPageX, y, kPageEnd, y + kSettingH}, [i](float) { SetMode(static_cast<Mode>(i)); });
    }
}

void DrawGeneralPage(float y) {
    const bool starts = StartsWithWindows();
    DrawCard(y, 3);
    DrawSettingName(y, L"Windows 시작 시 실행");
    DrawSwitch(y, starts, [starts] { SetStartsWithWindows(!starts); });
    y += kSettingH;
    DrawSettingName(y, L"Windows 작업 표시줄도 보이기");
    DrawSwitch(y, g.showTaskbar, [] { SetShowTaskbar(!g.showTaskbar); });
    y += kSettingH;
    DrawSettingName(y, L"새 버전 자동 확인", L"하루에 한 번 GitHub에서 버전 번호만 읽습니다.");
    DrawSwitch(y, g.updates, [] { SetUpdates(!g.updates); });
    y += kSettingH + 16;
    DrawCard(y, 3);
    DrawSettingName(y, L"폴더가 저장된 곳", L"바로가기를 직접 정리할 수 있습니다.");
    DrawButton({kPageEnd - 104, y + 8, kPageEnd - 14, y + 38}, L"열기", false, [] { Open(g.root.wstring()); });
    y += kSettingH;
    DrawSettingName(y, L"TaskDeck " VERSION_TEXT, Outdated() ? std::format(L"{} 버전이 나왔습니다.", LatestName())
                                                             : L"브라우저에서 최신 버전을 보여 줍니다.");
    DrawButton({kPageEnd - 134, y + 8, kPageEnd - 14, y + 38}, Outdated() ? L"새 버전 받기" : L"새 버전 확인", false,
               OpenLatestRelease);
    y += kSettingH;
    DrawSettingName(y, L"TaskDeck 종료", L"원래 작업 표시줄로 돌아갑니다.");
    DrawButton({kPageEnd - 104, y + 8, kPageEnd - 14, y + 38}, L"종료", true,
               [] { PostMessageW(g.bar.hwnd, WM_CLOSE, 0, 0); });
}

// The settings stay where they are while the dock may go to another screen.
float SettingsScaling() { return ScalingOf(MonitorFromWindow(g.settings.hwnd, MONITOR_DEFAULTTONEAREST)); }

void DrawSettings() {
    auto& s = g.settings;
    g.zones.clear();
    RECT place;
    GetWindowRect(s.hwnd, &place);
    const float scaling = SettingsScaling();
    s.Begin({std::lround(kSettingsW * scaling), std::lround(kSettingsH * scaling)}, scaling);
    s.rt->Clear(D2D1::ColorF(0, 0.0f));
    const D2D1_RECT_F panel{0.5f, 0.5f, kSettingsW - 0.5f, kSettingsH - 0.5f};
    s.Fill(panel, 14, D2D1::ColorF(g.light ? 0xFFFFFF : 0x1F1F22));
    s.rt->PushAxisAlignedClip(D2D1::RectF(0, 0, kSidebarW, kSettingsH), D2D1_ANTIALIAS_MODE_ALIASED);
    s.Fill(panel, 14, D2D1::ColorF(g.light ? 0xEFEFF2 : 0x2A2A2E));
    s.rt->PopAxisAlignedClip();
    s.brush->SetColor(Ink(0.2f));
    s.rt->DrawRoundedRectangle({panel, 14, 14}, s.brush.Get(), 1);

    const bool close = AddZone({12, 12, 36, 36}, [](float) { PostMessageW(g.settings.hwnd, WM_CLOSE, 0, 0); });
    s.Fill({17, 17, 31, 31}, 7, D2D1::ColorF(0xFF5F57));
    if (close) {
        s.Line({21, 21}, {27, 27}, 1.5f, D2D1::ColorF(0x4D0000));
        s.Line({27, 21}, {21, 27}, 1.5f, D2D1::ColorF(0x4D0000));
    }

    struct Tab {
        const wchar_t *name, *glyph;
        int color;
        void (*draw)(float);
    };
    static constexpr Tab tabs[]{{L"폴더", L"\uE8D5", 0x0A84FF, DrawFolderPage},
                                {L"모양", L"\uE790", 0xAF52DE, DrawLookPage},
                                {L"위치와 동작", L"\uE7C2", 0xFF9500, DrawBehaviorPage},
                                {L"일반", L"\uE713", 0x8E8E93, DrawGeneralPage}};
    for (int i = 0; i < Count(std::span(tabs)); i++) {
        const D2D1_RECT_F r{12, 56 + i * 40.0f, kSidebarW - 12, 92 + i * 40.0f};
        const bool over = AddZone(r, [i](float) { g.page = static_cast<Page>(i); }), chosen = static_cast<int>(g.page) == i;
        if (chosen || over) s.Fill(r, 8, chosen ? Tint(kAccent) : Ink(0.07f));
        const D2D1_RECT_F icon{r.left + 8, r.top + 6, r.left + 32, r.top + 30};
        s.Fill(icon, 6, D2D1::ColorF(tabs[i].color));
        s.Text(tabs[i].glyph, g.glyph.Get(), icon, D2D1::ColorF(0xFFFFFF));
        s.Text(tabs[i].name, g.row.Get(), {r.left + 42, r.top, r.right, r.bottom}, chosen ? D2D1::ColorF(0xFFFFFF) : Ink(0.92f));
    }
    const auto& tab = tabs[static_cast<int>(g.page)];
    s.Text(tab.name, g.heading.Get(), {kPageX, 18, kPageEnd, 46}, Ink(0.95f));
    tab.draw(g.page == Page::Folders ? 60.0f : 64.0f);
    s.End({place.left, place.top});
}

void OpenSettings(Page page) {
    ClosePopup();
    g.page = page;
    if (!IsWindowVisible(g.settings.hwnd)) {
        const RECT& area = g.monitor;
        SetWindowPos(g.settings.hwnd, nullptr, (area.left + area.right - std::lround(kSettingsW * g.ui)) / 2,
                     (area.top + area.bottom - std::lround(kSettingsH * g.ui)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
    DrawSettings();
    ShowWindow(g.settings.hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g.settings.hwnd);
    Refresh();
}

LRESULT CALLBACK SettingsProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto point = [scaling = SettingsScaling()](POINT at) { return D2D1::Point2F(at.x / scaling, at.y / scaling); };
    const POINT at{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    // Dragging the size only stretches the icons; they are loaded again once it is let go.
    auto slide = [&](float x) {
        g.resizing = true;
        g.sliding(x);
        DrawSettings();
    };
    switch (message) {
    case WM_NCHITTEST: {
        POINT client = at;
        ScreenToClient(hwnd, &client);
        auto place = point(client);
        return place.y < 52 && ZoneAt(place) == kNone ? HTCAPTION : HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        g.settingsAt = point(at);
        if (g.sliding) slide(g.settingsAt.x);
        else DrawSettings();
        return 0;
    }
    case WM_MOUSELEAVE:
        g.settingsAt = {-1, -1};
        DrawSettings();
        return 0;
    case WM_LBUTTONDOWN:
        g.zonePress = ZoneAt(point(at));
        SetCapture(hwnd);
        if (g.zonePress != kNone && g.zones[g.zonePress].drags) {
            g.sliding = g.zones[g.zonePress].act;
            slide(point(at).x);
        }
        return 0;
    case WM_LBUTTONUP: {
        const int press = g.zonePress;
        ReleaseCapture();
        if (press == kNone || press != ZoneAt(point(at)) || g.zones[press].drags) return 0;
        auto act = g.zones[press].act;  // Drawing again replaces the zones.
        act(point(at).x);
        DrawSettings();
        return 0;
    }
    case WM_CAPTURECHANGED:
        g.zonePress = kNone;
        g.sliding = nullptr;
        if (std::exchange(g.resizing, false)) {
            SaveDockSize();
            Refresh();
        }
        return 0;
    case WM_MOUSEWHEEL:
        g.folderScroll -= GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
        DrawSettings();
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        if (wparam == VK_UP || wparam == VK_DOWN) {
            g.page = static_cast<Page>(std::clamp(static_cast<int>(g.page) + (wparam == VK_UP ? -1 : 1), 0, 3));
            DrawSettings();
        }
        return 0;
    case WM_DPICHANGED: {
        const auto& wanted = *reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd, nullptr, wanted.left, wanted.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (IsWindowVisible(hwnd)) DrawSettings();
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        Refresh();
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

// ---------------------------------------------------------------- dock menus

void SavePins() {
    std::vector<std::wstring> names;
    for (auto& app : g.openApps)
        if (app.pinned) names.push_back(fs::path(app.key).filename());
    if (names != FileNames(g.pins)) WriteOrder(g.root / kPinned, names);
}

void TogglePin(const OpenApp& app) {
    if (app.pinned) return Recycle(app.key);
    const fs::path directory = g.root / kPinned;
    CreateDirectoryW(directory.c_str(), nullptr);
    SetFileAttributesW(directory.c_str(), FILE_ATTRIBUTE_HIDDEN);
    if (!app.source || AddShortcut(app.source.Get(), directory).empty()) return;
    Reload();
    SavePins();
}

void OpenAppMenu(int index) {
    enum { kPin = kOwnCommands, kFolders = 100, kWindows = 10000 };
    const OpenApp app = g.openApps[index];  // A copy, as the app may end meanwhile.
    Menu menu, folders;
    for (int i = 0; i < Count(g.groups); i++)
        if (!g.groups[i].single) folders.Dot(kFolders + i, g.groups[i].color, g.groups[i].name);
    menu.Header(app.name);
    if (app.windows.size() > 1) {
        for (int i = 0; i < Count(app.windows); i++)
            menu.Choice(kWindows + i, TextOf(app.windows[i]), app.windows[i] == g.front);
        menu.Line();
    }
    menu.Item(kAnother, L"\uE8A7", app.windows.empty() ? L"열기" : L"하나 더 실행");
    menu.Line();
    menu.Item(kPin, app.pinned ? L"\uE77A" : L"\uE718", app.pinned ? L"고정 해제" : L"Dock에 고정");
    if (!app.kept) menu.Sub(L"\uE8B7", L"폴더에 넣기", folders);
    AddClose(menu, app.windows);
    const int end = Count(g.groups), choice = menu.Track(g.bar), folder = choice - kFolders;
    ComPtr<IShellItemArray> items;
    if (choice >= kWindows) ShowAppWindow(app.windows[choice - kWindows]);
    else if (choice == kCloseApp) CloseWindows(app.windows);
    else if (choice == kAnother) Open(app.launch);
    else if (choice == kPin) TogglePin(app);
    else if (folder >= 0 && end == Count(g.groups) && app.source &&
             SUCCEEDED(SHCreateShellItemArrayFromShellItem(app.source.Get(), IID_PPV_ARGS(&items))))
        AddItems(items.Get(), g.groups[folder].path, Count(g.groups[folder].items));
}

void AppMenu(int index) {
    enum { kFolder = kOwnCommands, kRemove };
    fs::path path = g.groups[index].path;
    auto windows = WindowsAt(index);
    Menu menu = AppCommands(g.groups[index].name, windows);
    menu.Item(kFolder, L"\uE8F4", L"폴더로 묶기");
    menu.Danger(kRemove, L"\uE77A", L"Dock에서 제거");
    AddClose(menu, windows);
    int choice = menu.Track(g.bar);
    if (RunAppCommand(choice, path, windows)) return;
    if (choice == kRemove) Recycle(path);
    // The dock may have been reloaded while the menu was open.
    else if (int place = GroupIndex(path); choice == kFolder && place >= 0) NameFolder(FolderFrom(place));
}

void FolderMenu(int index) {
    enum { kRename = 1, kAdd, kExplore, kDelete, kSettings, kColors = 100 };
    const fs::path path = g.groups[index].path;
    const int color = g.groups[index].color;
    Menu menu, colors;
    for (int i = 0; i < Count(kPalette); i++) colors.Swatch(kColors + i, kPalette[i], color == kPalette[i], i && i % 3 == 0);
    menu.Header(g.groups[index].name, color);
    menu.Item(kRename, L"\uE8AC", L"이름 바꾸기");
    menu.Sub(L"\uE790", L"폴더 색", colors);
    menu.Item(kAdd, L"\uE710", L"앱 추가");
    menu.Item(kExplore, L"\uE838", L"탐색기에서 열기");
    menu.Line();
    menu.Danger(kDelete, L"\uE74D", L"폴더 삭제");
    menu.Line();
    menu.Item(kSettings, L"\uE713", L"폴더 설정");
    const int choice = menu.Track(g.bar);
    if (choice >= kColors) return SetColor(path, kPalette[choice - kColors]);
    switch (choice) {
    case kRename: NameFolder(GroupIndex(path)); break;
    case kAdd:
        if (int place = GroupIndex(path); place >= 0) {
            OpenPopup(place);
            ShowPicker();
        }
        break;
    case kExplore: Open(path.wstring()); break;
    case kDelete: DeleteGroup(path); break;
    case kSettings: OpenSettings(Page::Folders); break;
    }
}

void DockMenu() {
    enum { kUpdate = 1, kNew, kFold, kTaskManager, kSettings, kExit, kSides = 100, kModes = 200 };
    Menu menu, sides, modes;
    sides.Choice(kSides + 1, L"왼쪽", g.side == Side::Left);
    sides.Choice(kSides + 0, L"아래", g.side == Side::Bottom);
    sides.Choice(kSides + 2, L"오른쪽", g.side == Side::Right);
    modes.Choice(kModes + 0, L"항상 표시", g.mode == Mode::Pinned);
    modes.Choice(kModes + 1, L"항상 위에 띄우기", g.mode == Mode::Floating);
    modes.Choice(kModes + 2, L"자동 숨기기", g.mode == Mode::Hidden);
    if (Outdated()) {
        menu.Item(kUpdate, L"\uE896", std::format(L"새 버전 {} 받기", LatestName()));
        menu.Line();
    }
    menu.Item(kNew, L"\uE8F4", L"새 폴더");
    menu.Line();
    menu.Sub(L"\uE7C2", L"위치", sides);
    menu.Sub(L"\uE7B3", L"표시 방식", modes);
    menu.Item(kFold, g.collapsed ? L"\uE740" : L"\uE73F", g.collapsed ? L"펼치기" : L"작게 접기");
    menu.Line();
    menu.Item(kTaskManager, L"\uE9D9", L"작업 관리자");
    menu.Item(kSettings, L"\uE713", L"설정");
    menu.Line();
    menu.Item(kExit, L"\uE7E8", L"TaskDeck 종료");
    const int choice = menu.Track(g.bar);
    if (choice >= kModes) return SetMode(static_cast<Mode>(choice - kModes));
    if (choice >= kSides) return SetSide(static_cast<Side>(choice - kSides));
    switch (choice) {
    case kUpdate: OpenLatestRelease(); break;
    case kNew: NameFolder(NewGroup()); break;
    case kFold: SetCollapsed(!g.collapsed); break;
    case kTaskManager: Open(L"taskmgr.exe"); break;
    case kSettings: OpenSettings(Page::Look); break;
    case kExit: DestroyWindow(g.bar.hwnd); break;
    }
}

void Click(int hit) {
    if (hit == kGrip || (g.collapsed && !g.peek)) {
        SetCollapsed(!g.collapsed);
        return;
    }
    if (hit <= kOpen) {
        const auto& app = g.openApps[kOpen - hit];
        return app.windows.empty() ? Open(app.launch) : Activate(app.windows);
    }
    if (hit >= 0) {
        if (!g.groups[hit].single) {
            if (!g.pressedOpen) OpenPopup(hit);
        } else if (auto windows = WindowsAt(hit); !windows.empty()) {
            Activate(windows);
        } else {
            Open(g.groups[hit].path.wstring());
        }
        return;
    }
    switch (hit) {
    case kPlus: NameFolder(NewGroup()); break;
    case kStats: Open(L"taskmgr.exe"); break;
    case kStart: Press({VK_LWIN}); break;
    case kSearch: Press({VK_LWIN, 'S'}); break;
    case kIme: Press({VK_HANGUL}); break;
    case kQuick: Press({VK_LWIN, 'A'}); break;
    case kClock: Press({VK_LWIN, 'N'}); break;
    case kTray:
        // Win+B selects the hidden taskbar's "show hidden icons" button; Enter then opens it.
        Press({VK_LWIN, 'B'});
        SetTimer(g.bar.hwnd, kTimerTray, 250, nullptr);
        break;
    }
}

// Whether the pointer has left the open apps, among which one being moved stays.
bool OffTray(POINT at) {
    const auto [along, depth] = FromWindow(at);
    const float x = along - ContentLeft();
    const bool below = !PtInRect(&g.monitor, {g.barRect.left + at.x, g.barRect.top + at.y});
    return depth < 0 || below || x < g.trayStart - kSlot / 2 || x > g.trayEnd + kSlot / 2;
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    // Mouse messages count from the window's corner, which is not the dock's where the end of the screen cuts it off.
    POINT cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    ClientToScreen(hwnd, &cursor);
    const POINT at{cursor.x - g.barRect.left, cursor.y - g.barRect.top};
    if (message == kMsgDragImage) return GiveDragImage(*reinterpret_cast<SHDRAGIMAGE*>(lparam));
    switch (message) {
    case WM_WINDOWPOSCHANGED:
        g.bar.behind.Follow(g.blur);
        break;
    case WM_ENDSESSION:
        // Without the dock at the next start, the taskbar has to be as it was.
        if (wparam && !StartsWithWindows()) RestoreTaskbar();
        return 0;
    case kMsgSample: {
        {
            std::scoped_lock hold(g.lock);
            g.sample = g.pending;
        }
        NoteFront();
        Refresh();
        if (IsWindowVisible(g.settings.hwnd)) DrawSettings();  // The dock may have been changed directly.
        return 0;
    }
    case kMsgAppBar:
        if (wparam == ABN_FULLSCREENAPP) g.reported = lparam != 0;
        else if (wparam == ABN_POSCHANGED) g.reserved = -1;
        else return 0;
        Refresh();
        return 0;
    case kMsgNameFolder:
        NameFolder(GroupIndex(std::exchange(g.nameNext, {})));
        return 0;
    case kMsgSettings:
        OpenSettings(g.page);
        return 0;
    case kMsgLatest:
        if (!g.updates) return 0;
        if (wparam) g.latest = wparam;
        SetTimer(hwnd, kTimerUpdate, wparam ? 24 * kHour : kHour, nullptr);
        return 0;
    case kMsgTick:
        RunTimers();
        g.ticking = false;
        return 0;
    case WM_MEASUREITEM:
        MeasureMenuItem(*reinterpret_cast<MEASUREITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_DRAWITEM:
        DrawMenuItem(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case kMsgRefresh:
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        Refresh();
        return 0;
    case WM_TIMER:
        switch (wparam) {
        case kTimerAnimate: Animate(); break;
        case kTimerZoom: StepZoom(); break;
        case kTimerSlide: StepSlide(); break;
        case kTimerEdge: WatchEdge(); break;
        case kTimerShrink: ShrinkWhenLeft(); break;
        case kTimerSpring: Spring(); break;
        case kTimerRoom: StepRoom(); break;
        case kTimerUpdate: LookForUpdate(); break;
        case kTimerPreview: WatchPreview(); break;
        case kTimerIme: UpdateIme(); break;
        case kTimerTray:
            KillTimer(hwnd, kTimerTray);
            if (GetForegroundWindow() == g.tray) Press({VK_RETURN});
            break;
        case kTimerReload:
            // Keeps firing until a name being typed or a drag is finished.
            if (g.commit || !g.dragged.empty() || GetCapture() == hwnd) break;
            KillTimer(hwnd, kTimerReload);
            Reload();
            break;
        }
        return 0;
    case WM_SETCURSOR: {
        bool thickness = g.hover == kTop, length = g.hover == kGrip || g.hover == kEdge;
        if (LOWORD(lparam) != HTCLIENT || (!thickness && !length)) break;
        SetCursor(LoadCursorW(nullptr, thickness != Vertical() ? IDC_SIZENS : IDC_SIZEWE));
        return TRUE;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
        if (!g.tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            g.tracking = TrackMouseEvent(&track);
        }
        if (g.press != kNone && Dragging(g.pressAt, cursor)) {
            ZoomTo(0);
            const int press = g.press;
            auto place = std::ranges::find(g.layout.segments, press, &Segment::code);
            auto hold = [&](const ComPtr<ID2D1Bitmap>& rest, const ComPtr<ID2D1Bitmap>& zoomed) {
                Hold(g.bar, place->zoom > 1.02f ? zoomed : rest, IconArea(*place), g.scale, at);
            };
            if ((press >= 0 || press <= kOpen) && (!Exists(press) || place == g.layout.segments.end())) {
                ReleaseCapture();  // It has gone while it was held.
                return 0;
            } else if (press <= kOpen && g.reordering && OffTray(at)) {
                const auto& app = g.openApps[kOpen - press];
                auto source = app.source;
                hold(app.icon, app.zoomed);
                ReleaseCapture();
                Drag(hwnd, source.Get(), DROPEFFECT_LINK | DROPEFFECT_COPY);
                return 0;
            } else if (press >= 0 && g.groups[press].single) {
                hold(g.groups[press].items[0].rest, g.groups[press].items[0].zoomed);
                ReleaseCapture();
                DragShortcut(hwnd, g.groups[press].path);
                return 0;
            } else if ((press >= 0 || press <= kOpen) && !g.reordering) {
                g.grip = (FromWindow(at).x - ContentLeft() - place->x) / place->zoom;
                g.reordering = true;
            } else if (press == kGrip || press == kEdge || press == kTop) {
                g.resizing = true;
            }
        }
        if (g.resizing) {
            ResizeTo(cursor);
            return 0;
        }
        if (g.reordering) {
            const bool open = g.press <= kOpen;
            auto first = std::ranges::find(g.layout.segments, open ? kOpen : 0, &Segment::code);
            g.pointer = FromWindow(at).x - ContentLeft();
            const float middle = g.pointer - g.grip + kSlot / 2;
            const int to = std::clamp(static_cast<int>((middle - first->start) / kSlot), 0, Neighbors(g.press) - 1);
            const int before = to > IndexOf(g.press) ? to + 1 : to, gap = open ? kOpen - before : before;
            if (std::exchange(g.dropGap, gap) != gap) {
                g.roomGap = gap;
                SetTimer(hwnd, kTimerRoom, 10, nullptr);
            }
            DrawBar();
            RunTimers();
            return 0;
        }
        {
            int hit = BarHit(at);
            bool changed = std::exchange(g.hover, hit) != hit;
            if (changed) PreviewAt(hit);
            g.pointer = FromWindow(at).x - ContentLeft();
            ZoomTo(g.magnify && !g.collapsed && g.popupGroup < 0 && hit != kNone ? 1.0f : 0.0f);
            if (changed || g.zoom > 0) DrawBar();
        }
        return 0;
    case WM_MOUSELEAVE:
        g.tracking = false;
        g.hover = kNone;
        ZoomTo(0);
        DrawBar();
        return 0;
    case WM_LBUTTONDOWN:
        g.press = BarHit(at);
        g.pressAt = cursor;
        g.pressedOpen = g.press >= 0 && g.press == g.popupGroup;
        ClosePopup();
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP: {
        int press = g.press, hit = BarHit(at), gap = g.dropGap;
        bool moved = g.reordering, resized = g.resizing;
        ReleaseCapture();
        if (moved) {
            auto move = [from = IndexOf(press), to = IndexOf(gap)](auto& places, float& end) {
                const auto rooms = RoomsOf(places);
                const auto begin = places.begin();
                if (to > from) std::rotate(begin + from, begin + from + 1, begin + to);
                else std::rotate(begin + to, begin + from, begin + from + 1);
                CarryRooms(rooms, places, end, rooms[from].first);
            };
            if (press <= kOpen) {
                move(g.openApps, g.endRoom);
                SavePins();
            } else {
                move(g.groups, g.plusRoom);
                WriteOrder(g.root, FileNames(g.groups));
            }
            PlaceBar();
        } else if (resized) {
            SaveDockSize();
            Refresh();
        } else if (hit == press && hit != kNone) {
            Click(hit);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        g.press = kNone;
        g.resizing = false;
        if (std::exchange(g.reordering, false)) {
            g.dropGap = g.roomGap = kNone;
            SetTimer(hwnd, kTimerRoom, 10, nullptr);
        }
        return 0;
    case WM_RBUTTONUP:
        ClosePreview();
        if (int hit = BarHit(at); hit <= kOpen) OpenAppMenu(kOpen - hit);
        else if (hit < 0) DockMenu();
        else if (g.groups[hit].single) AppMenu(hit);
        else FolderMenu(hit);
        return 0;
    case WM_DESTROY: {
        APPBARDATA data{sizeof(data)};
        data.hWnd = hwnd;
        SHAppBarMessage(ABM_REMOVE, &data);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    PostMessageW(g.bar.hwnd, kMsgRefresh, 0, 0);
}

ComPtr<IDWriteTextFormat> MakeFormat(float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT alignment,
                                     DWRITE_PARAGRAPH_ALIGNMENT vertical = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                     const wchar_t* family = L"Segoe UI Variable Text") {
    ComPtr<IDWriteTextFormat> format;
    g_dwrite->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                               DWRITE_FONT_STRETCH_NORMAL, size, L"ko-KR", &format);
    format->SetTextAlignment(alignment);
    format->SetParagraphAlignment(vertical);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    g_dwrite->CreateEllipsisTrimmingSign(format.Get(), &ellipsis);
    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    format->SetTrimming(&trimming, ellipsis.Get());
    return format;
}

HWND MakeWindow(const wchar_t* name, WNDPROC procedure, DWORD style) {
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = procedure;
    type.hInstance = g.instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = name;
    RegisterClassExW(&type);
    return CreateWindowExW(style, name, L"TaskDeck", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, nullptr, nullptr, g.instance, nullptr);
}

// Leaves out the blur, and nothing else, where Windows cannot do it.
void InitBlur() {
    try {
        namespace system = ABI::Windows::System;
        winrt::check_hresult(CreateDispatcherQueueController(
            {sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE},
            reinterpret_cast<system::IDispatcherQueueController**>(winrt::put_abi(g.queue))));
        composition::Compositor compositor;
        auto brush = MakeBlurBrush(compositor);
        for (Surface* surface : {&g.bar, &g.popup, &g.preview.surface}) {
            HWND hwnd = MakeWindow(kBlurClass, DefWindowProcW,
                                   WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                       WS_EX_NOREDIRECTIONBITMAP);
            surface->behind.Init(hwnd, surface->hwnd, compositor, brush);
        }
    } catch (const winrt::hresult_error&) {
    }
}

// ---------------------------------------------------------------- installation

fs::path Home() { return KnownFolder(FOLDERID_LocalAppData) / TASKDECK; }
fs::path StartMenuEntry() { return KnownFolder(FOLDERID_Programs) / TASKDECK L".lnk"; }

int Tell(const std::wstring& text, UINT kind) {
    return MessageBoxW(nullptr, text.c_str(), L"TaskDeck", kind | MB_SETFOREGROUND);
}

// Asks a running dock to end. Its guard, which puts the taskbar back, ends a moment later.
bool StopRunning() {
    auto running = [](const wchar_t* name) {
        HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, name);
        if (mutex) CloseHandle(mutex);
        return mutex != nullptr;
    };
    if (HWND dock = FindWindowW(kBarClass, nullptr)) PostMessageW(dock, WM_CLOSE, 0, 0);
    for (int tries = 0; tries < 100; tries++, Sleep(100))
        if (!running(kMutex) && !running(kGuardMutex)) return true;
    Tell(L"실행 중인 TaskDeck을 끝내지 못했습니다. 직접 종료한 다음 다시 시도해 주세요.", MB_ICONWARNING);
    return false;
}

// Lists an installed copy among the installed apps and in the Start menu, after each new version once.
// One that runs from anywhere else is not listed.
void RegisterInstalled() {
    const fs::path home = Home(), program = home / kProgram;
    std::error_code error;
    if (!fs::equivalent(ProgramPath(), program, error)) return;
    wchar_t known[32]{};
    DWORD size = sizeof(known);
    const bool first = RegGetValueW(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, known,
                                    &size) != ERROR_SUCCESS;
    if (known == std::wstring_view(L"" VERSION_TEXT)) return;
    if (first) SetStartsWithWindows(true);  // Later on it is up to the settings.
    if (auto source = ShellItem(program)) SaveShortcut(source.Get(), StartMenuEntry());
    WriteText(kUninstallKey, L"DisplayName", TASKDECK);
    WriteText(kUninstallKey, L"DisplayVersion", L"" VERSION_TEXT);
    WriteText(kUninstallKey, L"DisplayIcon", program);
    WriteText(kUninstallKey, L"Publisher", L"Seokju");
    WriteText(kUninstallKey, L"InstallLocation", home);
    WriteText(kUninstallKey, L"UninstallString", QuotedProgramPath() + L" --uninstall");
    WriteSetting(L"NoModify", 1, kUninstallKey);
    WriteSetting(L"NoRepair", 1, kUninstallKey);
    WriteSetting(L"EstimatedSize", static_cast<DWORD>(fs::file_size(program, error) / 1024), kUninstallKey);
}

int Uninstall() {
    const fs::path home = Home(), program = home / kProgram;
    if (Tell(std::format(L"TaskDeck을 제거할까요?\n\nWindows 작업 표시줄로 돌아갑니다. 만든 폴더는 이곳에 남겨 둡니다.\n{}",
                         (home / L"folders").wstring()), MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 1;
    if (!StopRunning()) return 1;
    RestoreTaskbar();
    SetStartsWithWindows(false);
    DeleteFileW(StartMenuEntry().c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kSettingsKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    // A program cannot delete itself while it runs, but it can move itself among the temporary files.
    std::error_code error;
    fs::path away = fs::temp_directory_path(error) / std::format(L"{}-{}.tmp", TASKDECK, GetCurrentProcessId());
    if (!MoveFileExW(program.c_str(), away.c_str(), MOVEFILE_REPLACE_EXISTING))
        Tell(std::format(L"제거했습니다. 남은 이 파일은 직접 지워 주세요.\n\n{}", program.wstring()), MB_ICONINFORMATION);
    return 0;
}

bool IsWindows11() {
    OSVERSIONINFOEXW wanted{sizeof(wanted)};
    wanted.dwMajorVersion = 10;
    wanted.dwBuildNumber = 22000;
    auto mask = VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL);
    mask = VerSetConditionMask(mask, VER_BUILDNUMBER, VER_GREATER_EQUAL);
    return VerifyVersionInfoW(&wanted, VER_MAJORVERSION | VER_BUILDNUMBER, mask);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    const std::wstring_view command = arguments;  // The command prompt may leave a space at the end.
    if (constexpr std::wstring_view flag = L"--guard "; command.starts_with(flag)) return Guard(_wtoi(arguments + flag.size()));
    if (!IsWindows11()) {
        Tell(L"TaskDeck은 Windows 11에서만 쓸 수 있습니다.", MB_ICONERROR);
        return 1;
    }
    OleInitialize(nullptr);
    // Otherwise the folder it was started from could not be deleted, and programs would be looked for there.
    SetCurrentDirectoryW(KnownFolder(FOLDERID_System).c_str());
    if (command.starts_with(L"--stop")) return StopRunning() ? 0 : 1;  // For install.cmd, before it replaces the program.
    if (command.starts_with(L"--uninstall")) return Uninstall();
    CreateMutexW(nullptr, FALSE, kMutex);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Started again, as an app would be: show the settings of the one that is running.
        DWORD process = 0;
        HWND dock = FindWindowW(kBarClass, nullptr);
        GetWindowThreadProcessId(dock, &process);
        AllowSetForegroundWindow(process);
        PostMessageW(dock, kMsgSettings, 0, 0);
        return 0;
    }

    g.instance = instance;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic));
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&g_d2d));
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(g_dwrite.GetAddressOf()));
    constexpr auto bold = DWRITE_FONT_WEIGHT_SEMI_BOLD, normal = DWRITE_FONT_WEIGHT_NORMAL;
    g.title = MakeFormat(15, bold, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.heading = MakeFormat(15, bold, DWRITE_TEXT_ALIGNMENT_LEADING);
    g.caption = MakeFormat(12, normal, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    g.hint = MakeFormat(12, normal, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    g.row = MakeFormat(13.5f, normal, DWRITE_TEXT_ALIGNMENT_LEADING);
    g.body = MakeFormat(13, normal, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.strong = MakeFormat(15, bold, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.figure = MakeFormat(12.5f, bold, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.note = MakeFormat(10.5f, normal, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.badge = MakeFormat(11, bold, DWRITE_TEXT_ALIGNMENT_CENTER);
    g.glyph = MakeFormat(17, normal, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, L"Segoe Fluent Icons");
    g_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &g.round);

    g.root = Home() / L"folders";
    std::error_code error;
    if (fs::create_directories(g.root, error)) AddPinnedApps();
    RegisterInstalled();
    g.level = std::min<int>(ReadSetting(L"Level"), kFoldedLevel - 1);
    g.collapsed = ReadSetting(L"Collapsed") != 0;
    g.size = std::clamp(ReadSetting(L"Size", 100) / 100.0f, kMinSize, kMaxSize);
    g.showTaskbar = ReadSetting(L"ShowTaskbar") != 0;
    g.magnify = ReadSetting(L"Magnify", 1) != 0;
    g.badges = ReadSetting(L"Badges", 1) != 0;
    g.updates = ReadSetting(L"Updates", 1) != 0;
    g.blur = ReadSetting(L"Blur", ReadSetting(L"EnableTransparency", 1, kThemeKey)) != 0;
    g.clear = std::min(ReadSetting(L"Clear", std::lround(kClear * 100)) / 100.0f, 1.0f);
    g.mode = static_cast<Mode>(std::min<DWORD>(ReadSetting(L"Mode"), 2));
    g.side = static_cast<Side>(std::min<DWORD>(ReadSetting(L"Side"), 2));

    g.bar.Init();
    g.popup.Init();
    g.tip.Init();
    g.preview.surface.Init();
    g.menu.Init();
    g.settings.Init();
    constexpr DWORD over = WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    g.bar.hwnd = MakeWindow(kBarClass, BarProc, over | WS_EX_LAYERED | WS_EX_NOACTIVATE);
    g.popup.hwnd = MakeWindow(kPopupClass, PopupProc, over | WS_EX_LAYERED);
    g.tip.hwnd = MakeWindow(kTipClass, DefWindowProcW, over | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);
    g.preview.surface.hwnd = MakeWindow(kPreviewClass, PreviewProc, over | WS_EX_LAYERED | WS_EX_NOACTIVATE);
    g.editor = MakeWindow(kEditorClass, EditorProc, over);
    g.settings.hwnd = MakeWindow(kSettingsClass, SettingsProc, WS_EX_LAYERED | WS_EX_APPWINDOW);
    g.edit = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, g.editor, nullptr,
                             instance, nullptr);
    SetWindowSubclass(g.edit, EditKeys, 0, 0);
    InitBlur();
    DropTarget barDrop(g.bar), popupDrop(g.popup);
    RegisterDragDrop(g.bar.hwnd, &barDrop);
    RegisterDragDrop(g.popup.hwnd, &popupDrop);
    StartGuard();
    Refresh();  // Without waiting for the first reading, which can take long.
    SetTimer(g.bar.hwnd, kTimerIme, 300, nullptr);
    if (g.updates) SetTimer(g.bar.hwnd, kTimerUpdate, kMinute, nullptr);  // Once Windows has settled down.

    HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0,
                                         WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread sampler(SampleLoop, g.bar.hwnd, stop);
    HANDLE changes = FindFirstChangeNotificationW(
        g.root.c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);

    for (bool running = true; running;) {
        DWORD count = changes != INVALID_HANDLE_VALUE ? 1 : 0;
        DWORD signal = MsgWaitForMultipleObjectsEx(count, &changes, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (count && signal == WAIT_OBJECT_0) {
            SetTimer(g.bar.hwnd, kTimerReload, 300, nullptr);
            FindNextChangeNotification(changes);
        }
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    SetEvent(stop);
    sampler.join();
    UnhookWinEvent(hook);
    // Direct2D objects in globals must not outlive COM; the process is ending, so skip static destructors.
    ExitProcess(0);
}
