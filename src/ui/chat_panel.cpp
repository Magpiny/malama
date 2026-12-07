// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/chat_panel.cpp
// Purpose:     Fluent 2 per-message card chat canvas with 60 FPS streaming,
//              smart auto-scroll, and rounded input composer
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-07-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/chat_panel.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <wx/activityindicator.h>
#include <wx/anybutton.h>
#include <wx/arrstr.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/gdicmn.h>
#include <wx/graphics.h>
#include <wx/notifmsg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "common/constants.hpp"
#include "config/config_manager.hpp"
#include "engine/storage/history_manager.hpp"
#include "network/base64.hpp"

namespace malama::ui {

wxDEFINE_EVENT(EVT_USER_PROMPT, wxCommandEvent);
wxDEFINE_EVENT(EVT_CANCEL_GENERATION, wxCommandEvent);
wxDEFINE_EVENT(EVT_TOGGLE_MESSAGE_STAR, wxCommandEvent);

namespace {

constexpr int input_control_box_height = 56;
constexpr int main_layout_spacing = 10;
constexpr int tray_layout_spacing = 4;
constexpr int control_element_padding = 6;
constexpr int stream_render_interval_ms = 33;  // ~30 Hz smooth streaming repaint
constexpr int scroll_unit_px = 16;
constexpr int min_chat_font_pt = 8;
constexpr int max_chat_font_pt = 40;

[[nodiscard]] auto to_wx(std::string_view sv) -> wxString {
    return wxString::FromUTF8(sv.data(), sv.size());
}

}  // namespace

/// Fluent 2 rounded input composer container with subtle accent focus ring.
class FluentComposerPanel final : public wxPanel {
   public:
    explicit FluentComposerPanel(wxWindow *parent_ptr)
        : wxPanel(parent_ptr, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE),
          m_canvas_bg(to_wx(constants::chatpanel_bg_color)),
          m_surface_bg(to_wx(constants::chatinput_bg_color)),
          m_border_col(to_wx(constants::fluent_card_border)),
          m_focus_border(to_wx(constants::fluent_accent_blue)) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(m_surface_bg);
        Bind(wxEVT_PAINT, &FluentComposerPanel::on_paint, this);
    }

    void set_colors(const wxColour &canvas_bg, const wxColour &surface_bg) noexcept {
        m_canvas_bg = canvas_bg;
        m_surface_bg = surface_bg;
        SetBackgroundColour(m_surface_bg);
        Refresh(false);
    }

    void set_focused(bool focused) noexcept {
        if (m_is_focused != focused) {
            m_is_focused = focused;
            Refresh(false);
        }
    }

   private:
    void on_paint(wxPaintEvent &WXUNUSED(event)) noexcept {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(m_canvas_bg));
        dc.Clear();

        const wxSize sz = GetClientSize();
        if (sz.GetWidth() <= 4 || sz.GetHeight() <= 4) {
            return;
        }
        auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::Create(dc));
        if (gc == nullptr) {
            return;
        }

        const double w = static_cast<double>(sz.GetWidth()) - 2.0;
        const double h = static_cast<double>(sz.GetHeight()) - 2.0;
        gc->SetBrush(wxBrush(m_surface_bg));
        gc->SetPen(gc->CreatePen(
            wxGraphicsPenInfo(m_is_focused ? m_focus_border : m_border_col,
                              m_is_focused ? 1.5 : 1.0)));
        gc->DrawRoundedRectangle(1.0, 1.0, w, h, 12.0);
    }

    wxColour m_canvas_bg;
    wxColour m_surface_bg;
    wxColour m_border_col;
    wxColour m_focus_border;
    bool m_is_focused{false};
};

