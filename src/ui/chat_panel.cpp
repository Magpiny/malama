// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/chat_panel.cpp
// Purpose:     Implements composite layouts, throttled streaming render, and
//              live chat canvas styling
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-07-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/chat_panel.hpp"

#include <algorithm>
#include <charconv>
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
#include <wx/event.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/gdicmn.h>
#include <wx/notifmsg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/utils.h>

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

namespace {

constexpr int input_control_box_height = 60;
constexpr int main_layout_spacing = 8;
constexpr int tray_layout_spacing = 4;
constexpr int control_element_padding = 6;
constexpr int stream_render_interval_ms = 33;  // ~30 Hz smooth streaming repaint
constexpr int min_chat_font_pt = 8;
constexpr int max_chat_font_pt = 40;

[[nodiscard]] auto to_wx(std::string_view sv) -> wxString {
    return wxString::FromUTF8(sv.data(), sv.size());
}

}  // namespace

ChatPanel::ChatPanel(wxWindow *parent_ptr)
    : wxPanel(parent_ptr, wxID_ANY),
      m_render_timer(this),
      m_markdown_pipeline(config::ConfigManager::get_instance().get_config().m_appearance),
      m_attachment_engine(std::make_unique<engine::storage::AttachmentManager>()) {
    SetBackgroundColour(wxColour(to_wx(constants::chatpanel_bg_color)));
    setup_layout();
    bind_events();
    apply_appearance_settings();
}

ChatPanel::~ChatPanel() {
    if (m_render_timer.IsRunning()) {
        m_render_timer.Stop();
    }
}

void ChatPanel::setup_layout() noexcept {
    auto *main_sizer = new (std::nothrow) wxBoxSizer(wxVERTICAL);
    m_chat_display_ptr = new (std::nothrow)
        wxHtmlWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHW_SCROLLBAR_AUTO);

    m_error_banner_ptr = new (std::nothrow) ErrorBanner(this);
    m_token_budget_bar = new (std::nothrow) TokenBudgetBar(this);

    m_tray_container_ptr = new (std::nothrow) wxPanel(this, wxID_ANY);
    m_tray_sizer_ptr = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);
    if (m_tray_container_ptr != nullptr && m_tray_sizer_ptr != nullptr) {
        m_tray_container_ptr->SetSizer(m_tray_sizer_ptr);
        m_tray_container_ptr->SetBackgroundColour(
            wxColour(to_wx(constants::appwindow_bg_color)));
        m_tray_container_ptr->Hide();
    }

    auto *input_control_sizer = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);

    m_attach_button_ptr =
        new (std::nothrow) wxButton(this, wxID_ANY, wxString::FromUTF8("📎"), wxDefaultPosition,
                                    wxDefaultSize, wxBU_EXACTFIT | wxBORDER_NONE);
    m_prompt_input_ptr = new (std::nothrow)
        wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, wxSize(-1, input_control_box_height),
                   wxTE_MULTILINE | wxTE_PROCESS_ENTER | wxBORDER_NONE);
    m_spinner_ptr = new (std::nothrow) wxActivityIndicator(this, wxID_ANY);
    m_copy_button_ptr = new (std::nothrow)
        wxButton(this, wxID_ANY, wxString::FromUTF8("📋 Copy"), wxDefaultPosition, wxDefaultSize,
                 wxBU_EXACTFIT | wxBORDER_NONE);
    m_send_button_ptr = new (std::nothrow)
        wxButton(this, wxID_ANY, wxString::FromUTF8("📤 Send"), wxDefaultPosition, wxDefaultSize,
                 wxBU_EXACTFIT | wxBORDER_NONE);

    if (main_sizer == nullptr || m_chat_display_ptr == nullptr || m_error_banner_ptr == nullptr ||
        m_tray_container_ptr == nullptr || input_control_sizer == nullptr ||
        m_token_budget_bar == nullptr || m_attach_button_ptr == nullptr ||
        m_prompt_input_ptr == nullptr || m_spinner_ptr == nullptr || m_copy_button_ptr == nullptr ||
        m_send_button_ptr == nullptr) [[unlikely]] {
        return;
    }

    m_attach_button_ptr->SetToolTip("Attach files or visual assets to current prompt context");
    m_attach_button_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    m_spinner_ptr->SetToolTip("Click to stop active generation");
    m_spinner_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    m_copy_button_ptr->SetToolTip("Copy last response text to clipboard");
    m_copy_button_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    m_send_button_ptr->SetToolTip("Send prompt to local LLM");
    m_send_button_ptr->SetCursor(wxCursor(wxCURSOR_HAND));

    m_spinner_ptr->Hide();

    input_control_sizer->Add(m_attach_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                             control_element_padding);
    input_control_sizer->Add(m_prompt_input_ptr, 1, wxEXPAND | wxALL, control_element_padding);
    input_control_sizer->Add(m_spinner_ptr, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                             control_element_padding);
    input_control_sizer->Add(m_copy_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                             control_element_padding);
    input_control_sizer->Add(m_send_button_ptr, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                             control_element_padding);

    main_sizer->Add(m_chat_display_ptr, 1, wxEXPAND | wxALL, main_layout_spacing);
    main_sizer->Add(m_error_banner_ptr, 0, wxEXPAND | wxLEFT | wxRIGHT, main_layout_spacing);
    main_sizer->Add(m_token_budget_bar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP,
                    main_layout_spacing);
    main_sizer->Add(m_tray_container_ptr, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM,
                    tray_layout_spacing);
    main_sizer->Add(input_control_sizer, 0, wxEXPAND | wxALL, main_layout_spacing);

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

