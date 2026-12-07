// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/chat_panel.hpp
// Purpose:     Fluent 2 per-message card chat workspace with 60 FPS streaming
// Author:      Wanjare S<samuelwanjare@protonmail.com>
// Created:     2026-07-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <wx/activityindicator.h>
#include <wx/button.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/textctrl.h>
#include <wx/timer.h>

#include "common/types.hpp"
#include "core/models.hpp"
#include "engine/storage/attachment_manager.hpp"
#include "engine/token/token_estimator.hpp"
#include "ui/error_banner.hpp"
#include "ui/message_card.hpp"
#include "ui/token_budget_bar.hpp"

class wxBoxSizer;

namespace malama::ui {

class FluentComposerPanel;
class FluentSendButton;

wxDECLARE_EXPORTED_EVENT(WXDLLIMPEXP_CORE, EVT_USER_PROMPT, wxCommandEvent);
wxDECLARE_EXPORTED_EVENT(WXDLLIMPEXP_CORE, EVT_CANCEL_GENERATION, wxCommandEvent);
wxDECLARE_EXPORTED_EVENT(WXDLLIMPEXP_CORE, EVT_TOGGLE_MESSAGE_STAR, wxCommandEvent);

class ChatPanel final : public wxPanel {
   public:
    explicit ChatPanel(wxWindow *parent_ptr);
    ~ChatPanel() override;

    ChatPanel(const ChatPanel &) = delete;
    auto operator=(const ChatPanel &) -> ChatPanel & = delete;
    ChatPanel(ChatPanel &&) noexcept = delete;
    auto operator=(ChatPanel &&) noexcept -> ChatPanel & = delete;

    void append_token(std::string_view token_segment) noexcept;
    void append_user_message(std::string_view display_message,
                             std::string_view persisted_message) noexcept;
    void finalize_assistant_response() noexcept;
    void load_history(const core::ChatSession &session) noexcept;
    void set_session_id(std::string_view session_id) noexcept;
    void set_session_parameters(const common::SessionParameters &params) noexcept;

    /// Applies Fluent 2 canvas background, text color, font family, and font size to all cards.
    void apply_appearance_settings() noexcept;

    /// Adjusts chat canvas font size by delta_pt (or resets to default if delta_pt == 0).
    void adjust_chat_font_size(int delta_pt) noexcept;

    /// Displays an inline error message in the chat error banner.
    void show_error(std::string_view message) noexcept;

    /// Moves keyboard focus to the prompt input box.
    void focus_prompt_input() noexcept;

    /// Returns true when the prompt text box currently has keyboard focus.
    [[nodiscard]] auto is_prompt_focused() const noexcept -> bool;

    /// Scrolls the chat message area vertically by delta_lines (negative = up, positive = down).
    void scroll_chat_by_lines(int delta_lines) noexcept;

    [[nodiscard]] auto get_active_response_stream() const noexcept -> std::string;
    [[nodiscard]] auto get_active_session() const noexcept -> const core::ChatSession &;

    void start_spinner() noexcept;
    void stop_spinner() noexcept;

   private:
    void setup_layout() noexcept;
    void bind_events() noexcept;
    void clear_message_cards() noexcept;
    auto add_message_card(core::MessageRole role, std::string message_id, std::string markdown,
                          bool is_starred) noexcept -> MessageCard *;
    void refresh_attachment_tray() noexcept;
    void update_token_budget_display() noexcept;

    [[nodiscard]] auto is_near_bottom() const noexcept -> bool;
    void scroll_to_bottom(bool force = false) noexcept;

    void on_render_timer(wxTimerEvent &event) noexcept;
    void on_scroll_resize(wxSizeEvent &event) noexcept;
    void on_send_action(wxCommandEvent &event) noexcept;
    void on_attach_action(wxCommandEvent &event) noexcept;
    void on_copy_action(wxCommandEvent &event) noexcept;
    void on_prompt_key_down(wxKeyEvent &event) noexcept;
    void on_spinner_mouse_down(wxMouseEvent &event) noexcept;
    void on_prompt_changed(wxCommandEvent &event) noexcept;
    void on_chat_mouse_wheel(wxMouseEvent &event) noexcept;

    wxScrolledWindow *m_chat_scroll_ptr{nullptr};
    wxBoxSizer *m_messages_sizer_ptr{nullptr};
    std::vector<MessageCard *> m_cards;
    MessageCard *m_active_assistant_card_ptr{nullptr};
    std::string m_active_assistant_msg_id;

    ErrorBanner *m_error_banner_ptr{nullptr};
    TokenBudgetBar *m_token_budget_bar{nullptr};
    wxBoxSizer *m_tray_sizer_ptr{nullptr};
    wxPanel *m_tray_container_ptr{nullptr};
    FluentComposerPanel *m_composer_ptr{nullptr};
    wxTextCtrl *m_prompt_input_ptr{nullptr};
    wxButton *m_attach_button_ptr{nullptr};
    FluentSendButton *m_send_button_ptr{nullptr};
    wxButton *m_copy_button_ptr{nullptr};
    wxActivityIndicator *m_spinner_ptr{nullptr};

    wxTimer m_render_timer;
    bool m_render_dirty{false};
    std::size_t m_budget_tick_counter{0UZ};

    std::string m_active_response_stream;
    std::string m_last_llm_response;

    engine::token::TokenEstimator m_token_estimator;
    std::size_t m_cached_history_tokens{0UZ};
    core::ChatSession m_active_session;

    std::unique_ptr<engine::storage::AttachmentManager> m_attachment_engine;
};

}  // namespace malama::ui