/// Slightly rounded Fluent 2 accent Send button with smooth hover and press feedback.
class FluentSendButton final : public wxPanel {
   public:
    explicit FluentSendButton(wxWindow *parent_ptr, std::function<void()> on_click)
        : wxPanel(parent_ptr, wxID_ANY, wxDefaultPosition, wxSize(84, 34), wxBORDER_NONE),
          m_parent_bg(to_wx(constants::chatinput_bg_color)),
          m_fill_normal(to_wx(constants::fluent_accent_fill)),
          m_fill_hover(to_wx(constants::fluent_accent_hover)),
          m_fill_press(to_wx(constants::fluent_accent_press)),
          m_on_click(std::move(on_click)) {
        SetMinSize(wxSize(84, 34));
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_HAND));
        SetToolTip("Send prompt to local LLM");

        Bind(wxEVT_PAINT, &FluentSendButton::on_paint, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent &evt) {
            m_hovered = true;
            Refresh(false);
            evt.Skip();
        });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &evt) {
            m_hovered = false;
            m_pressed = false;
            Refresh(false);
            evt.Skip();
        });
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &evt) {
            m_pressed = true;
            Refresh(false);
            evt.Skip();
        });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &evt) {
            const bool fire = m_pressed && m_hovered;
            m_pressed = false;
            Refresh(false);
            if (fire && m_on_click) {
                m_on_click();
            }
            evt.Skip();
        });
    }

    void set_parent_bg(const wxColour &bg) noexcept {
        m_parent_bg = bg;
        Refresh(false);
    }

   private:
    void on_paint(wxPaintEvent &WXUNUSED(event)) noexcept {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(m_parent_bg));
        dc.Clear();

        const wxSize sz = GetClientSize();
        if (sz.GetWidth() <= 4 || sz.GetHeight() <= 4) {
            return;
        }
        auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::Create(dc));
        if (gc == nullptr) {
            return;
        }

        const wxColour fill = m_pressed   ? m_fill_press
                              : m_hovered ? m_fill_hover
                                          : m_fill_normal;
        gc->SetBrush(wxBrush(fill));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(0.5, 0.5, static_cast<double>(sz.GetWidth()) - 1.0,
                                 static_cast<double>(sz.GetHeight()) - 1.0, 8.0);

        wxFont f = GetFont();
        f.MakeBold();
        dc.SetFont(f);
        dc.SetTextForeground(wxColour("#F3F3F3"));
        const wxString label = wxString::FromUTF8("Send ➤");
        const wxSize tsz = dc.GetTextExtent(label);
        dc.DrawText(label, (sz.GetWidth() - tsz.GetWidth()) / 2,
                    (sz.GetHeight() - tsz.GetHeight()) / 2);
    }

    wxColour m_parent_bg;
    wxColour m_fill_normal;
    wxColour m_fill_hover;
    wxColour m_fill_press;
    bool m_hovered{false};
    bool m_pressed{false};
    std::function<void()> m_on_click;
};

ChatPanel::ChatPanel(wxWindow *parent_ptr)
    : wxPanel(parent_ptr, wxID_ANY),
      m_render_timer(this),
      m_attachment_engine(std::make_unique<engine::storage::AttachmentManager>()) {
    SetBackgroundColour(wxColour(to_wx(constants::chatpanel_bg_color)));
    setup_layout();
    bind_events();
    apply_appearance_settings();

    // Show clean Fluent 2 welcome notice on empty startup
    add_message_card(core::MessageRole::System, "",
                     std::format("**Malama v{}** ready. Your conversations stay 100% local.",
                                 constants::app_version),
                     false);
}

ChatPanel::~ChatPanel() {
    if (m_render_timer.IsRunning()) {
        m_render_timer.Stop();
    }
}

void ChatPanel::setup_layout() noexcept {
    auto *main_sizer = new (std::nothrow) wxBoxSizer(wxVERTICAL);
    m_chat_scroll_ptr = new (std::nothrow)
        wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxBORDER_NONE);
    m_messages_sizer_ptr = new (std::nothrow) wxBoxSizer(wxVERTICAL);

    m_error_banner_ptr = new (std::nothrow) ErrorBanner(this);
    m_token_budget_bar = new (std::nothrow) TokenBudgetBar(this);

    m_tray_container_ptr = new (std::nothrow) wxPanel(this, wxID_ANY);
    m_tray_sizer_ptr = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);
    if (m_tray_container_ptr != nullptr && m_tray_sizer_ptr != nullptr) {
        m_tray_container_ptr->SetSizer(m_tray_sizer_ptr);
        m_tray_container_ptr->SetBackgroundColour(wxColour(to_wx(constants::appwindow_bg_color)));
        m_tray_container_ptr->Hide();
    }

    m_composer_ptr = new (std::nothrow) FluentComposerPanel(this);
    auto *input_control_sizer = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);

    if (main_sizer == nullptr || m_chat_scroll_ptr == nullptr || m_messages_sizer_ptr == nullptr ||
        m_error_banner_ptr == nullptr || m_token_budget_bar == nullptr ||
        m_tray_container_ptr == nullptr || m_composer_ptr == nullptr ||
        input_control_sizer == nullptr) [[unlikely]] {
        delete main_sizer;
        delete m_messages_sizer_ptr;
        delete input_control_sizer;
        return;
    }

    m_chat_scroll_ptr->SetScrollRate(0, scroll_unit_px);
    m_chat_scroll_ptr->SetBackgroundColour(wxColour(to_wx(constants::chatpanel_bg_color)));
    m_chat_scroll_ptr->SetSizer(m_messages_sizer_ptr);

    m_attach_button_ptr = new (std::nothrow)
        wxButton(m_composer_ptr, wxID_ANY, wxString::FromUTF8("📎"), wxDefaultPosition,
                 wxSize(34, 34), wxBU_EXACTFIT | wxBORDER_NONE);
    m_prompt_input_ptr = new (std::nothrow) wxTextCtrl(
        m_composer_ptr, wxID_ANY, "", wxDefaultPosition, wxSize(-1, input_control_box_height),
        wxTE_MULTILINE | wxTE_PROCESS_ENTER | wxBORDER_NONE);
    m_spinner_ptr = new (std::nothrow) wxActivityIndicator(m_composer_ptr, wxID_ANY);
    m_copy_button_ptr = new (std::nothrow)
        wxButton(m_composer_ptr, wxID_ANY, wxString::FromUTF8("📋"), wxDefaultPosition,
                 wxSize(34, 34), wxBU_EXACTFIT | wxBORDER_NONE);
    m_send_button_ptr = new (std::nothrow) FluentSendButton(m_composer_ptr, [this]() {
        wxCommandEvent dummy;
        on_send_action(dummy);
    });

    if (m_attach_button_ptr == nullptr || m_prompt_input_ptr == nullptr ||
        m_spinner_ptr == nullptr || m_copy_button_ptr == nullptr || m_send_button_ptr == nullptr)
        [[unlikely]] {
        return;
    }

    m_prompt_input_ptr->SetHint("Ask Malama anything... (Enter to send, Shift+Enter for newline)");
    m_attach_button_ptr->SetToolTip("Attach files or images to prompt context");
    m_attach_button_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    m_spinner_ptr->SetToolTip("Click (or press Esc) to stop generation");
    m_spinner_ptr->SetCursor(wxCursor(wxCURSOR_HAND));
    m_spinner_ptr->Hide();

    m_copy_button_ptr->SetToolTip("Copy last response to clipboard");
    m_copy_button_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    input_control_sizer->Add(m_attach_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 6);
    input_control_sizer->Add(m_prompt_input_ptr, 1, wxEXPAND | wxTOP | wxBOTTOM, 8);
    input_control_sizer->Add(m_spinner_ptr, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 4);
    input_control_sizer->Add(m_copy_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 4);
    input_control_sizer->Add(m_send_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 8);
    m_composer_ptr->SetSizer(input_control_sizer);

    main_sizer->Add(m_chat_scroll_ptr, 1, wxEXPAND);
    main_sizer->Add(m_error_banner_ptr, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, main_layout_spacing);
    main_sizer->Add(m_token_budget_bar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, main_layout_spacing);
    main_sizer->Add(m_tray_container_ptr, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP,
                    tray_layout_spacing);
    main_sizer->Add(m_composer_ptr, 0, wxEXPAND | wxALL, main_layout_spacing);

    SetSizer(main_sizer);
}

