#include "menu/canvas.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <dwrite_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <string>

#pragma clang diagnostic ignored "-Wlanguage-extension-token"  // __uuidof, in the headers of Windows

namespace b2::menu {

using Microsoft::WRL::ComPtr;

namespace {

constexpr const wchar_t* kFont = L"Palatino Linotype";
constexpr float kCapHeight = 0.70f;  // Of the capital letters of that font, per unit of size
constexpr float kArtSize = 640.0f;   // The magic circle is drawn once at this size and then only turned
constexpr float kRunesWidth = 1080.0f;
constexpr float kRunesHeight = 100.0f;

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("Windows could not draw this window (") + what + ", error " + std::to_string(hr) + ").");
}

std::wstring wide(std::string_view s) {
    std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

D2D1_COLOR_F d2d(Color c, float opacity = 1) { return {c.r, c.g, c.b, c.a * opacity}; }
D2D1_RECT_F d2d(const Rect& r) { return {r.x, r.y, r.x + r.w, r.y + r.h}; }

// The same "random" number between 0 and 1 for the same input
float noise(unsigned n) {
    n = (n ^ 61) ^ (n >> 16);
    n *= 9;
    n ^= n >> 4;
    n *= 0x27d4eb2d;
    n ^= n >> 15;
    return static_cast<float>(n % 10007) / 10007.0f;
}

std::wstring runes(unsigned seed, int count) {
    std::wstring out;
    for (int i = 0; i < count; ++i) {
        const float n = noise(seed * 977 + static_cast<unsigned>(i));
        out += n < 0.14f ? L' ' : static_cast<wchar_t>(0x16A0 + static_cast<int>(n * 74));
    }
    return out;
}

struct Stop {
    float at;
    Color color;
};

}  // namespace

struct Canvas::Impl {
    HWND window = nullptr;
    double seconds = 0;
    UINT width = 0, height = 0;
    float scale = 1;                       // Pixels per unit of the 1280x720 space
    D2D1_POINT_2F corner{};                // Of that space inside the window, in its own units
    ComPtr<ID2D1Factory1> factory;
    ComPtr<IDWriteFactory> write;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1Effect> blur;
    ComPtr<ID2D1Bitmap1> circle, rune_lines;
    ComPtr<ID2D1Bitmap1> drawn, readable;  // Without a window

