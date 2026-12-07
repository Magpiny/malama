// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/main_frame.cpp
// Purpose:     Implements top-level window controls and menu modal dialog loops
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-15
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_frame.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <new>
#include <spdlog/spdlog.h>
#include <string>
#include <wx/aboutdlg.h>
#include <wx/bitmap.h>
#include <wx/dirdlg.h>
#include <wx/event.h>
#include <wx/filename.h>
#include <wx/hyperlink.h>
#include <wx/icon.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/stdpaths.h>
#include <wx/string.h>

#include "common/constants.hpp"
#include "config/config_manager.hpp"
#include "engine/export/export_engine.hpp"
#include "ui/chat_panel.hpp"
#include "ui/icon_path_resolver.hpp"
#include "ui/session_params_dlg.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/sidebar_panel.hpp"

namespace {

[[nodiscard]] auto resolve_icon_path() noexcept -> std::filesystem::path {
    namespace fs = std::filesystem;
    fs::path app_dir;
    if (const char *appdir = std::getenv("APPDIR"); appdir != nullptr && appdir[0] != '\0') {
        app_dir = appdir;
    }
    const std::string exe_str = wxStandardPaths::Get().GetExecutablePath().ToStdString(wxConvUTF8);
    return malama::ui::detail::resolve_icon_path(app_dir, fs::path(exe_str), fs::path("/usr"),
                                                 fs::path("."));
}

[[nodiscard]] auto resolve_data_dir() noexcept -> std::filesystem::path {
    namespace fs = std::filesystem;
    if (const char *xdg_data = std::getenv("XDG_DATA_HOME");
        xdg_data != nullptr && xdg_data[0] != '\0') {
        return fs::path(xdg_data) / "malama";
    }
    if (const char *home_dir = std::getenv("HOME"); home_dir != nullptr && home_dir[0] != '\0') {
        return fs::path(home_dir) / ".local" / "share" / "malama";
    }
    return fs::current_path() / ".malama_data";
}

}  // namespace

namespace malama::ui {

wxDEFINE_EVENT(EVT_MALAMA_TOKEN, wxThreadEvent);
wxDEFINE_EVENT(EVT_MALAMA_STREAM_DONE, wxThreadEvent);
wxDECLARE_EVENT(EVT_USER_PROMPT, wxCommandEvent);

inline constexpr int id_menu_preferences = 12001;
inline constexpr int id_menu_session_params = 12002;
inline constexpr int id_menu_new_chat = 12010;
inline constexpr int id_menu_export_session = 12006;
inline constexpr int id_menu_zoom_in = 12007;
inline constexpr int id_menu_zoom_out = 12008;
inline constexpr int id_menu_zoom_reset = 12009;
inline constexpr int id_menu_exit = 12003;
inline constexpr int id_menu_about = 12004;
inline constexpr int id_menu_licence = 12005;
inline constexpr std::size_t MAX_SESSION_TITLE_LENGTH = 25UZ;

static void apply_styles_recursively(wxWindow *window_ptr, const wxColour &bg_color,
                                     const wxColour &surface_color, const wxColour &fg_color,
                                     const wxFont &font) noexcept {
    if (window_ptr == nullptr) {
        return;
    }

    // wxHtmlWindow manages its own canvas colors & fonts via SetStandardFonts + HTML
    if (window_ptr->IsKindOf(wxCLASSINFO(wxHtmlWindow))) {
        return;
    }

    if (window_ptr->IsKindOf(wxCLASSINFO(wxTextCtrl))) {
        window_ptr->SetBackgroundColour(surface_color);
    } else {
        window_ptr->SetBackgroundColour(bg_color);
    }

    window_ptr->SetForegroundColour(fg_color);
    window_ptr->SetFont(font);

    for (auto *child_ptr : window_ptr->GetChildren()) {
        apply_styles_recursively(child_ptr, bg_color, surface_color, fg_color, font);
    }

    window_ptr->Refresh();
}

MainFrame::MainFrame(const wxString &title, const wxPoint &pos, const wxSize &size,
                     std::function<void(const std::string &)> on_prompt_submit,
                     std::function<void()> on_cancel_generation)
    : wxFrame(nullptr, wxID_ANY, title, pos, size),
      m_on_prompt_submit_callback(std::move(on_prompt_submit)),
      m_on_cancel_generation_callback(std::move(on_cancel_generation)) {
    const std::filesystem::path app_data_dir = resolve_data_dir();

    std::error_code session_dir_error;
    std::filesystem::create_directories(app_data_dir / "sessions", session_dir_error);
    if (session_dir_error) {
        spdlog::error("Failed to create sessions dir: {}", session_dir_error.message());
    } else {
        std::filesystem::permissions(app_data_dir, std::filesystem::perms::owner_all,
                                     std::filesystem::perm_options::replace, session_dir_error);
    }

    m_history_manager_ptr =
        std::make_unique<engine::storage::HistoryManager>(app_data_dir / "sessions");

    setup_menu_bar();
    setup_workspace_layout();
    bind_action_events();

    load_application_icon();
    apply_appearance_settings();
    LoadMostRecentSessionOnStartup();
    update_window_title();
}

void MainFrame::load_application_icon() noexcept {
    const auto icon_path = resolve_icon_path();
    if (icon_path.empty()) {
        spdlog::warn("Application icon not found in any search path.");
        return;
    }

    wxImage logo_image;
    if (logo_image.LoadFile(wxString::FromUTF8(icon_path.string()), wxBITMAP_TYPE_PNG) &&
        logo_image.IsOk()) {
        wxBitmap logo_bitmap(logo_image);
        wxIcon app_icon;
        app_icon.CopyFromBitmap(logo_bitmap);

        SetIcon(app_icon);
        spdlog::info("Successfully loaded frame icon from: {}", icon_path.string());
    } else {
        spdlog::error("Failed to decode PNG image at: {}", icon_path.string());
    }
}

void MainFrame::BeginGenerationUI() noexcept {
    m_is_generating = true;
    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->start_spinner();
    }
    if (m_sidebar_panel_ptr != nullptr) {
        m_sidebar_panel_ptr->set_generation_preparing();
    }
    m_stream_token_count = 0UZ;
    m_first_token_seen = false;
    m_last_metrics_update = std::chrono::steady_clock::now();
}

