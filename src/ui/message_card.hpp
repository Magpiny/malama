// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/message_card.hpp
// Purpose:     Fluent 2 rounded per-message bubble card (right=User, left=LLM)
//              with native copy/bookmark actions and auto-sizing HTML body
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-12-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <wx/button.h>
#include <wx/html/htmlwin.h>
#include <wx/panel.h>
#include <wx/stattext.h>

#include "config/config_manager.hpp"
#include "core/models.hpp"
#include "engine/markdown/pipeline.hpp"

namespace malama::ui {

class RoundedBubblePanel;

/**
 * @class MessageCard
 * @brief Self-contained Fluent 2 chat turn row:
 *        - User messages render in a right-aligned accent-tinted rounded bubble.
 *        - Assistant responses render in a left-aligned elevated surface card.
 *        - System notices render in a centered neutral pill card.
 */
class MessageCard final : public wxPanel {
   public:
    explicit MessageCard(wxWindow *parent_ptr, core::MessageRole role, std::string message_id,
                         std::string initial_markdown, bool is_starred,
                         const config::AppearanceConfig &theme, int viewport_width,
                         std::function<void(const std::string &)> on_toggle_star = {},
                         std::function<void(int)> on_zoom_delta = {},
                         std::function<void(wxMouseEvent &)> on_wheel_forward = {});

    ~MessageCard() override = default;

    MessageCard(const MessageCard &) = delete;
    auto operator=(const MessageCard &) -> MessageCard & = delete;
    MessageCard(MessageCard &&) noexcept = delete;
    auto operator=(MessageCard &&) noexcept -> MessageCard & = delete;

    /// Updates card markdown content (called at 30 Hz for the active streaming card only).
    void set_markdown(std::string_view markdown, bool is_streaming) noexcept;

    /// Re-applies Fluent 2 colors, chat font size/family, and re-renders HTML.
    void apply_theme(const config::AppearanceConfig &theme) noexcept;

    /// Recomputes bubble width and HTML height when the chat viewport resizes.
    void update_viewport_width(int viewport_width) noexcept;

    [[nodiscard]] auto get_message_id() const noexcept -> const std::string & {
        return m_message_id;
    }

   private:
    void setup_layout() noexcept;
    void render_body(bool is_streaming) noexcept;
    void sync_html_height() noexcept;
    [[nodiscard]] auto compute_bubble_width(int viewport_width) const noexcept -> int;

    void on_copy_message(wxCommandEvent &event) noexcept;
    void on_toggle_star_clicked(wxCommandEvent &event) noexcept;
    void on_link_clicked(wxHtmlLinkEvent &event) noexcept;
    void on_html_mouse_wheel(wxMouseEvent &event) noexcept;

    void handle_code_copy(std::string_view id_str) noexcept;
    void handle_code_download(std::string_view id_str) noexcept;
    [[nodiscard]] auto lookup_code_block(std::string_view id_str) const noexcept
        -> const std::string *;

    core::MessageRole m_role{core::MessageRole::Assistant};
    std::string m_message_id;
    std::string m_raw_markdown;
    bool m_is_starred{false};
    int m_viewport_width{760};

    config::AppearanceConfig m_theme;
    engine::markdown::Pipeline m_pipeline;
    std::vector<std::string> m_code_blocks;

    RoundedBubblePanel *m_bubble_ptr{nullptr};
    wxStaticText *m_role_label_ptr{nullptr};
    wxButton *m_copy_btn_ptr{nullptr};
    wxButton *m_star_btn_ptr{nullptr};
    wxHtmlWindow *m_html_view_ptr{nullptr};

    std::function<void(const std::string &)> m_on_toggle_star;
    std::function<void(int)> m_on_zoom_delta;
    std::function<void(wxMouseEvent &)> m_on_wheel_forward;
};

}  // namespace malama::ui
