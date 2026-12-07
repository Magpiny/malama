/////////////////////////////////////////////////////////////////////////////
// Name:        src/main.cpp
// Purpose:     Main application entry point for malama native client
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-12
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
/////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <new>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>
#include <wx/image.h>
#include <wx/imagjpeg.h>
#include <wx/imagpng.h>
#include <wx/wx.h>

#include "common/constants.hpp"
#include "common/types.hpp"
#include "config/config_manager.hpp"
#include "network/ollama_client.hpp"
#include "network/stream_worker.hpp"
#include "ui/main_frame.hpp"

#if defined(__WXGTK__)
#include <glib.h>
#endif

namespace malama {

class MalamaApp final : public wxApp {
   public:
    explicit MalamaApp() = default;
    ~MalamaApp() override = default;

    MalamaApp(const MalamaApp &) = delete;
    auto operator=(const MalamaApp &) -> MalamaApp & = delete;
    MalamaApp(MalamaApp &&) noexcept = delete;
    auto operator=(MalamaApp &&) noexcept -> MalamaApp & = delete;

    [[nodiscard]] bool OnInit() override {
        // Load only PNG and JPEG handlers instead of wxInitAllImageHandlers() to cut startup RAM
        wxImage::AddHandler(new wxPNGHandler);
        wxImage::AddHandler(new wxJPEGHandler);

        SetAppName("malama");
        SetAppDisplayName("Malama");

#if defined(__WXGTK__)
        g_set_prgname("malama");
#endif

#if defined(__WXMSW__)
        wxIcon icon(wxT("malama.png"), wxBITMAP_TYPE_PNG);
        SetIcon(icon);
#endif

        spdlog::set_level(spdlog::level::debug);
        spdlog::info("Initializing malama v{}...", constants::app_version);

        auto &confmgr = config::ConfigManager::get_instance();
        confmgr.load_config();
        const auto app_config = confmgr.get_config();

        Bind(ui::EVT_MALAMA_TOKEN, &MalamaApp::OnTokenReceived, this);
        Bind(ui::EVT_MALAMA_STREAM_DONE, &MalamaApp::OnStreamCompleted, this);

        auto client_ptr = std::make_unique<network::OllamaClient>(app_config.m_engine.m_host,
                                                                  app_config.m_engine.m_port);
        m_worker_ptr = std::make_unique<network::StreamWorker>(std::move(client_ptr));

        // Propagate host/port updates live without requiring an app restart
        confmgr.register_observer([this](const config::AppConfig &updated_cfg) {
            if (m_worker_ptr != nullptr) {
                m_worker_ptr->UpdateEndpoint(updated_cfg.m_engine.m_host,
                                             updated_cfg.m_engine.m_port);
            }
        });

        auto *frame_ptr = new (std::nothrow) ui::MainFrame(
            "Malama", wxDefaultPosition,
            wxSize(constants::default_window_width, constants::default_window_height),
            [this](const std::string &user_prompt) {
                auto *current_frame_ptr = dynamic_cast<ui::MainFrame *>(GetTopWindow());
                if (m_worker_ptr == nullptr || current_frame_ptr == nullptr) {
                    return;
                }

                current_frame_ptr->BeginGenerationUI();
                const auto current_config = config::ConfigManager::get_instance().get_config();

                auto full_history = current_frame_ptr->GetActiveSessionMessages();
                std::vector<core::Message> history_without_current_turn;
                if (!full_history.empty()) {
                    history_without_current_turn.assign(full_history.begin(),
                                                        full_history.end() - 1);
                }

                m_worker_ptr->InitializeGeneration(
                    current_config.m_engine.m_active_model, user_prompt,
                    history_without_current_turn, current_frame_ptr->GetActiveSessionParameters(),
                    [](std::string_view parsed_token) {
                        auto *event_ptr = new (std::nothrow) wxThreadEvent(ui::EVT_MALAMA_TOKEN);
                        if (event_ptr != nullptr) {
                            event_ptr->SetString(
                                wxString::FromUTF8(parsed_token.data(), parsed_token.size()));
                            wxQueueEvent(wxTheApp, event_ptr);
                        }
                    },
                    [](const common::StreamStats &stats) {
                        auto *done_event =
                            new (std::nothrow) wxThreadEvent(ui::EVT_MALAMA_STREAM_DONE);
                        if (done_event != nullptr) {
                            done_event->SetPayload(stats);
                            wxQueueEvent(wxTheApp, done_event);
                        }
                    });
            },
            [this]() {
                if (m_worker_ptr != nullptr) {
                    m_worker_ptr->CancelActiveGeneration();
                }
            });

        if (frame_ptr == nullptr) {
            return false;
        }

        frame_ptr->Show(true);
        return true;
    }

   private:
    void OnTokenReceived(wxThreadEvent &event) {
        if (auto *frame_ptr = dynamic_cast<ui::MainFrame *>(GetTopWindow());
            frame_ptr != nullptr) {
            frame_ptr->AppendToken(event.GetString().ToStdString(wxConvUTF8));
        }
    }

    void OnStreamCompleted(wxThreadEvent &event) {
        if (auto *frame_ptr = dynamic_cast<ui::MainFrame *>(GetTopWindow());
            frame_ptr != nullptr) {
            const auto stats = event.GetPayload<common::StreamStats>();
            frame_ptr->FinalizeAssistantResponse(stats);
        }
    }

    std::unique_ptr<network::StreamWorker> m_worker_ptr;
};

}  // namespace malama

wxIMPLEMENT_APP(malama::MalamaApp);