void MainFrame::AppendToken(std::string_view token_segment) noexcept {
    if (token_segment.empty()) {
        return;
    }

    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->append_token(token_segment);
    }

    const auto now = std::chrono::steady_clock::now();
    if (!m_first_token_seen) {
        m_first_token_seen = true;
        m_first_token_time = now;
    }
    ++m_stream_token_count;

    // Update sidebar telemetry at ~10 Hz to avoid unnecessary GTK label relayouts
    if (m_sidebar_panel_ptr != nullptr &&
        (now - m_last_metrics_update >= std::chrono::milliseconds(100) ||
         m_stream_token_count == 1UZ)) {
        m_last_metrics_update = now;
        const std::chrono::duration<double> elapsed = now - m_first_token_time;
        const double tps = (elapsed.count() > 0.05)
                               ? (static_cast<double>(m_stream_token_count) / elapsed.count())
                               : 0.0;
        m_sidebar_panel_ptr->update_live_metrics(tps, m_stream_token_count);
    }
}

void MainFrame::FinalizeAssistantResponse(const common::StreamStats &stats) noexcept {
    m_is_generating = false;
    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->stop_spinner();
    }

    if (stats.m_has_error) {
        if (m_chat_panel_ptr != nullptr) {
            m_chat_panel_ptr->show_error(stats.m_error_message);
        }
        if (m_sidebar_panel_ptr != nullptr) {
            m_sidebar_panel_ptr->set_generation_error();
        }
    } else if (m_sidebar_panel_ptr != nullptr) {
        // Prefer Ollama's exact ground-truth eval_count / eval_duration when present
        std::uint64_t final_tokens = stats.m_eval_count;
        double final_tps = 0.0;

        if (stats.m_eval_count > 0ULL && stats.m_eval_duration_ns > 0ULL) {
            const double eval_seconds = static_cast<double>(stats.m_eval_duration_ns) / 1e9;
            final_tps = static_cast<double>(stats.m_eval_count) / eval_seconds;
        } else {
            final_tokens = static_cast<std::uint64_t>(m_stream_token_count);
            if (m_first_token_seen) {
                const std::chrono::duration<double> elapsed =
                    std::chrono::steady_clock::now() - m_first_token_time;
                if (elapsed.count() > 0.0) {
                    final_tps = static_cast<double>(m_stream_token_count) / elapsed.count();
                }
            }
        }
        m_sidebar_panel_ptr->update_final_metrics(final_tps, final_tokens, stats.m_was_cancelled);
    }

    if (m_chat_panel_ptr == nullptr || m_history_manager_ptr == nullptr) {
        return;
    }

    const std::string response_text = m_chat_panel_ptr->get_active_response_stream();
    m_chat_panel_ptr->finalize_assistant_response();

    if (m_current_session_id.empty() || response_text.empty()) {
        return;
    }

    core::Message assistant_message;
    assistant_message.m_id = engine::storage::HistoryManager::GenerateUuidString();
    assistant_message.m_role = core::MessageRole::Assistant;
    assistant_message.m_content = response_text;
    assistant_message.m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch();
    assistant_message.m_is_starred = false;

    m_history_manager_ptr->AppendMessage(m_current_session_id, assistant_message);

    if (m_sidebar_panel_ptr != nullptr) {
        m_sidebar_panel_ptr->populate_sidebar();
        m_sidebar_panel_ptr->select_session_by_id(m_current_session_id);
    }
}

