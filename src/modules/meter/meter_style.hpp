#pragma once

#include <windows.h>
#include <objidl.h>
#include <dwmapi.h>
#include <algorithm>
// The Windows SDK's GDI+ headers use unqualified min/max even with NOMINMAX.
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

namespace combat::meter::style {
constexpr COLORREF canvas = RGB(22,23,34);
constexpr COLORREF surface = RGB(38,37,54);
constexpr COLORREF button = RGB(48,46,67);
constexpr COLORREF hover = RGB(72,62,97);
constexpr COLORREF separator = RGB(57,54,75);
constexpr COLORREF ink = RGB(246,244,255);
constexpr COLORREF muted = RGB(190,183,208);
constexpr COLORREF lavender = RGB(196,175,255);
constexpr COLORREF mint = RGB(133,231,211);
constexpr COLORREF peach = RGB(255,195,131);

inline Gdiplus::Color color(COLORREF rgb) {
    return Gdiplus::Color(GetRValue(rgb),GetGValue(rgb),GetBValue(rgb));
}
inline void fill(HDC dc, RECT r, COLORREF rgb) {
    SetDCBrushColor(dc,rgb);
    FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// Keep the working image in CPU memory. Mixing GDI text and translucent
// glass on a device bitmap otherwise causes a readback for each layer.
class BackBuffer {
    HDC dc=nullptr;
    HBITMAP bitmap=nullptr;
    HGDIOBJ previous=nullptr;
    int width=0,height=0;
    void reset() {
        if (previous) SelectObject(dc,previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        previous=nullptr;
        bitmap=nullptr;
        dc=nullptr;
    }
public:
    BackBuffer()=default;
    BackBuffer(const BackBuffer&)=delete;
    BackBuffer& operator=(const BackBuffer&)=delete;
    ~BackBuffer() {reset();}
    HDC get(HDC reference,int w,int h) {
        if (dc && width==w && height==h) return dc;
        reset();
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=w;
        info.bmiHeader.biHeight=-h;
        info.bmiHeader.biPlanes=1;
        info.bmiHeader.biBitCount=32;
        info.bmiHeader.biCompression=BI_RGB;
        void* pixels=nullptr;
        dc=CreateCompatibleDC(reference);
        bitmap=CreateDIBSection(reference,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if (!bitmap || !dc || !(previous=SelectObject(dc,bitmap))) {
            reset();
            return nullptr;
        }
        width=w;height=h;
        return dc;
    }
};

// The runtime belongs to one meter UI thread, never to the DLL loader.
// Graphics instances finish before text is drawn into the same back buffer.
class Shapes {
    ULONG_PTR token = 0;
    HICON small_icon = nullptr, large_icon = nullptr;

    // A 16-unit grid keeps all three columns distinct at the smallest shell
    // size. Use this same vector artwork in the custom caption and taskbar.
    static bool draw_emblem(Gdiplus::Graphics& g,int size) {
        using namespace Gdiplus;
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.ScaleTransform(size/16.f,size/16.f);
        GraphicsPath tile;
        tile.AddArc(0,0,8,8,180,90);
        tile.AddArc(8,0,8,8,270,90);
        tile.AddArc(8,8,8,8,0,90);
        tile.AddArc(0,8,8,8,90,90);
        tile.CloseFigure();
        LinearGradientBrush wash(Point(0,0),Point(16,16),Color(110,255,210),Color(0,182,226));
        Pen bar(Color(8,36,56),2.f);
        bar.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        return g.FillPath(&wash,&tile)==Ok &&
               g.DrawLine(&bar,4,12,4,10)==Ok &&
               g.DrawLine(&bar,8,12,8,7)==Ok &&
               g.DrawLine(&bar,12,12,12,4)==Ok;
    }

    static void replace_icon(HWND hwnd,WPARAM kind,int size,HICON& owned) {
        if (size<=0) return;
        Gdiplus::Bitmap bitmap(size,size,PixelFormat32bppARGB);
        {
            Gdiplus::Graphics g(&bitmap);
            if (g.Clear(Gdiplus::Color(0,0,0,0))!=Gdiplus::Ok || !draw_emblem(g,size)) return;
        }
        HICON next=nullptr;
        if (bitmap.GetHICON(&next)!=Gdiplus::Ok || !next) return;
        // WM_SETICON can return a shared class icon. Release only our own.
        SendMessageW(hwnd,WM_SETICON,kind,reinterpret_cast<LPARAM>(next));
        if (owned) DestroyIcon(owned);
        owned=next;
    }
public:
    Shapes() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token,&input,nullptr)!=Gdiplus::Ok) token=0;
    }
    Shapes(const Shapes&)=delete;
    Shapes& operator=(const Shapes&)=delete;
    ~Shapes() {
        if (small_icon) DestroyIcon(small_icon);
        if (large_icon) DestroyIcon(large_icon);
        if (token) Gdiplus::GdiplusShutdown(token);
    }

    void set_window_icons(HWND hwnd,UINT dpi) {
        if (!token) return;
        replace_icon(hwnd,ICON_BIG,GetSystemMetricsForDpi(SM_CXICON,dpi),large_icon);
        replace_icon(hwnd,ICON_SMALL,GetSystemMetricsForDpi(SM_CXSMICON,dpi),small_icon);
    }

    bool enabled() const {return token!=0;}
    void backdrop(HDC dc, RECT r) const {
        fill(dc,r,canvas);
        if (!token || r.right<1 || r.bottom<1) return;
        Gdiplus::Graphics g(dc);
        Gdiplus::LinearGradientBrush wash(Gdiplus::Point(0,0),
            Gdiplus::Point(r.right,r.bottom),color(RGB(42,35,61)),color(canvas));
        wash.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
        Gdiplus::REAL values[]{0.f,0.84f,1.f,1.f};
        Gdiplus::REAL stops[]{0.f,0.32f,0.64f,1.f};
        wash.SetBlend(values,stops,4);
        g.FillRectangle(&wash,0,0,static_cast<int>(r.right),static_cast<int>(r.bottom));
    }

    void rect(HDC dc,RECT r,int radius,COLORREF left,COLORREF right=CLR_INVALID) const {
        const int w=r.right-r.left, h=r.bottom-r.top;
        if (w<=0 || h<=0) return;
        if (!token || w<2 || h<2) { fill(dc,r,left); return; }
        const int d=std::min({w,h,2*radius});
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        Gdiplus::GraphicsPath path;
        if (d>1) {
            path.AddArc(r.left,r.top,d,d,180,90);
            path.AddArc(r.right-d,r.top,d,d,270,90);
            path.AddArc(r.right-d,r.bottom-d,d,d,0,90);
            path.AddArc(r.left,r.bottom-d,d,d,90,90);
            path.CloseFigure();
        } else path.AddRectangle(Gdiplus::Rect(r.left,r.top,w,h));
        if (right==CLR_INVALID) {
            Gdiplus::SolidBrush brush(color(left));
            g.FillPath(&brush,&path);
        } else {
            Gdiplus::LinearGradientBrush brush(Gdiplus::Point(r.left,0),
                Gdiplus::Point(r.right,0),color(left),color(right));
            g.FillPath(&brush,&path);
        }
    }

    void emblem(HDC dc,int x,int y,int size) const {
        if (!token) return;
        Gdiplus::Graphics g(dc);
        g.TranslateTransform(static_cast<float>(x),static_cast<float>(y));
        draw_emblem(g,size);
    }
};
} // namespace combat::meter::style