void ChatPanel::apply_appearance_settings() noexcept {
    const auto theme = config::ConfigManager::get_instance().get_config().m_appearance;
    m_markdown_pipeline.set_theme(theme);

    if (m_chat_display_ptr != nullptr) {
        m_chat_display_ptr->SetStandardFonts(theme.m_chat_font_size,
                                             wxString::FromUTF8(theme.m_chat_font_family),
                                             wxT("Monospace"));
        m_chat_display_ptr->SetBackgroundColour(wxColour(wxString::FromUTF8(theme.m_chat_bg)));
    }

    rebuild_rendered_history();
    render_chat_stream(false);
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
    render_chat_stream(true);

    // Refresh token budget at ~5 Hz during streaming instead of every single token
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

    if (!m_active_response_stream.empty()) {
        m_last_llm_response = m_active_response_stream;

        core::Message assistant_msg{
            .m_id = engine::storage::HistoryManager::GenerateUuidString(),
            .m_role = core::MessageRole::Assistant,
            .m_content = m_active_response_stream,
            .m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch(),
            .m_is_starred = false};

        m_cached_history_tokens +=
            m_token_estimator.estimate_text_tokens(assistant_msg.m_content) + 4UZ;
        m_active_session.m_messages.push_back(std::move(assistant_msg));

        // Append finalized HTML once (cached fragments enabled) and clear active buffer
        m_rendered_history_html += m_markdown_pipeline.process(
            m_active_response_stream + "\n\n---", &m_history_code_blocks, true);
        m_active_response_stream.clear();
        m_active_code_blocks.clear();
    }

    render_chat_stream(false);
    update_token_budget_display();
}

void ChatPanel::append_user_message(std::string_view display_message,
                                    std::string_view persisted_message) noexcept {
    // Ensure any leftover response stream is finalized cleanly first
    if (!m_active_response_stream.empty()) {
        finalize_assistant_response();
    }

    const std::string stored_content(persisted_message);
    m_cached_history_tokens += m_token_estimator.estimate_text_tokens(stored_content) + 4UZ;

    m_active_session.m_messages.push_back(
        core::Message{.m_id = engine::storage::HistoryManager::GenerateUuidString(),
                      .m_role = core::MessageRole::User,
                      .m_content = stored_content,
                      .m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch(),
                      .m_is_starred = false});

    const std::string turn_markdown =
        "\n\n### 👤 User\n" + std::string(display_message) + "\n\n### 🤖 malama\n";
    m_rendered_history_html +=
        m_markdown_pipeline.process(turn_markdown, &m_history_code_blocks, true);

    render_chat_stream(false);
    update_token_budget_display();
}