void MainFrame::LoadMostRecentSessionOnStartup() noexcept {
    if (m_history_manager_ptr == nullptr) {
        return;
    }

    auto sessions_list = m_history_manager_ptr->LoadAllMetadata();
    if (sessions_list.empty()) {
        return;
    }

    std::ranges::sort(sessions_list,
                      [](const core::SessionMetadata &lhs, const core::SessionMetadata &rhs) {
                          if (lhs.m_is_pinned != rhs.m_is_pinned) {
                              return lhs.m_is_pinned > rhs.m_is_pinned;
                          }
                          return lhs.m_updated_at > rhs.m_updated_at;
                      });

    m_current_session_id = sessions_list.front().m_session_id;
    auto active_session = m_history_manager_ptr->LoadSession(m_current_session_id);

    if (active_session.has_value() && m_chat_panel_ptr != nullptr) {
        m_current_session_params = active_session->m_metadata.m_parameters;
        m_chat_panel_ptr->load_history(active_session.value());

        if (m_sidebar_panel_ptr != nullptr) {
            m_sidebar_panel_ptr->select_session_by_id(m_current_session_id);
        }
    }
}

void MainFrame::setup_menu_bar() noexcept {
    auto *menu_bar_ptr = new (std::nothrow) wxMenuBar();
    if (menu_bar_ptr == nullptr) {
        return;
    }

    // 1. File Menu
    auto *file_menu_ptr = new (std::nothrow) wxMenu();
    if (file_menu_ptr == nullptr) {
        delete menu_bar_ptr;
        return;
    }
    file_menu_ptr->Append(id_menu_preferences, "Global Settings...\tCtrl+,",
                          "Configure engine, appearance, and chat canvas settings");
    file_menu_ptr->AppendSeparator();
    file_menu_ptr->Append(id_menu_exit, "Exit\tAlt-X", "Terminate application");
    menu_bar_ptr->Append(file_menu_ptr, "&File");

    // 2. Session Menu
    auto *session_menu_ptr = new (std::nothrow) wxMenu();
    if (session_menu_ptr != nullptr) {
        session_menu_ptr->Append(id_menu_new_chat, "New Chat\tCtrl+N",
                                 "Start a fresh conversation thread");
        session_menu_ptr->Append(id_menu_session_params, "Session Parameters...\tCtrl+Shift+P",
                                 "Tune temperature, context size (num_ctx), and system prompt");
        session_menu_ptr->AppendSeparator();
        session_menu_ptr->Append(id_menu_export_session, "Export Session...\tCtrl+E",
                                 "Export current conversation to Markdown");
        menu_bar_ptr->Append(session_menu_ptr, "&Session");
    }

    // 3. View Menu (Chat text zoom controls)
    auto *view_menu_ptr = new (std::nothrow) wxMenu();
    if (view_menu_ptr != nullptr) {
        view_menu_ptr->Append(id_menu_zoom_in, "Increase Chat Text Size\tCtrl++",
                              "Increase chat area font size");
        view_menu_ptr->Append(id_menu_zoom_out, "Decrease Chat Text Size\tCtrl+-",
                              "Decrease chat area font size");
        view_menu_ptr->Append(id_menu_zoom_reset, "Reset Chat Text Size\tCtrl+0",
                              "Reset chat area font size to default");
        menu_bar_ptr->Append(view_menu_ptr, "&View");
    }

    // 4. Help Menu
    auto *help_menu_ptr = new (std::nothrow) wxMenu();
    if (help_menu_ptr == nullptr) {
        delete menu_bar_ptr;
        return;
    }
    help_menu_ptr->Append(id_menu_licence, "Licence", "Display licensing constraints");
    help_menu_ptr->Append(id_menu_about, "About...", "Display platform implementation details");
    menu_bar_ptr->Append(help_menu_ptr, "&Help");

    SetMenuBar(menu_bar_ptr);
}