auto ChatPanel::get_active_session() const noexcept -> const core::ChatSession & {
    return m_active_session;
}

void ChatPanel::set_session_id(std::string_view session_id) noexcept {
    m_active_session.m_metadata.m_session_id = std::string(session_id);
}

void ChatPanel::set_session_parameters(const common::SessionParameters &params) noexcept {
    m_active_session.m_metadata.m_parameters = params;
    update_token_budget_display();
}

void ChatPanel::show_error(std::string_view message) noexcept {
    if (m_error_banner_ptr != nullptr) {
        m_error_banner_ptr->ShowAlert(message, BannerState::ERROR);
    }
}

void ChatPanel::focus_prompt_input() noexcept {
    if (m_prompt_input_ptr != nullptr) {
        m_prompt_input_ptr->SetFocus();
    }
}

auto ChatPanel::is_prompt_focused() const noexcept -> bool {
    return (m_prompt_input_ptr != nullptr) && (wxWindow::FindFocus() == m_prompt_input_ptr);
}

void ChatPanel::scroll_chat_by_lines(int delta_lines) noexcept {
    if (m_chat_scroll_ptr == nullptr) {
        return;
    }
    int vx = 0;
    int vy = 0;
    m_chat_scroll_ptr->GetViewStart(&vx, &vy);
    const int virt_h = m_chat_scroll_ptr->GetVirtualSize().GetHeight();
    const int client_h = m_chat_scroll_ptr->GetClientSize().GetHeight();
    const int max_y = std::max(0, (virt_h - client_h + scroll_unit_px) / scroll_unit_px);
    const int next_y = std::clamp(vy + delta_lines, 0, max_y);
    m_chat_scroll_ptr->Scroll(vx, next_y);
}

void ChatPanel::clear_message_cards() noexcept {
    m_active_assistant_card_ptr = nullptr;
    m_active_assistant_msg_id.clear();
    m_cards.clear();
    if (m_messages_sizer_ptr != nullptr) {
        m_messages_sizer_ptr->Clear(true);
    }
}

auto ChatPanel::add_message_card(core::MessageRole role, std::string message_id,
                                 std::string markdown, bool is_starred) noexcept -> MessageCard * {
    if (m_chat_scroll_ptr == nullptr || m_messages_sizer_ptr == nullptr) {
        return nullptr;
    }

    const auto theme = config::ConfigManager::get_instance().get_config().m_appearance;
    const int vp_w = std::max(420, m_chat_scroll_ptr->GetClientSize().GetWidth());

    auto *card = new (std::nothrow) MessageCard(
        m_chat_scroll_ptr, role, std::move(message_id), std::move(markdown), is_starred, theme,
        vp_w,
        [this](const std::string &msg_id) {
            wxCommandEvent star_evt(EVT_TOGGLE_MESSAGE_STAR, GetId());
            star_evt.SetString(wxString::FromUTF8(msg_id));
            star_evt.SetEventObject(this);
            wxPostEvent(this, star_evt);
        },
        [this](int delta) { adjust_chat_font_size(delta); },
        [this](wxMouseEvent &evt) { on_chat_mouse_wheel(evt); });

    if (card == nullptr) [[unlikely]] {
        return nullptr;
    }

    m_messages_sizer_ptr->Add(card, 0, wxEXPAND);
    m_cards.push_back(card);
    m_chat_scroll_ptr->FitInside();
    return card;
}

