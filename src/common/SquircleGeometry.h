#pragma once

#include <d2d1.h>
#include <wrl/client.h>

#include <algorithm>

namespace nsm {

// Builds a continuous G2 Apple-style squircle (superellipse) path geometry for Direct2D.
inline bool CreateSquircleGeometry(
    ID2D1Factory* factory,
    const D2D1_RECT_F& r,
    float radiusDip,
    Microsoft::WRL::ComPtr<ID2D1PathGeometry>& outGeo) {

    if (!factory) return false;
    const float w = r.right - r.left;
    const float h = r.bottom - r.top;
    if (w <= 0.0f || h <= 0.0f || radiusDip <= 0.5f) return false;

    const float maxHalf = std::min(w, h) * 0.5f;
    // Continuous squircle extends the corner shoulder slightly beyond a circular arc
    // and ramps curvature smoothly with cubic Bezier handles (cp = 0.32 * shoulder).
    const float s = std::min(radiusDip * 1.32f, maxHalf);
    const float cp = s * 0.32f;

    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(geo.GetAddressOf())) || !geo) return false;

    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.GetAddressOf())) || !sink) return false;

    const float L = r.left;
    const float T = r.top;
    const float R = r.right;
    const float B = r.bottom;

    sink->BeginFigure(D2D1::Point2F(L + s, T), D2D1_FIGURE_BEGIN_FILLED);
    // Top edge -> Top-right squircle corner
    sink->AddLine(D2D1::Point2F(R - s, T));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(R - cp, T),
        D2D1::Point2F(R, T + cp),
        D2D1::Point2F(R, T + s)));
    // Right edge -> Bottom-right squircle corner
    sink->AddLine(D2D1::Point2F(R, B - s));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(R, B - cp),
        D2D1::Point2F(R - cp, B),
        D2D1::Point2F(R - s, B)));
    // Bottom edge -> Bottom-left squircle corner
    sink->AddLine(D2D1::Point2F(L + s, B));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(L + cp, B),
        D2D1::Point2F(L, B - cp),
        D2D1::Point2F(L, B - s)));
    // Left edge -> Top-left squircle corner
    sink->AddLine(D2D1::Point2F(L, T + s));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(L, T + cp),
        D2D1::Point2F(L + cp, T),
        D2D1::Point2F(L + s, T)));

    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return false;

    outGeo = std::move(geo);
    return true;
}

inline void FillAndStrokeWidgetShape(
    ID2D1RenderTarget* rt,
    ID2D1Factory* factory,
    const D2D1_RECT_F& r,
    float radiusDip,
    bool squircle,
    ID2D1SolidColorBrush* br,
    const D2D1_COLOR_F& fillCol,
    const D2D1_COLOR_F& strokeCol,
    float strokeWidth = 1.0f) {

    if (!rt || !br) return;
    if (squircle) {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
        if (CreateSquircleGeometry(factory, r, radiusDip, geo)) {
            br->SetColor(fillCol);
            rt->FillGeometry(geo.Get(), br);
            if (strokeWidth > 0.0f && strokeCol.a > 0.0f) {
                br->SetColor(strokeCol);
                rt->DrawGeometry(geo.Get(), br, strokeWidth);
            }
            return;
        }
    }
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radiusDip, radiusDip);
    br->SetColor(fillCol);
    rt->FillRoundedRectangle(rr, br);
    if (strokeWidth > 0.0f && strokeCol.a > 0.0f) {
        br->SetColor(strokeCol);
        rt->DrawRoundedRectangle(rr, br, strokeWidth);
    }
}

} // namespace nsm