void MainFrame::setup_workspace_layout() noexcept {
    auto *splitter = new (std::nothrow) wxSplitterWindow(this, wxID_ANY, wxDefaultPosition,
                                                         wxDefaultSize, wxSP_LIVE_UPDATE | wxSP_3D);
    m_splitter_window_ptr = splitter;
    if (m_splitter_window_ptr == nullptr) {
        return;
    }

    auto *sidebar =
        new (std::nothrow) SidebarPanel(m_splitter_window_ptr, m_history_manager_ptr.get());
    m_sidebar_panel_ptr = sidebar;
    if (m_sidebar_panel_ptr == nullptr) {
        delete m_splitter_window_ptr;
        return;
    }

    auto *chat = new (std::nothrow) ChatPanel(m_splitter_window_ptr);
    m_chat_panel_ptr = chat;
    if (m_chat_panel_ptr == nullptr) {
        delete m_sidebar_panel_ptr;
        delete m_splitter_window_ptr;
        return;
    }

    m_splitter_window_ptr->SetMinimumPaneSize(constants::minimum_pane_size_pixels);
    m_splitter_window_ptr->SplitVertically(m_sidebar_panel_ptr, m_chat_panel_ptr,
                                           constants::default_sash_position);
}

void MainFrame::bind_action_events() noexcept {
    Bind(wxEVT_MENU, &MainFrame::on_preferences_action, this, id_menu_preferences);
    Bind(wxEVT_MENU, &MainFrame::on_new_chat_action, this, id_menu_new_chat);
    Bind(wxEVT_MENU, &MainFrame::on_session_params_action, this, id_menu_session_params);
    Bind(wxEVT_MENU, &MainFrame::on_export_session_action, this, id_menu_export_session);
    Bind(wxEVT_MENU, &MainFrame::on_zoom_in_action, this, id_menu_zoom_in);
    Bind(wxEVT_MENU, &MainFrame::on_zoom_out_action, this, id_menu_zoom_out);
    Bind(wxEVT_MENU, &MainFrame::on_zoom_reset_action, this, id_menu_zoom_reset);
    Bind(wxEVT_MENU, &MainFrame::on_exit_action, this, id_menu_exit);
    Bind(wxEVT_MENU, &MainFrame::on_about_action, this, id_menu_about);
    Bind(wxEVT_MENU, &MainFrame::on_licence_action, this, id_menu_licence);
    Bind(wxEVT_CHAR_HOOK, &MainFrame::on_char_hook, this);
    Bind(EVT_USER_PROMPT, &MainFrame::on_user_prompt_submitted, this);
    Bind(EVT_LOAD_SESSION, &MainFrame::on_load_session, this);
    Bind(EVT_NEW_CHAT_REQUESTED, &MainFrame::on_new_chat_action, this);
    Bind(EVT_TOGGLE_MESSAGE_STAR, [this](wxCommandEvent &event) {
        if (m_history_manager_ptr != nullptr && !m_current_session_id.empty()) {
            const std::string msg_id = event.GetString().ToStdString(wxConvUTF8);
            if (!msg_id.empty()) {
                m_history_manager_ptr->ToggleMessageStar(m_current_session_id, msg_id);
            }
        }
    });

    Bind(EVT_CANCEL_GENERATION, [this](wxCommandEvent &WXUNUSED(event)) {
        spdlog::warn("User requested cancellation of active LLM generation.");
        m_is_generating = false;
        if (m_on_cancel_generation_callback) {
            m_on_cancel_generation_callback();
        }
        if (m_sidebar_panel_ptr != nullptr) {
            m_sidebar_panel_ptr->clear_metrics();
        }
    });
}