void ChatPanel::apply_appearance_settings() noexcept {
    const auto theme = config::ConfigManager::get_instance().get_config().m_appearance;
    const wxColour canvas_bg(wxString::FromUTF8(theme.m_chat_bg));
    const wxColour surface_bg(wxString::FromUTF8(theme.m_surface_color));
    const wxColour primary_fg(wxString::FromUTF8(theme.m_text_primary));

    SetBackgroundColour(canvas_bg);
    if (m_chat_scroll_ptr != nullptr) {
        m_chat_scroll_ptr->SetBackgroundColour(canvas_bg);
        m_chat_scroll_ptr->Freeze();
        for (auto *card : m_cards) {
            if (card != nullptr) {
                card->apply_theme(theme);
            }
        }
        m_chat_scroll_ptr->FitInside();
        m_chat_scroll_ptr->Thaw();
        m_chat_scroll_ptr->Refresh(false);
    }

    if (m_composer_ptr != nullptr) {
        m_composer_ptr->set_colors(canvas_bg, surface_bg);
    }
    if (m_prompt_input_ptr != nullptr) {
        m_prompt_input_ptr->SetBackgroundColour(surface_bg);
        m_prompt_input_ptr->SetForegroundColour(primary_fg);
    }
    if (m_attach_button_ptr != nullptr) {
        m_attach_button_ptr->SetBackgroundColour(surface_bg);
        m_attach_button_ptr->SetForegroundColour(primary_fg);
    }
    if (m_copy_button_ptr != nullptr) {
        m_copy_button_ptr->SetBackgroundColour(surface_bg);
        m_copy_button_ptr->SetForegroundColour(primary_fg);
    }
    if (m_send_button_ptr != nullptr) {
        m_send_button_ptr->set_parent_bg(surface_bg);
    }

    Layout();
    Refresh(false);
}

void ChatPanel::adjust_chat_font_size(int delta_pt) noexcept {
    auto &confmgr = config::ConfigManager::get_instance();
    auto cfg = confmgr.get_config();
    if (delta_pt == 0) {
        cfg.m_appearance.m_chat_font_size = constants::default_font_size;
    } else {
        cfg.m_appearance.m_chat_font_size = std::clamp(
            cfg.m_appearance.m_chat_font_size + delta_pt, min_chat_font_pt, max_chat_font_pt);
    }
    confmgr.update_config(cfg);
    apply_appearance_settings();
}

void ChatPanel::update_token_budget_display() noexcept {
    if (m_token_budget_bar == nullptr) {
        return;
    }

    const std::string current_prompt =
        (m_prompt_input_ptr != nullptr)
            ? m_prompt_input_ptr->GetValue().ToStdString(wxConvUTF8)
            : std::string{};

    std::size_t estimated_tokens = m_cached_history_tokens;
    estimated_tokens += m_token_estimator.estimate_text_tokens(current_prompt);

    if (m_attachment_engine != nullptr) {
        for (const auto &att : m_attachment_engine->GetPendingAttachments()) {
            estimated_tokens += att.m_estimated_tokens;
        }
    }

    const auto &sys_prompt = m_active_session.m_metadata.m_parameters.m_system_prompt;
    if (!sys_prompt.empty()) {
        estimated_tokens += m_token_estimator.estimate_text_tokens(sys_prompt);
    }

    if (!m_active_response_stream.empty()) {
        estimated_tokens += m_token_estimator.estimate_text_tokens(m_active_response_stream);
    }

    std::size_t num_ctx_limit = m_active_session.m_metadata.m_parameters.m_num_ctx;
    if (num_ctx_limit == 0UZ) {
        num_ctx_limit = constants::default_context_window_limit;
    }

    m_token_budget_bar->UpdateUsage(estimated_tokens, num_ctx_limit);

    if (m_error_banner_ptr != nullptr) {
        if (estimated_tokens >= num_ctx_limit) {
            m_error_banner_ptr->ShowAlert(
                std::format(
                    "Context Budget Limit: Token payload (~{}) exceeds active num_ctx ({}).",
                    estimated_tokens, num_ctx_limit),
                BannerState::WARNING);
        } else {
            m_error_banner_ptr->HideAlert();
        }
    }
}

