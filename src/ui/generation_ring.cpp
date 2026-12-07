// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/generation_ring.cpp
// Purpose:     Double-buffered Cairo/wxGraphicsContext ring renderer
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-12-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/generation_ring.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>

namespace malama::ui {

namespace {

constexpr int ring_widget_size = 24;
constexpr int anim_interval_ms = 50;  // 20 Hz smooth ring animation
constexpr double deg_to_rad = std::numbers::pi / 180.0;
constexpr double orange_ramp_tokens = 60.0;

[[nodiscard]] auto lerp_channel(unsigned char a, unsigned char b, double t) noexcept
    -> unsigned char {
    const double clamped = std::clamp(t, 0.0, 1.0);
    return static_cast<unsigned char>(std::lround(static_cast<double>(a) +
                                                  (static_cast<double>(b) - static_cast<double>(a)) *
                                                      clamped));
}

[[nodiscard]] auto interpolate_color(const wxColour &from, const wxColour &to, double t) noexcept
    -> wxColour {
    return wxColour(lerp_channel(from.Red(), to.Red(), t),
                    lerp_channel(from.Green(), to.Green(), t),
                    lerp_channel(from.Blue(), to.Blue(), t));
}

}  // namespace

GenerationRing::GenerationRing(wxWindow *parent_ptr)
    : wxPanel(parent_ptr, wxID_ANY, wxDefaultPosition, wxSize(ring_widget_size, ring_widget_size),
              wxBORDER_NONE),
      m_anim_timer(this) {
    SetMinSize(wxSize(ring_widget_size, ring_widget_size));
    SetMaxSize(wxSize(ring_widget_size, ring_widget_size));
    SetBackgroundStyle(wxBG_STYLE_PAINT);

    Bind(wxEVT_PAINT, &GenerationRing::on_paint, this);
    Bind(wxEVT_TIMER, &GenerationRing::on_timer, this);
}

GenerationRing::~GenerationRing() {
    if (m_anim_timer.IsRunning()) {
        m_anim_timer.Stop();
    }
}

void GenerationRing::set_state(GenerationRingState state, std::size_t token_count) noexcept {
    m_state = state;
    m_token_count = token_count;

    const bool should_animate =
        (m_state == GenerationRingState::Preparing || m_state == GenerationRingState::Generating);
    if (should_animate) {
        if (!m_anim_timer.IsRunning()) {
            m_anim_timer.Start(anim_interval_ms);
        }
    } else if (m_anim_timer.IsRunning()) {
        m_anim_timer.Stop();
    }

    Refresh(false);
}

void GenerationRing::on_timer(wxTimerEvent &WXUNUSED(event)) noexcept {
    const double step = (m_state == GenerationRingState::Generating) ? 14.0 : 9.0;
    m_angle_deg = std::fmod(m_angle_deg + step, 360.0);
    Refresh(false);
}

void GenerationRing::on_paint(wxPaintEvent &WXUNUSED(event)) noexcept {
    wxAutoBufferedPaintDC dc(this);
    const wxColour bg = (GetParent() != nullptr) ? GetParent()->GetBackgroundColour()
                                                 : wxColour("#282c34");
    dc.SetBackground(wxBrush(bg));
    dc.Clear();

    const wxSize sz = GetClientSize();
    if (sz.GetWidth() <= 4 || sz.GetHeight() <= 4) {
        return;
    }

    auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::Create(dc));
    if (gc == nullptr) {
        return;
    }

    const double cx = static_cast<double>(sz.GetWidth()) / 2.0;
    const double cy = static_cast<double>(sz.GetHeight()) / 2.0;
    const double radius = (std::min(cx, cy)) - 3.0;
    constexpr double stroke_width = 2.6;

    // Background subtle ring track
    wxGraphicsPath track_path = gc->CreatePath();
    track_path.AddCircle(cx, cy, radius);
    gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(wxColour("#3A3F4B"), stroke_width)));
    gc->StrokePath(track_path);

    if (m_state == GenerationRingState::Idle) {
        return;
    }

    const wxColour color_white("#F5F5F7");
    const wxColour color_orange("#FB8C00");
    const wxColour color_green("#4CAF50");
    const wxColour color_amber("#FFB300");
    const wxColour color_red("#E53935");

    if (m_state == GenerationRingState::Preparing || m_state == GenerationRingState::Generating) {
        const double blend = (m_state == GenerationRingState::Preparing)
                                 ? 0.0
                                 : std::min(1.0, static_cast<double>(m_token_count) /
                                                     orange_ramp_tokens);
        const wxColour active_color = interpolate_color(color_white, color_orange, blend);
        const double sweep_deg = (m_state == GenerationRingState::Preparing)
                                     ? 100.0
                                     : (130.0 + 140.0 * blend);

        const double start_rad = (m_angle_deg - 90.0) * deg_to_rad;
        const double end_rad = (m_angle_deg - 90.0 + sweep_deg) * deg_to_rad;

        wxGraphicsPath arc_path = gc->CreatePath();
        arc_path.AddArc(cx, cy, radius, start_rad, end_rad, true);
        gc->SetPen(gc->CreatePen(
            wxGraphicsPenInfo(active_color, stroke_width).Cap(wxCAP_ROUND)));
        gc->StrokePath(arc_path);
        return;
    }

    // Complete / Cancelled / Error: full 360-degree ring
    wxColour solid_color = color_green;
    if (m_state == GenerationRingState::Cancelled) {
        solid_color = color_amber;
    } else if (m_state == GenerationRingState::Error) {
        solid_color = color_red;
    }

    wxGraphicsPath full_ring = gc->CreatePath();
    full_ring.AddCircle(cx, cy, radius);
    gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(solid_color, stroke_width)));
    gc->StrokePath(full_ring);

    if (m_state == GenerationRingState::Complete) {
        // Subtle green checkmark inside completed ring
        wxGraphicsPath check = gc->CreatePath();
        check.MoveToPoint(cx - radius * 0.42, cy + radius * 0.02);
        check.AddLineToPoint(cx - radius * 0.10, cy + radius * 0.36);
        check.AddLineToPoint(cx + radius * 0.46, cy - radius * 0.30);
        gc->SetPen(gc->CreatePen(
            wxGraphicsPenInfo(color_green, 2.0).Cap(wxCAP_ROUND).Join(wxJOIN_ROUND)));
        gc->StrokePath(check);
    }
}

}  // namespace malama::ui