void MainFrame::on_char_hook(wxKeyEvent &event) noexcept {
    if (event.GetKeyCode() == WXK_ESCAPE && m_is_generating) {
        m_is_generating = false;
        if (m_chat_panel_ptr != nullptr) {
            m_chat_panel_ptr->stop_spinner();
        }
        if (m_on_cancel_generation_callback) {
            m_on_cancel_generation_callback();
        }
        return;
    }
    event.Skip();
}

void MainFrame::update_window_title() noexcept {
    const auto cfg = config::ConfigManager::get_instance().get_config();
    const std::string sys_badge =
        m_current_session_params.m_system_prompt.empty() ? "" : " · System Prompt";
    const std::string title = std::format(
        "Malama v{} — {}  [T={:.2f} · ctx={}{}]", constants::app_version,
        cfg.m_engine.m_active_model, m_current_session_params.m_temperature,
        m_current_session_params.m_num_ctx, sys_badge);
    SetTitle(wxString::FromUTF8(title));
}

void MainFrame::on_load_session(wxCommandEvent &event) noexcept {
    m_current_session_id = event.GetString().ToStdString(wxConvUTF8);

    if (m_history_manager_ptr && (m_chat_panel_ptr != nullptr)) {
        auto session_opt = m_history_manager_ptr->LoadSession(m_current_session_id);
        if (session_opt.has_value()) {
            m_current_session_params = session_opt->m_metadata.m_parameters;
            m_chat_panel_ptr->load_history(session_opt.value());
            m_chat_panel_ptr->focus_prompt_input();
            update_window_title();
        }
    }
}

void MainFrame::apply_appearance_settings() noexcept {
    const auto app_config = config::ConfigManager::get_instance().get_config();
    const auto &visual_props = app_config.m_appearance;

    const wxColour sidebar_bg_color(wxString::FromUTF8(visual_props.m_sidebar_bg));
    const wxColour sidebar_text_color(wxString::FromUTF8(visual_props.m_sidebar_text));
    const wxColour main_bg_color(wxString::FromUTF8(visual_props.m_bg_color));
    const wxColour surface_color(wxString::FromUTF8(visual_props.m_surface_color));
    const wxColour main_text_color(wxString::FromUTF8(visual_props.m_text_primary));

    const wxFont system_ui_font(wxFontInfo(visual_props.m_font_size)
                                    .FaceName(wxString::FromUTF8(visual_props.m_font_family)));

    if (m_sidebar_panel_ptr != nullptr) {
        apply_styles_recursively(m_sidebar_panel_ptr, sidebar_bg_color, surface_color,
                                 sidebar_text_color, system_ui_font);
    }

    if (m_chat_panel_ptr != nullptr) {
        // ChatPanel owns its Fluent 2 canvas, rounded message bubbles, and composer styling
        m_chat_panel_ptr->apply_appearance_settings();
    }

    this->Refresh();
}

void MainFrame::on_preferences_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    SettingsDialog dialog(this);
    if (dialog.ShowModal() == wxID_OK) {
        apply_appearance_settings();
        update_window_title();
    }
}

void MainFrame::on_zoom_in_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->adjust_chat_font_size(1);
    }
}

void MainFrame::on_zoom_out_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->adjust_chat_font_size(-1);
    }
}

void MainFrame::on_zoom_reset_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_chat_panel_ptr != nullptr) {
        m_chat_panel_ptr->adjust_chat_font_size(0);
    }
}