auto ChatPanel::is_near_bottom() const noexcept -> bool {
    if (m_chat_scroll_ptr == nullptr) {
        return true;
    }
    int view_x = 0;
    int view_y = 0;
    m_chat_scroll_ptr->GetViewStart(&view_x, &view_y);
    const int client_h = m_chat_scroll_ptr->GetClientSize().GetHeight();
    const int virt_h = m_chat_scroll_ptr->GetVirtualSize().GetHeight();
    const int scroll_px = view_y * scroll_unit_px;
    return (scroll_px + client_h + 64) >= virt_h;
}

void ChatPanel::scroll_to_bottom(bool force) noexcept {
    if (m_chat_scroll_ptr == nullptr) {
        return;
    }
    if (!force && !is_near_bottom()) {
        return;
    }
    const int virt_h = m_chat_scroll_ptr->GetVirtualSize().GetHeight();
    const int client_h = m_chat_scroll_ptr->GetClientSize().GetHeight();
    const int max_y = std::max(0, (virt_h - client_h + scroll_unit_px) / scroll_unit_px);
    m_chat_scroll_ptr->Scroll(0, max_y);
}

void ChatPanel::append_token(std::string_view token_segment) noexcept {
    if (token_segment.empty()) {
        return;
    }
    m_active_response_stream.append(token_segment.data(), token_segment.size());
    m_render_dirty = true;
    if (!m_render_timer.IsRunning()) {
        m_render_timer.Start(stream_render_interval_ms);
    }
}

void ChatPanel::on_render_timer(wxTimerEvent &WXUNUSED(event)) noexcept {
    if (!m_render_dirty) {
        m_render_timer.Stop();
        return;
    }
    m_render_dirty = false;

    const bool stick_to_bottom = is_near_bottom();
    if (m_active_assistant_card_ptr == nullptr) {
        m_active_assistant_msg_id = engine::storage::HistoryManager::GenerateUuidString();
        m_active_assistant_card_ptr = add_message_card(
            core::MessageRole::Assistant, m_active_assistant_msg_id, m_active_response_stream,
            false);
    } else {
        // ONLY the active streaming card updates — older cards are never touched!
        m_active_assistant_card_ptr->set_markdown(m_active_response_stream, true);
        if (m_chat_scroll_ptr != nullptr) {
            m_chat_scroll_ptr->FitInside();
        }
    }

    if (stick_to_bottom) {
        scroll_to_bottom(true);
    }

    ++m_budget_tick_counter;
    if ((m_budget_tick_counter % 6UZ) == 0UZ) {
        update_token_budget_display();
    }
}

void ChatPanel::finalize_assistant_response() noexcept {
    if (m_render_timer.IsRunning()) {
        m_render_timer.Stop();
    }
    m_render_dirty = false;

    const bool stick_to_bottom = is_near_bottom();

    if (!m_active_response_stream.empty()) {
        m_last_llm_response = m_active_response_stream;

        if (m_active_assistant_msg_id.empty()) {
            m_active_assistant_msg_id = engine::storage::HistoryManager::GenerateUuidString();
        }

        core::Message assistant_msg{
            .m_id = m_active_assistant_msg_id,
            .m_role = core::MessageRole::Assistant,
            .m_content = m_active_response_stream,
            .m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch(),
            .m_is_starred = false};

        m_cached_history_tokens +=
            m_token_estimator.estimate_text_tokens(assistant_msg.m_content) + 4UZ;
        m_active_session.m_messages.push_back(std::move(assistant_msg));

        if (m_active_assistant_card_ptr == nullptr) {
            m_active_assistant_card_ptr = add_message_card(
                core::MessageRole::Assistant, m_active_assistant_msg_id, m_active_response_stream,
                false);
        } else {
            // Final pass enables full syntax highlighting & fragment caching on completed turn
            m_active_assistant_card_ptr->set_markdown(m_active_response_stream, false);
        }

        m_active_response_stream.clear();
        m_active_assistant_card_ptr = nullptr;
        m_active_assistant_msg_id.clear();

        if (m_chat_scroll_ptr != nullptr) {
            m_chat_scroll_ptr->FitInside();
        }
        if (stick_to_bottom) {
            scroll_to_bottom(true);
        }
    } else if (m_active_assistant_card_ptr != nullptr) {
        // Remove empty placeholder card if stream errored before any token arrived
        if (m_messages_sizer_ptr != nullptr) {
            m_messages_sizer_ptr->Detach(m_active_assistant_card_ptr);
        }
        std::erase(m_cards, m_active_assistant_card_ptr);
        m_active_assistant_card_ptr->Destroy();
        m_active_assistant_card_ptr = nullptr;
        m_active_assistant_msg_id.clear();
        if (m_chat_scroll_ptr != nullptr) {
            m_chat_scroll_ptr->FitInside();
        }
    }

    update_token_budget_display();
}

