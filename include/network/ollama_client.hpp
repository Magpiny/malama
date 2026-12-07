// /////////////////////////////////////////////////////////////////////////////
// Name:        include/network/ollama_client.hpp
// Purpose:     Asynchronous Cobalt-driven HTTP communication controller
// Author:      Wanjare <wanjare@magpiny.dev>
// Created:     2026-07-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>
#include <boost/cobalt/task.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "common/types.hpp"
#include "core/models.hpp"

namespace malama::network {

/**
 * @brief Nested message object inside each streamed /api/chat response line.
 */
struct ResponseMessage final {
    std::string m_role{};
    std::string m_content{};
    struct glaze {
        using Type = ResponseMessage;
        static constexpr auto value =
            glz::object("role", &Type::m_role, "content", &Type::m_content);
    };
};

/**
 * @brief Inbound response frame chunk received from Ollama /api/chat.
 *        Captures both streamed token text and final ground-truth timing telemetry.
 */
struct ResponseChunk final {
    ResponseMessage m_message{};
    bool m_done{false};
    std::uint64_t m_eval_count{0ULL};
    std::uint64_t m_eval_duration{0ULL};
    std::uint64_t m_prompt_eval_count{0ULL};
    std::string m_error{};

    struct glaze {
        using Type = ResponseChunk;
        static constexpr auto value =
            glz::object("message", &Type::m_message, "done", &Type::m_done, "eval_count",
                        &Type::m_eval_count, "eval_duration", &Type::m_eval_duration,
                        "prompt_eval_count", &Type::m_prompt_eval_count, "error", &Type::m_error);
    };
};

/**
 * @brief Asynchronous HTTP network client driving local Ollama socket streaming operations.
 */
class OllamaClient final {
   public:
    explicit OllamaClient(std::string host_name, std::string port_number) noexcept;
    ~OllamaClient() noexcept;

    OllamaClient(const OllamaClient &) = delete;
    auto operator=(const OllamaClient &) -> OllamaClient & = delete;
    OllamaClient(OllamaClient &&) noexcept = delete;
    auto operator=(OllamaClient &&) noexcept -> OllamaClient & = delete;

    [[nodiscard]] auto GetExecutor() noexcept -> boost::asio::io_context::executor_type;

    /// Dynamically updates target Ollama host and port (thread-safe).
    void UpdateEndpoint(std::string host_name, std::string port_number) noexcept;

    auto ExecuteStreamTask(std::string model_name, const std::vector<core::Message> &history,
                           std::string prompt_text, common::SessionParameters params,
                           std::vector<std::string> images_payload,
                           std::function<void(std::string_view)> token_callback) noexcept
        -> boost::cobalt::task<std::expected<common::StreamStats, common::NetworkError>>;

    /// Thread-safe cancellation of any in-flight HTTP stream.
    void TriggerActiveGenerationCancellation() noexcept;

   private:
    [[nodiscard]] auto PrepareHttpRequest(std::string model_name,
                                          const std::vector<core::Message> &history,
                                          std::string prompt_text,
                                          const common::SessionParameters &params,
                                          std::vector<std::string> images_payload,
                                          std::string_view host_header) const noexcept
        -> std::expected<boost::beast::http::request<boost::beast::http::string_body>,
                         common::NetworkError>;

    void ParseStreamAccumulator(const std::function<void(std::string_view)> &token_callback,
                                common::StreamStats &stats) noexcept;

    void ProcessLine(std::string_view line_view,
                     const std::function<void(std::string_view)> &token_callback,
                     common::StreamStats &stats) noexcept;

    boost::asio::io_context m_io_context{};
    mutable std::mutex m_endpoint_mutex{};
    std::string m_host{};
    std::string m_port{};

    std::atomic<bool> m_is_streaming{false};
    std::atomic<bool> m_cancellation_requested{false};
    std::string m_residual_line_accumulator{};
    std::size_t m_accumulator_read_offset{0UZ};

    std::mutex m_stream_mutex{};
    std::weak_ptr<boost::beast::tcp_stream> m_active_stream{};

    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> m_work_guard;
    std::thread m_worker_thread{};
};

}  // namespace malama::network
