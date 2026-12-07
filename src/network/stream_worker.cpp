// /////////////////////////////////////////////////////////////////////////////
// Name:        src/network/stream_worker.cpp
// Purpose:     Drives Cobalt task execution loops cleanly with zero threads leaked
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-11
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later
#include "network/stream_worker.hpp"

#include <boost/asio/detached.hpp>
#include <boost/cobalt/spawn.hpp>
#include <boost/cobalt/task.hpp>
#include <spdlog/spdlog.h>
#include <string>
#include <utility>

#include "config/config_manager.hpp"
#include "network/base64.hpp"

namespace malama::network {

namespace {

inline constexpr std::string_view think_open_tag = "<think>";
inline constexpr std::string_view think_close_tag = "</think>";

[[nodiscard]] auto network_error_to_string(common::NetworkError err) noexcept -> std::string {
    switch (err) {
        case common::NetworkError::HostUnreachable:
            return "Unable to reach Ollama server. Check host/port and ensure Ollama is running.";
        case common::NetworkError::InvalidResponse:
            return "Received an invalid response from Ollama.";
        case common::NetworkError::StreamInterrupted:
            return "Connection to Ollama was interrupted during generation.";
        case common::NetworkError::ExecutionCancelled:
            return "Generation cancelled by user.";
    }
    return "Unknown network error.";
}

auto RunCobaltTask(OllamaClient *client_ptr, std::string model_name,
                   std::vector<core::Message> history, std::string prompt_text,
                   common::SessionParameters params, std::vector<std::string> images_payload,
                   bool thinking_enabled, std::function<void(std::string_view)> token_callback,
                   std::function<void(const common::StreamStats &)> completion_callback)
    -> boost::cobalt::task<void> {
    bool is_inside_thinking_block = false;

    const auto result = co_await client_ptr->ExecuteStreamTask(
        std::move(model_name), history, std::move(prompt_text), std::move(params),
        std::move(images_payload),
        [&token_callback, thinking_enabled, &is_inside_thinking_block](std::string_view token) {
            if (!token_callback || token.empty()) {
                return;
            }
            if (thinking_enabled) {
                token_callback(token);
                return;
            }

            std::string_view remaining = token;
            while (!remaining.empty()) {
                if (!is_inside_thinking_block) {
                    const std::size_t open_pos = remaining.find(think_open_tag);
                    if (open_pos == std::string_view::npos) {
                        token_callback(remaining);
                        break;
                    }
                    if (open_pos > 0UZ) {
                        token_callback(remaining.substr(0UZ, open_pos));
                    }
                    remaining.remove_prefix(open_pos + think_open_tag.size());
                    is_inside_thinking_block = true;
                } else {
                    const std::size_t close_pos = remaining.find(think_close_tag);
                    if (close_pos == std::string_view::npos) {
                        break;
                    }
                    remaining.remove_prefix(close_pos + think_close_tag.size());
                    is_inside_thinking_block = false;
                }
            }
        });

    common::StreamStats final_stats{};
    if (result.has_value()) {
        final_stats = result.value();
    } else {
        final_stats.m_was_cancelled = (result.error() == common::NetworkError::ExecutionCancelled);
        if (!final_stats.m_was_cancelled) {
            final_stats.m_has_error = true;
            final_stats.m_error_message = network_error_to_string(result.error());
        }
    }
    final_stats.m_is_final = true;

    if (completion_callback) {
        completion_callback(final_stats);
    }
    co_return;
}

}  // namespace

StreamWorker::StreamWorker(std::unique_ptr<OllamaClient> client_ptr) noexcept
    : m_client_ptr(std::move(client_ptr)) {}

auto StreamWorker::InitializeGeneration(
    std::string_view model_name, std::string_view prompt_text,
    const std::vector<core::Message> &history_context, common::SessionParameters params,
    std::function<void(std::string_view)> token_callback,
    std::function<void(const common::StreamStats &)> completion_callback) noexcept -> void {
    spdlog::debug("Cobalt stream task initialized for model '{}'.", model_name);
    const auto app_config = config::ConfigManager::get_instance().get_config();
    const bool thinking_enabled = app_config.m_engine.m_thinking_enabled;
    auto images_payload = malama::network::ImageTransit::MovePendingImages();

    if (m_client_ptr != nullptr) {
        boost::cobalt::spawn(
            m_client_ptr->GetExecutor(),
            RunCobaltTask(m_client_ptr.get(), std::string(model_name),
                          std::vector<core::Message>(history_context), std::string(prompt_text),
                          std::move(params), std::move(images_payload), thinking_enabled,
                          std::move(token_callback), std::move(completion_callback)),
            boost::asio::detached);
    }
}

void StreamWorker::CancelActiveGeneration() noexcept {
    if (m_client_ptr != nullptr) {
        m_client_ptr->TriggerActiveGenerationCancellation();
    }
}

void StreamWorker::UpdateEndpoint(std::string host_name, std::string port_number) noexcept {
    if (m_client_ptr != nullptr) {
        m_client_ptr->UpdateEndpoint(std::move(host_name), std::move(port_number));
    }
}

}  // namespace malama::network