void ChatPanel::append_user_message(std::string_view display_message,
                                    std::string_view persisted_message) noexcept {
    if (!m_active_response_stream.empty()) {
        finalize_assistant_response();
    }

    const std::string stored_content(persisted_message);
    const std::string user_msg_id = engine::storage::HistoryManager::GenerateUuidString();
    m_cached_history_tokens += m_token_estimator.estimate_text_tokens(stored_content) + 4UZ;

    m_active_session.m_messages.push_back(
        core::Message{.m_id = user_msg_id,
                      .m_role = core::MessageRole::User,
                      .m_content = stored_content,
                      .m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch(),
                      .m_is_starred = false});

    // Right-aligned Fluent 2 User bubble
    add_message_card(core::MessageRole::User, user_msg_id, std::string(display_message), false);

    // Pre-create left-aligned Fluent 2 Assistant card for immediate visual responsiveness
    m_active_assistant_msg_id = engine::storage::HistoryManager::GenerateUuidString();
    m_active_assistant_card_ptr =
        add_message_card(core::MessageRole::Assistant, m_active_assistant_msg_id, "*...*", false);

    scroll_to_bottom(true);
    update_token_budget_display();
}

void ChatPanel::load_history(const core::ChatSession &session) noexcept {
    if (m_render_timer.IsRunning()) {
        m_render_timer.Stop();
    }
    m_render_dirty = false;
    m_active_session = session;
    m_active_response_stream.clear();
    m_active_response_stream.shrink_to_fit();
    m_last_llm_response.clear();
    m_cached_history_tokens = 0UZ;

    if (m_chat_scroll_ptr != nullptr) {
        m_chat_scroll_ptr->Freeze();
    }
    clear_message_cards();

    if (session.m_messages.empty()) {
        add_message_card(core::MessageRole::System, "",
                         std::format("**Malama v{}** — New local conversation ready.",
                                     constants::app_version),
                         false);
    } else {
        for (const auto &message : session.m_messages) {
            m_cached_history_tokens +=
                m_token_estimator.estimate_text_tokens(message.m_content) + 4UZ;
            if (message.m_role == core::MessageRole::Assistant) {
                m_last_llm_response = message.m_content;
            }
            add_message_card(message.m_role, message.m_id, message.m_content, message.m_is_starred);
        }
    }

    if (m_chat_scroll_ptr != nullptr) {
        m_chat_scroll_ptr->FitInside();
        m_chat_scroll_ptr->Thaw();
    }

    scroll_to_bottom(true);
    update_token_budget_display();

#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}

void ChatPanel::on_scroll_resize(wxSizeEvent &event) noexcept {
    event.Skip();
    if (m_chat_scroll_ptr == nullptr || m_cards.empty()) {
        return;
    }
    const int vp_w = m_chat_scroll_ptr->GetClientSize().GetWidth();
    if (vp_w <= 100) {
        return;
    }
    m_chat_scroll_ptr->Freeze();
    for (auto *card : m_cards) {
        if (card != nullptr) {
            card->update_viewport_width(vp_w);
        }
    }
    m_chat_scroll_ptr->FitInside();
    m_chat_scroll_ptr->Thaw();
}

void ChatPanel::on_prompt_changed(wxCommandEvent &WXUNUSED(event)) noexcept {
    update_token_budget_display();
}

void ChatPanel::on_chat_mouse_wheel(wxMouseEvent &event) noexcept {
    if (event.ControlDown()) {
        const int rotation = event.GetWheelRotation();
        if (rotation > 0) {
            adjust_chat_font_size(1);
        } else if (rotation < 0) {
            adjust_chat_font_size(-1);
        }
        return;
    }
    if (m_chat_scroll_ptr != nullptr) {
        int vx = 0;
        int vy = 0;
        m_chat_scroll_ptr->GetViewStart(&vx, &vy);
        const int delta_lines = (event.GetWheelRotation() > 0) ? -3 : 3;
        m_chat_scroll_ptr->Scroll(vx, std::max(0, vy + delta_lines));
    }
}

void ChatPanel::on_spinner_mouse_down(wxMouseEvent &WXUNUSED(event)) noexcept {
    stop_spinner();

    wxCommandEvent cancel_event(EVT_CANCEL_GENERATION, GetId());
    cancel_event.SetEventObject(this);
    wxPostEvent(this, cancel_event);

    wxNotificationMessage notification("malama", "Local inference execution loop interrupted.");
    notification.Show(wxICON_INFORMATION);
}

void ChatPanel::on_attach_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    m_error_banner_ptr->HideAlert();

    const wxString support_wildcard =
        "All Supported Assets|"
        "*.txt;*.cpp;*.hpp;*.py;*.json;*.log;*.pdf;*.png;*.jpg;*.jpeg;*.webp;"
        "*.docx;*.odt;*.xlsx;*.ods;*.xml;*.epub";

    wxFileDialog file_dialog(this, "Select File Assets for Ingestion", "", "", support_wildcard,
                             wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);

    if (file_dialog.ShowModal() == wxID_CANCEL) {
        return;
    }

    wxArrayString selected_paths;
    file_dialog.GetPaths(selected_paths);

    for (std::size_t index = 0UZ; index < selected_paths.GetCount(); ++index) {
        const std::string target_path = selected_paths[index].ToStdString(wxConvUTF8);
        auto result = m_attachment_engine->AnalyzeAndAdd(target_path);

        if (!result.has_value()) {
            switch (result.error()) {
                case engine::storage::IngestionError::IMAGE_TOO_LARGE:
                    m_error_banner_ptr->ShowAlert(
                        "File limit crossed: Vision targets must be under 4MB to protect VRAM.",
                        BannerState::ERROR);
                    break;
                case engine::storage::IngestionError::DOCUMENT_TOO_LARGE:
                    m_error_banner_ptr->ShowAlert(
                        "File limit crossed: Document targets must be under 6MB.",
                        BannerState::ERROR);
                    break;
                case engine::storage::IngestionError::FILE_NOT_FOUND:
                case engine::storage::IngestionError::READ_FAULT:
                    m_error_banner_ptr->ShowAlert(
                        "System I/O Fault: File is unreadable or corrupt.", BannerState::ERROR);
                    break;
                case engine::storage::IngestionError::CONTEXT_OVERFLOW:
                    m_error_banner_ptr->ShowAlert("Context window limit overflow threat detected.",
                                                  BannerState::WARNING);
                    break;
                case engine::storage::IngestionError::PARSING_FAILED:
                    m_error_banner_ptr->ShowAlert(
                        "Parsing Failure: File format layout is unreadable or corrupted.",
                        BannerState::ERROR);
                    break;
                case engine::storage::IngestionError::MAX_LIMIT_REACHED:
                    m_error_banner_ptr->ShowAlert(
                        "Queue Overflow: A maximum of 6 active assets can be loaded concurrently.",
                        BannerState::WARNING);
                    break;
            }
        }
    }

    refresh_attachment_tray();
    update_token_budget_display();
}