void MainFrame::on_session_params_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_chat_panel_ptr != nullptr) {
        const auto &active_session = m_chat_panel_ptr->get_active_session();
        m_current_session_params = active_session.m_metadata.m_parameters;
    }

    SessionParamsDialog dialog(this, m_current_session_params);
    if (dialog.ShowModal() == wxID_OK) {
        m_current_session_params = dialog.GetParameters();

        if (m_chat_panel_ptr != nullptr) {
            m_chat_panel_ptr->set_session_parameters(m_current_session_params);
        }

        if (m_history_manager_ptr != nullptr && !m_current_session_id.empty()) {
            m_history_manager_ptr->UpdateSessionParameters(m_current_session_id,
                                                           m_current_session_params);
        }

        spdlog::info(
            "Updated session parameters: temp={:.2f}, top_p={:.2f}, top_k={}, "
            "repeat_penalty={:.2f}, num_ctx={}, system_prompt_len={}",
            m_current_session_params.m_temperature, m_current_session_params.m_top_p,
            m_current_session_params.m_top_k, m_current_session_params.m_repeat_penalty,
            m_current_session_params.m_num_ctx, m_current_session_params.m_system_prompt.size());
        update_window_title();
    }
}

void MainFrame::on_exit_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    Close(true);
}

void MainFrame::on_about_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    wxAboutDialogInfo info;
    info.SetName(_("Malama"));
    info.SetVersion(
        wxString::FromUTF8(constants::app_version.data(), constants::app_version.size()));
    info.SetDescription(
        wxT("Native Linux chat client for local LLMs — no cloud, no browser, no compromise."));
    info.SetCopyright(wxT("Copyright (C) 2026"));
    info.SetWebSite(wxT("https://magpiny.github.io/malama"));
    info.AddDeveloper(wxT("Magpiny"));

    const auto icon_path = resolve_icon_path();
    if (!icon_path.empty()) {
        wxIcon logo_icon;
        logo_icon.LoadFile(wxString::FromUTF8(icon_path.string()), wxBITMAP_TYPE_PNG);
        if (logo_icon.IsOk()) {
            info.SetIcon(logo_icon);
        }
    }

    wxAboutBox(info, this);
}

enum class LicenceDialogError : std::uint8_t {
    allocation_failure,
    display_failure,
};

[[nodiscard]] constexpr auto to_string(LicenceDialogError err) noexcept -> std::string_view {
    switch (err) {
        case LicenceDialogError::allocation_failure:
            return "Not enough memory to open dialog.";
        case LicenceDialogError::display_failure:
            return "Could not display the license dialog.";
    }
    return "Unknown error.";
}

[[nodiscard]] auto show_licence_dialog(wxWindow *parent) noexcept
    -> std::expected<void, LicenceDialogError> {
    static constexpr int dialog_width = 400;
    static constexpr int dialog_height = 320;
    static constexpr int content_padding = 15;
    static constexpr int button_padding = 10;
    static constexpr int wrap_width = dialog_width - (2 * content_padding);

    try {
        wxDialog dlg(parent, wxID_ANY, _("License"), wxDefaultPosition,
                     wxSize(dialog_width, dialog_height), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

        auto sizer = std::make_unique<wxBoxSizer>(wxVERTICAL);

        auto *header =
            new wxStaticText(&dlg, wxID_ANY, _("GNU General Public License v3.0 or later"));
        header->SetFont(header->GetFont().Bold());
        header->Wrap(wrap_width);
        sizer->Add(header, 0, wxEXPAND | wxALL, content_padding);

        const wxString body =
            _("You are free to share and modify this software, provided that "
              "all derivative works remain open source under the same license "
              "terms.\n\nNo warranty is provided.");
        auto *body_text = new wxStaticText(&dlg, wxID_ANY, body);
        body_text->Wrap(wrap_width);
        sizer->Add(body_text, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, content_padding);

        auto *link = new wxHyperlinkCtrl(&dlg, wxID_ANY, _("View full license text (gnu.org)"),
                                         _("https://www.gnu.org/licenses/gpl-3.0.html"));
        sizer->Add(link, 0, wxALIGN_CENTER | wxBOTTOM, content_padding);

        auto btn_sizer = std::make_unique<wxStdDialogButtonSizer>();
        auto *close_btn = new wxButton(&dlg, wxID_OK, _("Close"));
        btn_sizer->AddButton(close_btn);
        btn_sizer->Realize();
        sizer->Add(btn_sizer.release(), 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, button_padding);

        dlg.SetSizer(sizer.release());
        dlg.ShowModal();
        return {};
    } catch (const std::bad_alloc &) {
        return std::unexpected(LicenceDialogError::allocation_failure);
    } catch (...) {
        return std::unexpected(LicenceDialogError::display_failure);
    }
}

void MainFrame::on_licence_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (const auto result = show_licence_dialog(this); !result) {
        spdlog::error("{}", to_string(result.error()));
    }
}

