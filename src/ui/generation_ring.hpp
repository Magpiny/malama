// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/generation_ring.hpp
// Purpose:     Animated progress ring widget (White -> Orange -> Green) for
//              visualizing LLM generation lifecycle
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-12-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstddef>
#include <cstdint>
#include <wx/panel.h>
#include <wx/timer.h>

namespace malama::ui {

enum class GenerationRingState : std::uint8_t {
    Idle,
    Preparing,
    Generating,
    Complete,
    Cancelled,
    Error
};

/**
 * @class GenerationRing
 * @brief Compact double-buffered progress ring transitioning White (connecting/TTFT)
 *        -> Orange (streaming tokens) -> solid Green (complete).
 */
class GenerationRing final : public wxPanel {
   public:
    explicit GenerationRing(wxWindow *parent_ptr);
    ~GenerationRing() override;

    GenerationRing(const GenerationRing &) = delete;
    auto operator=(const GenerationRing &) -> GenerationRing & = delete;
    GenerationRing(GenerationRing &&) noexcept = delete;
    auto operator=(GenerationRing &&) noexcept -> GenerationRing & = delete;

    void set_state(GenerationRingState state, std::size_t token_count = 0UZ) noexcept;

   private:
    void on_paint(wxPaintEvent &event) noexcept;
    void on_timer(wxTimerEvent &event) noexcept;

    GenerationRingState m_state{GenerationRingState::Idle};
    std::size_t m_token_count{0UZ};
    double m_angle_deg{0.0};
    wxTimer m_anim_timer;
};

}  // namespace malama::ui