void ChatPanel::refresh_attachment_tray() noexcept {
    m_tray_sizer_ptr->Clear(true);
    const auto &attachments = m_attachment_engine->GetPendingAttachments();

    if (attachments.empty()) {
        m_tray_container_ptr->Hide();
        Layout();
        return;
    }

    for (std::size_t index = 0UZ; index < attachments.size(); ++index) {
        const auto &info = attachments[index];
        auto *chip = new (std::nothrow) wxPanel(m_tray_container_ptr, wxID_ANY, wxDefaultPosition,
                                                wxDefaultSize, wxBORDER_SIMPLE);
        auto *chip_sizer = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);
        if (chip == nullptr || chip_sizer == nullptr) [[unlikely]] {
            delete chip_sizer;
            continue;
        }

        const std::string prefix =
            (info.m_type == engine::storage::AttachmentType::IMAGE) ? "🖼️ " : "📄 ";
        auto *label = new (std::nothrow)
            wxStaticText(chip, wxID_ANY, wxString::FromUTF8(prefix + info.m_file_name));
        auto *close_button =
            new (std::nothrow) wxButton(chip, wxID_ANY, wxString::FromUTF8("✕"), wxDefaultPosition,
                                        wxDefaultSize, wxBU_EXACTFIT | wxBORDER_NONE);

        if (label == nullptr || close_button == nullptr) [[unlikely]] {
            continue;
        }

        label->SetForegroundColour(wxColour(to_wx(constants::chatinput_text_color)));
        close_button->SetBackgroundColour(wxColour(to_wx(constants::fluent_card_bg)));
        close_button->SetForegroundColour(wxColour(to_wx(constants::secondary_text_color)));
        close_button->SetCursor(wxCursor(wxCURSOR_HAND));
        close_button->SetToolTip("Remove this attachment from the prompt queue");

        close_button->Bind(wxEVT_BUTTON, [this, index](wxCommandEvent &) {
            m_attachment_engine->RemoveByIndex(index);
            refresh_attachment_tray();
            update_token_budget_display();
        });

        chip_sizer->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxALL, control_element_padding);
        chip_sizer->Add(close_button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxTOP | wxBOTTOM,
                        control_element_padding);

        chip->SetSizer(chip_sizer);
        chip->SetBackgroundColour(wxColour(to_wx(constants::fluent_card_bg)));
        m_tray_sizer_ptr->Add(chip, 0, wxALIGN_CENTER_VERTICAL | wxALL, control_element_padding);
    }

    m_tray_container_ptr->Show();
    Layout();
}