void ChatPanel::rebuild_rendered_history() noexcept {
    m_history_code_blocks.clear();
    m_active_code_blocks.clear();
    m_rendered_history_html.clear();
    m_cached_history_tokens = 0UZ;

    const std::string banner =
        std::format("### System Channel\n`malama v{}` ready.\n\n---", constants::app_version);
    m_rendered_history_html = m_markdown_pipeline.process(banner, &m_history_code_blocks, true);

    for (const auto &message : m_active_session.m_messages) {
        m_cached_history_tokens += m_token_estimator.estimate_text_tokens(message.m_content) + 4UZ;
        std::string turn_md;
        if (message.m_role == core::MessageRole::User) {
            turn_md = "\n\n### 👤 User\n" + message.m_content;
        } else if (message.m_role == core::MessageRole::Assistant) {
            turn_md = "\n\n### 🤖 malama\n" + message.m_content + "\n\n---";
            m_last_llm_response = message.m_content;
        } else if (message.m_role == core::MessageRole::System) {
            turn_md = "\n\n### ⚙️ System Context\n" + message.m_content + "\n\n---";
        }
        m_rendered_history_html +=
            m_markdown_pipeline.process(turn_md, &m_history_code_blocks, true);
    }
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

    rebuild_rendered_history();
    render_chat_stream(false);
    scroll_to_bottom();
    update_token_budget_display();

#if defined(__GLIBC__)
    malloc_trim(0);
#endif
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
    event.Skip();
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
            new (std::nothrow) wxButton(chip, wxID_ANY, wxString::FromUTF8("❌"), wxDefaultPosition,
                                        wxDefaultSize, wxBU_EXACTFIT | wxBORDER_NONE);

        if (label == nullptr || close_button == nullptr) [[unlikely]] {
            continue;
        }

        label->SetForegroundColour(wxColour(to_wx(constants::chatinput_text_color)));
        close_button->SetBackgroundColour(wxColour(to_wx(constants::chatinput_bg_color)));
        close_button->SetForegroundColour(wxColour(to_wx(constants::chatinput_text_color)));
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
        chip->SetBackgroundColour(wxColour(to_wx(constants::chatpanel_bg_color)));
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

void ChatPanel::scroll_to_bottom() noexcept {
    if (m_chat_display_ptr != nullptr) {
        m_chat_display_ptr->Scroll(0, m_chat_display_ptr->GetVirtualSize().GetHeight());
    }
}

void ChatPanel::render_chat_stream(bool is_streaming) noexcept {
    if (m_chat_display_ptr == nullptr) {
        return;
    }

    const auto theme = config::ConfigManager::get_instance().get_config().m_appearance;

    // Only render the active streaming buffer; finalized history is already cached in HTML!
    std::string active_html;
    if (!m_active_response_stream.empty()) {
        m_active_code_blocks.clear();
        std::vector<std::string> temp_blocks;
        active_html =
            m_markdown_pipeline.process(m_active_response_stream, &temp_blocks, !is_streaming);

        // Offset active code block IDs so they don't collide with m_history_code_blocks
        if (!temp_blocks.empty()) {
            const std::size_t base_id = m_history_code_blocks.size();
            for (std::size_t i = temp_blocks.size(); i > 0UZ; --i) {
                const std::size_t local_id = i - 1UZ;
                const std::size_t global_id = base_id + local_id;
                const std::string old_copy = std::format("malama://copy_code:{}", local_id);
                const std::string new_copy = std::format("malama://copy_code:{}", global_id);
                const std::string old_dl = std::format("malama://download_code:{}", local_id);
                const std::string new_dl = std::format("malama://download_code:{}", global_id);
                if (auto pos = active_html.find(old_copy); pos != std::string::npos) {
                    active_html.replace(pos, old_copy.size(), new_copy);
                }
                if (auto pos = active_html.find(old_dl); pos != std::string::npos) {
                    active_html.replace(pos, old_dl.size(), new_dl);
                }
            }
            m_active_code_blocks = std::move(temp_blocks);
        }
    }

    std::string complete_html;
    complete_html.reserve(m_rendered_history_html.size() + active_html.size() + 200UZ);
    complete_html += "<html><head><meta charset=\"utf-8\"></head><body bgcolor=\"";
    complete_html += theme.m_chat_bg;
    complete_html += "\" text=\"";
    complete_html += theme.m_chat_text;
    complete_html += "\"><font color=\"";
    complete_html += theme.m_chat_text;
    complete_html += "\" face=\"";
    complete_html += theme.m_chat_font_family;
    complete_html += "\">";
    complete_html += m_rendered_history_html;
    complete_html += active_html;
    complete_html += "</font></body></html>";

    m_chat_display_ptr->Freeze();
    m_chat_display_ptr->SetPage(wxString::FromUTF8(complete_html.data(), complete_html.size()));
    scroll_to_bottom();
    m_chat_display_ptr->Thaw();
}

auto ChatPanel::get_active_response_stream() const noexcept -> std::string {
    return m_active_response_stream;
}

auto ChatPanel::lookup_code_block(std::string_view id_str) const noexcept -> const std::string * {
    std::size_t idx = 0UZ;
    const auto [ptr, ec] = std::from_chars(id_str.data(), id_str.data() + id_str.size(), idx);
    if (ec != std::errc{} || ptr != id_str.data() + id_str.size()) {
        return nullptr;
    }
    if (idx < m_history_code_blocks.size()) {
        return &m_history_code_blocks[idx];
    }
    const std::size_t active_idx = idx - m_history_code_blocks.size();
    if (active_idx < m_active_code_blocks.size()) {
        return &m_active_code_blocks[active_idx];
    }
    return nullptr;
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

                wxNotificationMessage system_toast("malama", "Full dialogue response text copied.");
                system_toast.Show(wxICON_INFORMATION);
            }
        }
        wxTheClipboard->Close();
    }
}