void MainFrame::on_user_prompt_submitted(wxCommandEvent &event) noexcept {
    if (m_history_manager_ptr == nullptr) {
        return;
    }

    const std::string prompt_text = event.GetString().ToStdString(wxConvUTF8);
    if (prompt_text.empty()) {
        return;
    }

    if (m_current_session_id.empty()) {
        const std::string default_title = prompt_text.length() > MAX_SESSION_TITLE_LENGTH
                                              ? prompt_text.substr(0UZ, MAX_SESSION_TITLE_LENGTH) +
                                                    "..."
                                              : prompt_text;

        const auto new_session =
            m_history_manager_ptr->CreateSession(default_title, m_current_session_params);
        m_current_session_id = new_session.m_session_id;

        if (m_chat_panel_ptr != nullptr) {
            m_chat_panel_ptr->set_session_id(m_current_session_id);
            m_chat_panel_ptr->set_session_parameters(m_current_session_params);
        }

        if (m_sidebar_panel_ptr != nullptr) {
            m_sidebar_panel_ptr->populate_sidebar();
            m_sidebar_panel_ptr->select_session_by_id(m_current_session_id);
        }
    }

    core::Message user_msg;
    user_msg.m_id = engine::storage::HistoryManager::GenerateUuidString();
    user_msg.m_role = core::MessageRole::User;
    user_msg.m_content = prompt_text;
    user_msg.m_timestamp = engine::storage::HistoryManager::GetCurrentEpoch();
    user_msg.m_is_starred = false;

    m_history_manager_ptr->AppendMessage(m_current_session_id, user_msg);

    if (m_on_prompt_submit_callback) {
        m_on_prompt_submit_callback(prompt_text);
    }
}

void MainFrame::on_new_chat_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    // Preserve custom parameters if the user tuned them before sending their first message
    const bool was_empty_thread = m_current_session_id.empty();
    m_current_session_id.clear();
    if (!was_empty_thread) {
        m_current_session_params = common::SessionParameters{};
    }

    if (m_chat_panel_ptr != nullptr) {
        core::ChatSession fresh_session{};
        fresh_session.m_metadata.m_parameters = m_current_session_params;
        m_chat_panel_ptr->load_history(fresh_session);
        m_chat_panel_ptr->focus_prompt_input();
    }
    if (m_sidebar_panel_ptr != nullptr) {
        m_sidebar_panel_ptr->clear_metrics();
    }
    update_window_title();
}

auto MainFrame::GetActiveSessionMessages() const noexcept -> std::vector<core::Message> {
    if (m_chat_panel_ptr == nullptr) {
        return {};
    }
    return m_chat_panel_ptr->get_active_session().m_messages;
}

void MainFrame::on_export_session_action(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_chat_panel_ptr == nullptr) {
        return;
    }

    const auto &active_session = m_chat_panel_ptr->get_active_session();

    wxDirDialog dir_dialog(this, _("Select Export Directory"), wxGetHomeDir(),
                           wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dir_dialog.ShowModal() != wxID_OK) {
        return;
    }

    const std::filesystem::path target_dir = dir_dialog.GetPath().ToStdString(wxConvUTF8);

    malama::engine::export_sys::ExportEngine engine;
    const auto result = engine.export_session(active_session, target_dir,
                                              malama::engine::export_sys::ExportFormat::Markdown);

    if (result.has_value()) {
        wxLogMessage(_("Successfully exported thread to: %s"),
                     wxString::FromUTF8(result.value().string()));
    } else {
        wxLogError(_("Export failed with error code: %d"), static_cast<int>(result.error()));
    }
}

}  // namespace malama::ui