void ChatPanel::on_send_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    const auto raw_prompt_wx = m_prompt_input_ptr->GetValue();
    if (raw_prompt_wx.IsEmpty() && m_attachment_engine->GetPendingAttachments().empty()) {
        return;
    }

    m_error_banner_ptr->HideAlert();
    m_prompt_input_ptr->Clear();

    const std::string raw_prompt = raw_prompt_wx.ToStdString(wxConvUTF8);
    std::string final_processed_prompt = raw_prompt;
    std::string attachment_display_indicators;
    std::vector<std::string> base64_images;

    for (const auto &file_info : m_attachment_engine->GetPendingAttachments()) {
        if (file_info.m_type == engine::storage::AttachmentType::TEXT_DOCUMENT) {
            auto text_extraction =
                malama::engine::storage::AttachmentManager::ExtractTextContent(file_info);
            if (text_extraction.has_value()) {
                final_processed_prompt += "\n\n---\n[Attached File: " + file_info.m_file_name +
                                          "]\n" + text_extraction.value();
                attachment_display_indicators +=
                    std::format("\n\n📄 *Attached Document: {}*", file_info.m_file_name);
            } else {
                m_error_banner_ptr->ShowAlert(
                    std::format("Failed to parse document content from: {}", file_info.m_file_name),
                    BannerState::ERROR);
            }
        } else if (file_info.m_type == engine::storage::AttachmentType::IMAGE) {
            attachment_display_indicators +=
                std::format("\n\n🖼️ *Attached Image: {}*", file_info.m_file_name);

            wxFile image_file(wxString::FromUTF8(file_info.m_file_path), wxFile::read);
            if (image_file.IsOpened()) {
                const auto file_length = static_cast<std::size_t>(image_file.Length());
                std::vector<char> byte_buffer(file_length);
                image_file.Read(byte_buffer.data(), byte_buffer.size());

                const std::string_view zero_copy_view(byte_buffer.data(), byte_buffer.size());
                base64_images.push_back(malama::network::encode_base64(zero_copy_view));
            }
        }
    }

    append_user_message(raw_prompt + attachment_display_indicators, final_processed_prompt);

    if (!base64_images.empty()) {
        malama::network::ImageTransit::SetPendingImages(std::move(base64_images));
    }

    wxCommandEvent custom_event(EVT_USER_PROMPT, GetId());
    custom_event.SetString(
        wxString::FromUTF8(final_processed_prompt.data(), final_processed_prompt.size()));
    wxPostEvent(this, custom_event);

    m_attachment_engine->ClearQueue();
    refresh_attachment_tray();
    update_token_budget_display();
}

auto ChatPanel::get_active_response_stream() const noexcept -> std::string {
    return m_active_response_stream;
}

void ChatPanel::on_prompt_key_down(wxKeyEvent &event) noexcept {
    if (event.GetKeyCode() == WXK_RETURN && !event.ShiftDown()) {
        wxCommandEvent dummy;
        on_send_action(dummy);
    } else {
        event.Skip();
    }
}

void ChatPanel::on_copy_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (wxTheClipboard->Open()) {
        wxTheClipboard->Clear();
        const std::string &target_text =
            m_active_response_stream.empty() ? m_last_llm_response : m_active_response_stream;

        if (!target_text.empty()) {
            auto *data_obj = new (std::nothrow)
                wxTextDataObject(wxString::FromUTF8(target_text.data(), target_text.size()));
            if (data_obj != nullptr) {
                wxTheClipboard->SetData(data_obj);

                wxNotificationMessage system_toast("malama", "Last response copied to clipboard.");
                system_toast.Show(wxICON_INFORMATION);
            }
        }
        wxTheClipboard->Close();
    }
}

void ChatPanel::start_spinner() noexcept {
    if (m_spinner_ptr != nullptr) {
        m_spinner_ptr->Show();
        m_spinner_ptr->Start();
    }
    if (m_composer_ptr != nullptr) {
        m_composer_ptr->Layout();
    }
}

void ChatPanel::stop_spinner() noexcept {
    if (m_spinner_ptr != nullptr) {
        m_spinner_ptr->Stop();
        m_spinner_ptr->Hide();
    }
    if (m_composer_ptr != nullptr) {
        m_composer_ptr->Layout();
    }
}

void ChatPanel::bind_events() noexcept {
    Bind(wxEVT_TIMER, &ChatPanel::on_render_timer, this);
    m_chat_scroll_ptr->Bind(wxEVT_SIZE, &ChatPanel::on_scroll_resize, this);
    m_chat_scroll_ptr->Bind(wxEVT_MOUSEWHEEL, &ChatPanel::on_chat_mouse_wheel, this);
    m_attach_button_ptr->Bind(wxEVT_BUTTON, &ChatPanel::on_attach_action, this);
    m_copy_button_ptr->Bind(wxEVT_BUTTON, &ChatPanel::on_copy_action, this);
    m_prompt_input_ptr->Bind(wxEVT_KEY_DOWN, &ChatPanel::on_prompt_key_down, this);
    m_prompt_input_ptr->Bind(wxEVT_TEXT, &ChatPanel::on_prompt_changed, this);
    m_prompt_input_ptr->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent &evt) {
        if (m_composer_ptr != nullptr) {
            m_composer_ptr->set_focused(true);
        }
        evt.Skip();
    });
    m_prompt_input_ptr->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent &evt) {
        if (m_composer_ptr != nullptr) {
            m_composer_ptr->set_focused(false);
        }
        evt.Skip();
    });
    m_spinner_ptr->Bind(wxEVT_LEFT_DOWN, &ChatPanel::on_spinner_mouse_down, this);
}

}  // namespace malama::ui