void ChatPanel::handle_code_copy(std::string_view id_str) noexcept {
    const std::string *raw_code = lookup_code_block(id_str);
    if (raw_code == nullptr || !wxTheClipboard->Open()) {
        return;
    }

    wxTheClipboard->Clear();
    auto *data_obj = new (std::nothrow)
        wxTextDataObject(wxString::FromUTF8(raw_code->data(), raw_code->size()));

    if (data_obj != nullptr) {
        wxTheClipboard->SetData(data_obj);
        wxNotificationMessage toast("malama", "Code snippet block copied to clipboard.");
        toast.Show(wxICON_INFORMATION);
    }
    wxTheClipboard->Close();
}

void ChatPanel::handle_code_download(std::string_view id_str) noexcept {
    const std::string *raw_code = lookup_code_block(id_str);
    if (raw_code == nullptr) {
        return;
    }

    wxFileDialog save_dialog(this, "Save code block snippet", "", "", "All files (*.*)|*.*",
                             wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

    if (save_dialog.ShowModal() != wxID_OK) {
        return;
    }

    const wxString file_path = save_dialog.GetPath();
    wxFile local_file(file_path, wxFile::write);

    if (local_file.IsOpened()) {
        local_file.Write(raw_code->data(), raw_code->size());
        local_file.Close();

        wxNotificationMessage toast("malama", "Source snippet file exported successfully.");
        toast.Show(wxICON_INFORMATION);
    }
}

void ChatPanel::start_spinner() noexcept {
    if (m_spinner_ptr != nullptr) {
        m_spinner_ptr->Show();
        m_spinner_ptr->Start();
    }
    Layout();
}

void ChatPanel::stop_spinner() noexcept {
    if (m_spinner_ptr != nullptr) {
        m_spinner_ptr->Stop();
        m_spinner_ptr->Hide();
    }
    Layout();
}

void ChatPanel::on_link_clicked(wxHtmlLinkEvent &event) noexcept {
    const wxString link_href = event.GetLinkInfo().GetHref();

    constexpr std::size_t copy_prefix_len = 19UZ;
    constexpr std::size_t down_prefix_len = 23UZ;

    if (link_href.StartsWith("malama://copy_code:")) {
        const wxString id_segment = link_href.Mid(copy_prefix_len);
        handle_code_copy(id_segment.ToStdString(wxConvUTF8));
    } else if (link_href.StartsWith("malama://download_code:")) {
        const wxString id_segment = link_href.Mid(down_prefix_len);
        handle_code_download(id_segment.ToStdString(wxConvUTF8));
    } else if (link_href.StartsWith("http://") || link_href.StartsWith("https://")) {
        wxLaunchDefaultBrowser(link_href);
    } else {
        event.Skip();
    }
}

void ChatPanel::bind_events() noexcept {
    Bind(wxEVT_TIMER, &ChatPanel::on_render_timer, this);
    m_send_button_ptr->Bind(wxEVT_BUTTON, &ChatPanel::on_send_action, this);
    m_attach_button_ptr->Bind(wxEVT_BUTTON, &ChatPanel::on_attach_action, this);
    m_copy_button_ptr->Bind(wxEVT_BUTTON, &ChatPanel::on_copy_action, this);
    m_prompt_input_ptr->Bind(wxEVT_KEY_DOWN, &ChatPanel::on_prompt_key_down, this);
    m_prompt_input_ptr->Bind(wxEVT_TEXT, &ChatPanel::on_prompt_changed, this);
    m_chat_display_ptr->Bind(wxEVT_HTML_LINK_CLICKED, &ChatPanel::on_link_clicked, this);
    m_chat_display_ptr->Bind(wxEVT_MOUSEWHEEL, &ChatPanel::on_chat_mouse_wheel, this);
    m_spinner_ptr->Bind(wxEVT_LEFT_DOWN, &ChatPanel::on_spinner_mouse_down, this);
}

}  // namespace malama::ui