    explicit Impl(HWND w) : window(w) {
        check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()), "Direct2D");
        check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(write.GetAddressOf())), "DirectWrite");
        create_device();
    }

    void create_device() {
        circle.Reset();
        rune_lines.Reset();
        drawn.Reset();
        readable.Reset();
        blur.Reset();
        dc.Reset();
        swap.Reset();
        ComPtr<ID3D11Device> d3d;
        // Without a usable graphics card Windows draws with the processor
        for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                            d3d.ReleaseAndGetAddressOf(), nullptr, nullptr))) break;
        }
        if (!d3d) throw std::runtime_error("Windows could not draw this window (Direct3D 11).");
        ComPtr<IDXGIDevice1> dxgi;
        check(d3d.As(&dxgi), "DXGI");
        if (window) create_swap_chain(d3d.Get(), dxgi.Get());
        ComPtr<ID2D1Device> device;
        check(factory->CreateDevice(dxgi.Get(), &device), "Direct2D device");
        check(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc), "Direct2D context");
        check(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blur), "blur");
        width = height = 0;
    }

    void create_swap_chain(ID3D11Device* d3d, IDXGIDevice1* dxgi) {
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> dxgi_factory;
        check(dxgi->GetAdapter(&adapter), "adapter");
        check(adapter->GetParent(IID_PPV_ARGS(&dxgi_factory)), "DXGI factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        check(dxgi_factory->CreateSwapChainForHwnd(d3d, window, &desc, nullptr, nullptr, &swap), "window");
        dxgi_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
        dxgi->SetMaximumFrameLatency(1);
    }

    void fit_window() {
        RECT client{};
        GetClientRect(window, &client);
        const UINT w = static_cast<UINT>(std::max(client.right, 1L)), h = static_cast<UINT>(std::max(client.bottom, 1L));
        if (w == width && h == height) return;
        dc->SetTarget(nullptr);
        check(swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0), "size");
        width = w;
        height = h;
        scale = std::min(static_cast<float>(w) / kWidth, static_cast<float>(h) / kHeight);
        corner = {(static_cast<float>(w) / scale - kWidth) / 2, (static_cast<float>(h) / scale - kHeight) / 2};
        ComPtr<IDXGISurface> surface;
        ComPtr<ID2D1Bitmap1> target;
        check(swap->GetBuffer(0, IID_PPV_ARGS(&surface)), "buffer");
        const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96 * scale, 96 * scale,
                                                 D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, nullptr};
        check(dc->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target), "target");
        draw_to(target.Get());
    }

    void draw_to(ID2D1Bitmap1* target) {
        dc->SetTarget(target);
        dc->SetDpi(96 * scale, 96 * scale);  // Letters and blurs are then as sharp as the size allows
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }

    void fit(Size size, float new_scale) {
        const bool same = drawn && drawn->GetPixelSize().width == size.width && drawn->GetPixelSize().height == size.height;
        width = size.width;
        height = size.height;
        scale = new_scale;
        if (!same) {
            D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96, 96, D2D1_BITMAP_OPTIONS_TARGET, nullptr};
            check(dc->CreateBitmap({width, height}, nullptr, 0, &properties, drawn.ReleaseAndGetAddressOf()), "target");
            properties.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
            check(dc->CreateBitmap({width, height}, nullptr, 0, &properties, readable.ReleaseAndGetAddressOf()), "copy");
        }
        draw_to(drawn.Get());
    }

    void draw_once() {
        if (!circle) circle = picture(kArtSize, kArtSize, [&] { draw_circle_art(); });
        if (!rune_lines) rune_lines = picture(kRunesWidth, kRunesHeight, [&] { draw_rune_lines(); });
    }

    // ---- Brushes and text ----

    ComPtr<ID2D1SolidColorBrush> solid(D2D1_COLOR_F color) {
        ComPtr<ID2D1SolidColorBrush> brush;
        check(dc->CreateSolidColorBrush(color, &brush), "color");
        return brush;
    }

    ComPtr<ID2D1GradientStopCollection> stops(std::initializer_list<Stop> list, float opacity) {
        std::array<D2D1_GRADIENT_STOP, 8> out{};
        UINT32 n = 0;
        for (const Stop& s : list) out[n++] = {s.at, d2d(s.color, opacity)};
        ComPtr<ID2D1GradientStopCollection> collection;
        check(dc->CreateGradientStopCollection(out.data(), n, &collection), "gradient");
        return collection;
    }

    ComPtr<ID2D1LinearGradientBrush> linear(D2D1_POINT_2F from, D2D1_POINT_2F to, std::initializer_list<Stop> list, float opacity = 1) {
        ComPtr<ID2D1LinearGradientBrush> brush;
        check(dc->CreateLinearGradientBrush({from, to}, stops(list, opacity).Get(), &brush), "gradient");
        return brush;
    }

    // A soft spot of light
    void spot(float x, float y, float rx, float ry, Color color, float opacity = 1) {
        ComPtr<ID2D1RadialGradientBrush> brush;
        const Color clear{color.r, color.g, color.b, 0};
        const Color half{color.r, color.g, color.b, color.a * 0.35f};
        check(dc->CreateRadialGradientBrush({{x, y}, {0, 0}, rx, ry}, stops({{0, color}, {0.45f, half}, {1, clear}}, opacity).Get(), &brush), "gradient");
        dc->FillEllipse({{x, y}, rx, ry}, brush.Get());
    }

    ComPtr<IDWriteTextLayout> layout(const std::wstring& text, const TextStyle& style, float w, float h) {
        ComPtr<IDWriteTextFormat> format;
        check(write->CreateTextFormat(kFont, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, style.size, L"en-US", &format), "font");
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetTextAlignment(style.align == Align::Left    ? DWRITE_TEXT_ALIGNMENT_LEADING
                                 : style.align == Align::Right ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                               : DWRITE_TEXT_ALIGNMENT_CENTER);
        if (style.shorten) {
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> dots;
            check(write->CreateEllipsisTrimmingSign(format.Get(), &dots), "font");
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, L'\\', 1};  // Of a path, the last folder stays
            format->SetTrimming(&trimming, dots.Get());
        }
        ComPtr<IDWriteTextLayout> result;
        check(write->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), w, h, &result), "text");
        ComPtr<IDWriteTextLayout1> spaced;
        const DWRITE_TEXT_RANGE all{0, static_cast<UINT32>(text.size())};
        if (style.spacing != 0 && SUCCEEDED(result.As(&spaced))) {
            spaced->SetCharacterSpacing(0, style.spacing, 0, all);
            ComPtr<IDWriteTypography> apart;  // No "tt" or "ff" in one piece between letters that are apart
            check(write->CreateTypography(&apart), "font");
            apart->AddFontFeature({DWRITE_FONT_FEATURE_TAG_STANDARD_LIGATURES, 0});
            result->SetTypography(apart.Get(), all);
        }
        return result;
    }

    // Records what `draw` paints, to be blurred
    template <typename Fn>
    ComPtr<ID2D1CommandList> record(Fn draw) {
        ComPtr<ID2D1CommandList> list;
        check(dc->CreateCommandList(&list), "list");
        ComPtr<ID2D1Image> before;
        D2D1_MATRIX_3X2_F transform;
        dc->GetTarget(&before);
        dc->GetTransform(&transform);
        dc->SetTarget(list.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        draw();
        dc->SetTarget(before.Get());
        dc->SetTransform(transform);
        check(list->Close(), "list");
        return list;
    }

    void blurred(ID2D1Image* image, float radius) {
        blur->SetInput(0, image);
        blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, radius);
        dc->DrawImage(blur.Get());
        blur->SetInput(0, nullptr);
    }

    // Small lights that drift and fade, like the ones around the selection in the game
    void sparks(const Rect& area, int count, unsigned seed, float opacity) {
        const auto brush = solid({0.55f, 0.85f, 1.0f, 1.0f});
        for (int i = 0; i < count; ++i) {
            const unsigned id = seed * 131 + static_cast<unsigned>(i) * 17;
            const float life = 2.5f + 3.0f * noise(id);
            const double turns = seconds / life + noise(id + 1);
            const float age = static_cast<float>(turns - std::floor(turns));
            const unsigned birth = id + 1000 * static_cast<unsigned>(std::floor(turns));
            const float x = area.x + area.w * noise(birth + 2) + 24 * age * (noise(birth + 3) - 0.3f);
            const float y = area.y + area.h * noise(birth + 4) - 14 * age;
            const float size = 0.6f + 1.1f * noise(birth + 5);
            brush->SetOpacity(opacity * std::sin(age * std::numbers::pi_v<float>));
            dc->FillRectangle({x - size, y - size, x + size, y + size}, brush.Get());
        }
    }

    // ---- Pictures that are drawn once ----

    template <typename Fn>
    ComPtr<ID2D1Bitmap1> picture(float w, float h, Fn draw) {
        constexpr float kSharpness = 2;
        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96 * kSharpness, 96 * kSharpness,
                                                 D2D1_BITMAP_OPTIONS_TARGET, nullptr};
        check(dc->CreateBitmap({static_cast<UINT32>(w * kSharpness), static_cast<UINT32>(h * kSharpness)}, nullptr, 0, &properties, &bitmap), "picture");
        dc->SetTarget(bitmap.Get());
        dc->SetDpi(96 * kSharpness, 96 * kSharpness);
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->Clear(D2D1_COLOR_F{0, 0, 0, 0});
        draw();
        check(dc->EndDraw(), "picture");
        width = height = 0;  // The next frame goes back to the window
        return bitmap;
    }

    void ring_of_runes(float radius, float size, int count, unsigned seed, ID2D1Brush* brush) {
        const std::wstring text = runes(seed, count);
        const D2D1_POINT_2F center{kArtSize / 2, kArtSize / 2};
        for (int i = 0; i < count; ++i) {
            const auto letter = layout(text.substr(static_cast<size_t>(i), 1), {.size = size, .align = Align::Center}, size * 2, size * 2);
            dc->SetTransform(D2D1::Matrix3x2F::Rotation(360.0f * static_cast<float>(i) / static_cast<float>(count), center));
            dc->DrawTextLayout({center.x - size, center.y - radius - size}, letter.Get(), brush);
        }
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    void draw_circle_art() {
        const D2D1_POINT_2F c{kArtSize / 2, kArtSize / 2};
        const auto line = solid({0.24f, 0.60f, 0.95f, 1.0f});
        const auto faint = solid({0.24f, 0.60f, 0.95f, 0.35f});
        const auto ring = [&](float r, float thickness, ID2D1Brush* brush) { dc->DrawEllipse({c, r, r}, brush, thickness); };
        ring(312, 5, faint.Get());
        ring(303, 1.5f, line.Get());
        ring(262, 1.5f, line.Get());
        ring(256, 0.8f, line.Get());
        ring_of_runes(282, 22, 64, 5, line.Get());
        // Two moons, back to back, inside a star of eight points
        const auto at = [&](float r, float degrees) {
            const float a = degrees * std::numbers::pi_v<float> / 180;
            return D2D1_POINT_2F{c.x + r * std::sin(a), c.y - r * std::cos(a)};
        };
        for (int i = 0; i < 8; ++i) {
            dc->DrawLine(at(256, 45.0f * static_cast<float>(i)), at(256, 45.0f * static_cast<float>(i + 3)), faint.Get(), 1.2f);
            const D2D1_POINT_2F p = at(228, 45.0f * static_cast<float>(i) + 22.5f);
            dc->DrawEllipse({p, 13, 13}, line.Get(), 1);
            dc->DrawEllipse({p, 5, 5}, faint.Get(), 1);
        }
        ring(181, 1.5f, line.Get());
        ring(174, 0.8f, faint.Get());
        ring_of_runes(157, 16, 48, 9, faint.Get());
        ring(139, 1.5f, line.Get());
        for (const float side : {-1.0f, 1.0f}) {
            ComPtr<ID2D1EllipseGeometry> outer, inner;
            ComPtr<ID2D1PathGeometry> moon;
            ComPtr<ID2D1GeometrySink> sink;
            check(factory->CreateEllipseGeometry(D2D1_ELLIPSE{{c.x + side * 38, c.y}, 88, 88}, &outer), "moon");
            check(factory->CreateEllipseGeometry(D2D1_ELLIPSE{{c.x + side * 72, c.y}, 74, 74}, &inner), "moon");
            check(factory->CreatePathGeometry(&moon), "moon");
            check(moon->Open(&sink), "moon");
            check(outer->CombineWithGeometry(inner.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get()), "moon");
            check(sink->Close(), "moon");
            dc->FillGeometry(moon.Get(), faint.Get());
            dc->DrawGeometry(moon.Get(), line.Get(), 1.2f);
        }
    }

    void draw_rune_lines() {
        const Color ink{0.45f, 0.80f, 0.95f, 1}, clear{0.45f, 0.80f, 0.95f, 0};
        const auto brush = linear({0, 0}, {kRunesWidth, 0}, {{0, clear}, {0.1f, ink}, {0.9f, ink}, {1, clear}});
        constexpr float kLine = 8.4f;
        for (int i = 0; static_cast<float>(i) * kLine < kRunesHeight; ++i) {
            const auto text = layout(runes(static_cast<unsigned>(i) + 40, 420), {.size = 7, .shorten = true}, kRunesWidth, kLine);
            dc->DrawTextLayout({0, static_cast<float>(i) * kLine}, text.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    void background() {
        dc->Clear(D2D1_COLOR_F{0, 0, 0, 1});
        const float w = static_cast<float>(width) / scale, h = static_cast<float>(height) / scale;
        const auto sky = linear({0, 0}, {0, h}, {{0, {0.020f, 0.130f, 0.320f, 1}}, {0.28f, {0.008f, 0.062f, 0.165f, 1}},
                                                 {0.62f, {0.003f, 0.018f, 0.050f, 1}}, {1, {0, 0.001f, 0.004f, 1}}});
        dc->FillRectangle({0, 0, w, h}, sky.Get());
        for (unsigned i = 0; i < 7; ++i) {  // Slow smoke
            const float t = static_cast<float>(seconds) * (0.03f + 0.03f * noise(i + 20)) + 7 * noise(i + 30);
            const float x = w * (0.5f + 0.55f * std::sin(t + static_cast<float>(i) * 1.7f));
            const float y = h * (0.35f + 0.40f * std::cos(t * 0.8f + static_cast<float>(i) * 2.3f));
            spot(x, y, 300 + 160 * noise(i), 170 + 90 * noise(i + 10), {0.03f, 0.13f, 0.34f, 0.20f});
        }
    }
};

Canvas::Canvas(HWND__* window) : impl_(std::make_unique<Impl>(window)) {}
Canvas::Canvas() : impl_(std::make_unique<Impl>(nullptr)) {}
Canvas::~Canvas() = default;

void Canvas::begin(double seconds) {
    Impl& d = *impl_;
    d.seconds = seconds;
    d.draw_once();
    d.fit_window();
    d.dc->BeginDraw();
    d.dc->SetTransform(D2D1::Matrix3x2F::Identity());
    d.background();
    d.dc->SetTransform(D2D1::Matrix3x2F::Translation(d.corner.x, d.corner.y));
}

void Canvas::end() {
    Impl& d = *impl_;
    HRESULT hr = d.dc->EndDraw();
    if (SUCCEEDED(hr)) hr = d.swap->Present(1, 0);
    if (hr == DXGI_STATUS_OCCLUDED) Sleep(50);  // Nobody sees it and Windows did not wait
    // After a driver update or a crash of the graphics card everything has to be created again
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) d.create_device();
    else check(hr, "picture");
}

Canvas::Size Canvas::size_of(const Rect& part, float scale) {
    return {static_cast<u32>(std::max(std::ceil(part.w * scale), 1.0f)), static_cast<u32>(std::max(std::ceil(part.h * scale), 1.0f))};
}

void Canvas::begin(double seconds, const Rect& part, float scale) {
    Impl& d = *impl_;
    d.seconds = seconds;
    d.draw_once();
    d.fit(size_of(part, scale), scale);
    d.corner = {-part.x, -part.y};
    d.dc->BeginDraw();
    d.dc->Clear(D2D1_COLOR_F{0, 0, 0, 0});
    d.dc->SetTransform(D2D1::Matrix3x2F::Translation(d.corner.x, d.corner.y));
}

void Canvas::end(u8* pixels) {
    Impl& d = *impl_;
    const HRESULT hr = d.dc->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        d.create_device();
        return;
    }
    check(hr, "picture");
    check(d.readable->CopyFromBitmap(nullptr, d.drawn.Get(), nullptr), "copy");
    D2D1_MAPPED_RECT rows{};
    check(d.readable->Map(D2D1_MAP_OPTIONS_READ, &rows), "copy");
    const usize row = usize{d.width} * 4;
    for (u32 y = 0; y < d.height; ++y) std::memcpy(pixels + y * row, rows.bits + usize{y} * rows.pitch, row);
    d.readable->Unmap();
}

float Canvas::x_of(float pixel) const { return pixel / impl_->scale - impl_->corner.x; }
float Canvas::y_of(float pixel) const { return pixel / impl_->scale - impl_->corner.y; }

void Canvas::text(std::string_view text, const Rect& box, const TextStyle& style) {
    Impl& d = *impl_;
    const std::wstring w = wide(text);
    TextStyle s = style;
    auto layout = d.layout(w, s, box.w, box.h);
    if (s.smallest > 0) {
        DWRITE_TEXT_METRICS m{};
        while (SUCCEEDED(layout->GetMetrics(&m)) && (m.height > box.h || m.width > box.w) && s.size > s.smallest) {
            s.size = std::max(s.size - 1, s.smallest);
            layout = d.layout(w, s, box.w, box.h);
        }
    }
    d.dc->DrawTextLayout({box.x, box.y}, layout.Get(), d.solid(d2d(s.color)).Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float Canvas::text_width(std::string_view text, const TextStyle& style) {
    DWRITE_TEXT_METRICS m{};
    impl_->layout(wide(text), style, 4000, 100)->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

void Canvas::menu_entry(std::string_view text, float center_y, float size, float focus, float opacity) {
    Impl& d = *impl_;
    const std::wstring w = wide(text);
    const float cx = kWidth / 2;
    const auto layout = d.layout(w, {.size = size, .align = Align::Center, .spacing = size * 0.07f}, kWidth, size * 2);
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetLineMetrics(&line, 1, &lines);
    layout->GetMetrics(&m);
    const float cap = size * kCapHeight;
    const float top = center_y - cap / 2;                         // Of the letters
    const float y = top + cap - (m.top + line.baseline);          // Of the layout
    const float baseline = top + cap;

    d.spot(cx, baseline, 60 + m.width * 0.62f, size * 0.55f, {0.02f, 0.10f, 0.45f, 0.55f}, opacity);
    const auto fill = d.linear({0, top}, {0, baseline}, {{0, {0.24f + 0.26f * focus, 0.56f + 0.33f * focus, 0.68f + 0.32f * focus, 1}},
                                                         {1, {0.10f + 0.02f * focus, 0.33f + 0.05f * focus, 0.52f + 0.14f * focus, 1}}}, opacity);
    const auto letters = [&] {
        d.dc->DrawTextLayout({0, y}, layout.Get(), fill.Get());
        // The O of the witches: a pupil inside and a cross below
        for (size_t i = 0; i < w.size(); ++i) {
            if (w[i] != L'O') continue;
            FLOAT px = 0, py = 0;
            DWRITE_HIT_TEST_METRICS hit{};
            layout->HitTestTextPosition(static_cast<UINT32>(i), FALSE, &px, &py, &hit);
            const float ox = px + (hit.width - size * 0.07f) / 2, stroke = std::max(size * 0.035f, 1.0f);
            d.dc->FillEllipse({{ox, top + cap / 2}, size * 0.035f, cap * 0.27f}, fill.Get());
            d.dc->DrawLine({ox, baseline}, {ox, baseline + size * 0.27f}, fill.Get(), stroke);
            d.dc->DrawLine({ox - size * 0.15f, baseline + size * 0.13f}, {ox + size * 0.15f, baseline + size * 0.13f}, fill.Get(), stroke);
        }
    };
    const auto picture = d.record(letters);
    if (focus > 0.05f) {
        const float pulse = 0.85f + 0.15f * static_cast<float>(std::sin(d.seconds * 2.2));
        d.blurred(picture.Get(), 5 + 7 * focus * pulse);
    }
    const float softness = 1.9f * (1 - focus);
    if (softness > 0.3f) d.blurred(picture.Get(), softness);
    else letters();
    if (focus > 0.9f) d.sparks({cx - m.width / 2 - 20, top - 8, m.width + 40, cap + 30}, 14, 3, 0.8f * opacity);
}

void Canvas::page_title(std::string_view text) {
    Impl& d = *impl_;
    const Color cyan{0.10f, 0.62f, 0.95f, 0.85f}, blue{0.02f, 0.16f, 0.62f, 0.55f}, clear{0.02f, 0.10f, 0.45f, 0};
    const float left = -d.corner.x;
    d.dc->FillRectangle({left, 46, 440, 88}, d.linear({left, 0}, {440, 0}, {{0, cyan}, {0.42f, blue}, {1, clear}}).Get());
    d.spot(30, 67, 190, 44, {0.10f, 0.55f, 1.0f, 0.35f});
    d.sparks({left, 44, 330, 46}, 18, 11, 0.9f);

    const std::wstring w = wide(text);
    const auto layout = d.layout(w, {.size = 34, .spacing = 2.0f, .shorten = true}, 700, 70);
    for (UINT32 i = 0; i < w.size(); ++i) {
        if (i == 0 || w[i - 1] == L' ') layout->SetFontSize(48, {i, 1});
    }
    const auto letters = [&] { d.dc->DrawTextLayout({84, 28}, layout.Get(), d.solid({0.72f, 0.94f, 1.0f, 1}).Get()); };
    d.blurred(d.record(letters).Get(), 5);
    letters();
}

void Canvas::panel(const Rect& box) {
    Impl& d = *impl_;
    d.dc->FillRectangle(d2d(box), d.linear({0, box.y}, {0, box.y + box.h}, {{0, {0.012f, 0.060f, 0.150f, 0.93f}}, {0.5f, {0.006f, 0.030f, 0.080f, 0.88f}},
                                                                            {1, {0.002f, 0.012f, 0.034f, 0.93f}}}).Get());
    d.dc->DrawRectangle({box.x + 0.75f, box.y + 0.75f, box.x + box.w - 0.75f, box.y + box.h - 0.75f}, d.solid({0.30f, 0.66f, 0.92f, 0.50f}).Get(), 1.5f);
}

void Canvas::line(const Rect& box, float opacity) {
    Impl& d = *impl_;
    const Color ink{0.45f, 0.86f, 1.0f, 1}, clear{0.45f, 0.86f, 1.0f, 0};
    d.dc->FillRectangle(d2d(box), d.linear({box.x, 0}, {box.x + box.w, 0}, {{0, clear}, {0.2f, ink}, {0.8f, ink}, {1, clear}}, opacity).Get());
}

void Canvas::row(const Rect& box, bool selected) {
    Impl& d = *impl_;
    const Color c = selected ? Color{0.05f, 0.42f, 0.64f, 0.80f} : Color{0.02f, 0.13f, 0.20f, 0.72f};
    const auto across = [&](Color ink) {
        const Color none{ink.r, ink.g, ink.b, 0};
        return d.linear({box.x, 0}, {box.x + box.w, 0}, {{0, none}, {0.05f, ink}, {0.93f, ink}, {1, none}});
    };
    if (selected) d.spot(box.x + box.w / 2, box.y + box.h / 2, box.w * 0.56f, box.h * 1.1f, {0.03f, 0.25f, 0.60f, 0.45f});
    d.dc->FillRectangle(d2d(box), across(c).Get());
    const float shown = std::min(box.h, kRunesHeight);
    d.dc->DrawBitmap(d.rune_lines.Get(), d2d(box), selected ? 0.30f : 0.16f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                     D2D1_RECT_F{0, 0, kRunesWidth, shown});
    if (selected) {
        const auto edge = across({0.35f, 0.80f, 1.0f, 0.55f});
        d.dc->FillRectangle({box.x, box.y, box.x + box.w, box.y + 1.2f}, edge.Get());
        d.dc->FillRectangle({box.x, box.y + box.h - 1.2f, box.x + box.w, box.y + box.h}, edge.Get());
        d.sparks({box.x + 10, box.y, 60, box.h}, 7, 21, 0.9f);
        d.sparks({box.x + box.w - 80, box.y, 60, box.h}, 7, 22, 0.9f);
    }
}

void Canvas::row_number(int number, float center_x, float center_y, bool selected) {
    Impl& d = *impl_;
    const Color ink = selected ? Color{0.70f, 0.96f, 1.0f, 1} : Color{0.40f, 0.72f, 0.72f, 1};
    text(std::to_string(number), {center_x - 40, center_y - 30, 80, 60}, {.size = 25, .color = ink, .align = Align::Center});
    if (!selected) return;
    const auto brush = d.solid(d2d(ink, 0.8f));
    d.dc->DrawEllipse({{center_x, center_y}, 17, 17}, brush.Get(), 1.2f);
    for (int i = 0; i < 24; ++i) {
        const float a = static_cast<float>(i) * std::numbers::pi_v<float> / 12 + static_cast<float>(d.seconds) * 0.4f;
        d.dc->DrawLine({center_x + 18.5f * std::sin(a), center_y - 18.5f * std::cos(a)}, {center_x + 21 * std::sin(a), center_y - 21 * std::cos(a)}, brush.Get(), 1.2f);
    }
}

void Canvas::arrow(float center_x, float center_y, bool to_right, float opacity) {
    Impl& d = *impl_;
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    check(d.factory->CreatePathGeometry(&path), "arrow");
    check(path->Open(&sink), "arrow");
    const float s = to_right ? 1.0f : -1.0f;
    sink->BeginFigure({center_x + 6 * s, center_y}, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine({center_x - 5 * s, center_y - 7});
    sink->AddLine({center_x - 5 * s, center_y + 7});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    check(sink->Close(), "arrow");
    d.dc->FillGeometry(path.Get(), d.solid({0.70f, 0.96f, 1.0f, opacity}).Get());
}

void Canvas::magic_circle(float center_x, float center_y, float diameter, float opacity) {
    Impl& d = *impl_;
    const D2D1_MATRIX_3X2_F place = D2D1::Matrix3x2F::Rotation(static_cast<float>(d.seconds) * 2.0f, {center_x, center_y}) *
                                    D2D1::Matrix3x2F::Translation(d.corner.x, d.corner.y);
    const float r = diameter / 2;
    d.dc->SetTransform(place);
    d.dc->DrawBitmap(d.circle.Get(), D2D1_RECT_F{center_x - r, center_y - r, center_x + r, center_y + r}, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    d.dc->SetTransform(D2D1::Matrix3x2F::Translation(d.corner.x, d.corner.y));
}

void Canvas::progress_ring(float center_x, float center_y, float diameter, float fraction) {
    Impl& d = *impl_;
    const float r = diameter / 2;
    d.dc->DrawEllipse({{center_x, center_y}, r, r}, d.solid({0.10f, 0.35f, 0.60f, 0.45f}).Get(), 3);
    const float part = std::clamp(fraction, 0.0f, 0.9999f);
    if (part <= 0.0005f) return;
    const float angle = part * 2 * std::numbers::pi_v<float>;
    const D2D1_POINT_2F tip{center_x + r * std::sin(angle), center_y - r * std::cos(angle)};
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    check(d.factory->CreatePathGeometry(&path), "ring");
    check(path->Open(&sink), "ring");
    sink->BeginFigure({center_x, center_y - r}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc({tip, {r, r}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, part > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    check(sink->Close(), "ring");
    const auto draw = [&] { d.dc->DrawGeometry(path.Get(), d.solid({0.45f, 0.88f, 1.0f, 1}).Get(), 4); };
    d.blurred(d.record(draw).Get(), 8);
    draw();
    d.spot(tip.x, tip.y, 26, 26, {0.80f, 0.97f, 1.0f, 0.9f});
}

void Canvas::cloud(const Rect& box) {
    Impl& d = *impl_;
    for (unsigned i = 0; i < 14; ++i) {
        const float t = static_cast<float>(d.seconds) * 0.15f + 6 * noise(i + 70);
        const float x = box.x + box.w * (0.08f + 0.84f * noise(i + 50)) + 18 * std::sin(t);
        const float y = box.y + box.h * (0.15f + 0.70f * noise(i + 60)) + 10 * std::cos(t);
        d.spot(x, y, box.w * 0.34f, box.h * 0.42f, i % 3 == 0 ? Color{0.09f, 0.10f, 0.40f, 0.34f} : Color{0.02f, 0.12f, 0.36f, 0.34f});
    }
}

void Canvas::hint_band(float left) {
    Impl& d = *impl_;
    const float right = kWidth + d.corner.x;
    d.dc->FillRectangle({left, 640, right, 670}, d.linear({left, 0}, {right, 0}, {{0, {0.03f, 0.10f, 0.28f, 0}}, {0.25f, {0.03f, 0.12f, 0.32f, 0.75f}},
                                                                                {1, {0.02f, 0.07f, 0.20f, 0.65f}}}).Get());
}

void Canvas::round_button(std::string_view label, float center_x, float center_y) {
    Impl& d = *impl_;
    ComPtr<ID2D1RadialGradientBrush> metal;
    check(d.dc->CreateRadialGradientBrush({{center_x - 3, center_y - 5}, {0, 0}, 17, 17},
                                          d.stops({{0, {1, 1, 1, 1}}, {0.55f, {0.72f, 0.74f, 0.78f, 1}}, {1, {0.34f, 0.36f, 0.42f, 1}}}, 1).Get(), &metal), "button");
    d.dc->FillEllipse({{center_x, center_y}, 12.5f, 12.5f}, metal.Get());
    text(label, {center_x - 20, center_y - 20, 40, 40}, {.size = 15, .color = {0.12f, 0.13f, 0.18f, 1}, .align = Align::Center});
}

void Canvas::key(std::string_view label, const Rect& box) {
    Impl& d = *impl_;
    const D2D1_ROUNDED_RECT shape{d2d(box), 5, 5};
    d.dc->FillRoundedRectangle(shape, d.linear({0, box.y}, {0, box.y + box.h}, {{0, {0.94f, 0.95f, 0.98f, 1}}, {1, {0.52f, 0.55f, 0.62f, 1}}}).Get());
    text(label, box, {.size = 14, .color = {0.12f, 0.13f, 0.18f, 1}, .align = Align::Center});
}

}  // namespace b2::menu
