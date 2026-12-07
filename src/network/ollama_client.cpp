// /////////////////////////////////////////////////////////////////////////////
// Name:        src/network/ollama_client.cpp
// Purpose:     Implements stackless awaitable loops with chunk parsing boundaries
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-07-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/ollama_client.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <format>
#include <glaze/glaze.hpp>
#include <limits>
#include <spdlog/spdlog.h>
#include <utility>

#include "common/constants.hpp"
#include "network/ollama_requests.hpp"

namespace malama::network {

namespace {

struct StreamingGuard final {
    std::atomic<bool> &m_flag;
    std::mutex &m_stream_mtx;
    std::weak_ptr<boost::beast::tcp_stream> &m_stream_ref;

    ~StreamingGuard() noexcept {
        {
            std::lock_guard<std::mutex> lock(m_stream_mtx);
            m_stream_ref.reset();
        }
        m_flag.store(false, std::memory_order_release);
    }
};

}  // namespace

OllamaClient::OllamaClient(std::string host_name, std::string port_number) noexcept
    : m_host(std::move(host_name)),
      m_port(std::move(port_number)),
      m_work_guard(boost::asio::make_work_guard(m_io_context)),
      m_worker_thread([this]() { m_io_context.run(); }) {}

OllamaClient::~OllamaClient() noexcept {
    TriggerActiveGenerationCancellation();
    m_work_guard.reset();
    m_io_context.stop();
    if (m_worker_thread.joinable()) {
        m_worker_thread.join();
    }
}

auto OllamaClient::GetExecutor() noexcept -> boost::asio::io_context::executor_type {
    return m_io_context.get_executor();
}

void OllamaClient::UpdateEndpoint(std::string host_name, std::string port_number) noexcept {
    std::lock_guard<std::mutex> lock(m_endpoint_mutex);
    m_host = std::move(host_name);
    m_port = std::move(port_number);
}

void OllamaClient::TriggerActiveGenerationCancellation() noexcept {
    m_cancellation_requested.store(true, std::memory_order_release);

    std::shared_ptr<boost::beast::tcp_stream> stream_ptr;
    {
        std::lock_guard<std::mutex> lock(m_stream_mutex);
        stream_ptr = m_active_stream.lock();
    }
    if (stream_ptr != nullptr) {
        boost::asio::post(m_io_context, [stream = std::move(stream_ptr)]() {
            boost::system::error_code ignore_err;
            stream->socket().cancel(ignore_err);
            stream->socket().close(ignore_err);
        });
    }
}

auto OllamaClient::PrepareHttpRequest(std::string model_name,
                                      const std::vector<core::Message> &history,
                                      std::string prompt_text,
                                      const common::SessionParameters &params,
                                      std::vector<std::string> images_payload,
                                      std::string_view host_header) const noexcept
    -> std::expected<boost::beast::http::request<boost::beast::http::string_body>,
                     common::NetworkError> {
    std::vector<ChatMessagePayload> chat_messages;
    chat_messages.reserve(history.size() + 2UZ);

    if (!params.m_system_prompt.empty()) {
        chat_messages.push_back(ChatMessagePayload{
            .m_role = "system", .m_content = params.m_system_prompt, .m_images = std::nullopt});
    }

    for (const auto &msg : history) {
        std::string role;
        switch (msg.m_role) {
            case core::MessageRole::User:
                role = "user";
                break;
            case core::MessageRole::Assistant:
                role = "assistant";
                break;
            case core::MessageRole::System:
                role = "system";
                break;
        }
        chat_messages.push_back(ChatMessagePayload{
            .m_role = std::move(role), .m_content = msg.m_content, .m_images = std::nullopt});
    }

    std::optional<std::vector<std::string>> user_images = std::nullopt;
    if (!images_payload.empty()) {
        user_images = std::move(images_payload);
    }

    chat_messages.push_back(ChatMessagePayload{.m_role = "user",
                                               .m_content = std::move(prompt_text),
                                               .m_images = std::move(user_images)});

    OllamaChatRequest payload{.m_model = std::move(model_name),
                              .m_messages = std::move(chat_messages),
                              .m_stream = true,
                              .m_options = {.m_temperature = params.m_temperature,
                                            .m_top_p = params.m_top_p,
                                            .m_top_k = params.m_top_k,
                                            .m_repeat_penalty = params.m_repeat_penalty,
                                            .m_num_ctx = params.m_num_ctx}};

    std::string json_body;
    const auto write_error =
        glz::write<glz::opts{.skip_null_members = true}>(payload, json_body);
    if (write_error) {
        spdlog::error("Glaze failed to serialize OllamaChatRequest payload.");
        return std::unexpected(common::NetworkError::InvalidResponse);
    }

    spdlog::debug(
        "Dispatching /api/chat: model={}, messages={}, temp={:.2f}, top_p={:.2f}, top_k={}, "
        "repeat_penalty={:.2f}, num_ctx={}, system_prompt_len={}",
        payload.m_model, payload.m_messages.size(), params.m_temperature, params.m_top_p,
        params.m_top_k, params.m_repeat_penalty, params.m_num_ctx,
        params.m_system_prompt.size());

    boost::beast::http::request<boost::beast::http::string_body> request_packet{
        boost::beast::http::verb::post, std::string(constants::ollama_chat_path),
        constants::http_version_1_1};
    request_packet.set(boost::beast::http::field::host, std::string(host_header));
    request_packet.set(boost::beast::http::field::content_type, "application/json");
    request_packet.body() = std::move(json_body);
    request_packet.prepare_payload();

    return request_packet;
}

void OllamaClient::ProcessLine(std::string_view line_view,
                               const std::function<void(std::string_view)> &token_callback,
                               common::StreamStats &stats) noexcept {
    while (!line_view.empty() && (line_view.back() == '\r' || line_view.back() == ' ')) {
        line_view.remove_suffix(1UZ);
    }
    if (line_view.empty() || line_view.front() != '{') {
        return;
    }

    ResponseChunk chunk{};
    const auto parser_error =
        glz::read<glz::opts{.error_on_unknown_keys = false}>(chunk, line_view);

    if (parser_error) {
        spdlog::warn("Failed to parse Ollama stream JSON frame.");
        return;
    }

    if (!chunk.m_error.empty()) {
        stats.m_has_error = true;
        stats.m_error_message = chunk.m_error;
        spdlog::error("Ollama returned error payload: {}", chunk.m_error);
        return;
    }

    if (!chunk.m_message.m_content.empty() && token_callback) {
        token_callback(chunk.m_message.m_content);
    }

    if (chunk.m_done) {
        stats.m_is_final = true;
        stats.m_eval_count = chunk.m_eval_count;
        stats.m_eval_duration_ns = chunk.m_eval_duration;
        stats.m_prompt_eval_count = chunk.m_prompt_eval_count;
    }
}

void OllamaClient::ParseStreamAccumulator(
    const std::function<void(std::string_view)> &token_callback,
    common::StreamStats &stats) noexcept {
    std::size_t newline_position = 0UZ;
    while ((newline_position = m_residual_line_accumulator.find('\n', m_accumulator_read_offset)) !=
           std::string::npos) {
        const std::string_view line_view(
            m_residual_line_accumulator.data() + m_accumulator_read_offset,
            newline_position - m_accumulator_read_offset);
        ProcessLine(line_view, token_callback, stats);
        m_accumulator_read_offset = newline_position + 1UZ;
    }

    // Compact only once caught up (or when consumed prefix is large) to avoid O(N^2) shifts
    if (m_accumulator_read_offset == m_residual_line_accumulator.size()) {
        m_residual_line_accumulator.clear();
        m_accumulator_read_offset = 0UZ;
    } else if (m_accumulator_read_offset > 4096UZ) {
        m_residual_line_accumulator.erase(0UZ, m_accumulator_read_offset);
        m_accumulator_read_offset = 0UZ;
    }
}

auto OllamaClient::ExecuteStreamTask(std::string model_name,
                                     const std::vector<core::Message> &history,
                                     std::string prompt_text, common::SessionParameters params,
                                     std::vector<std::string> images_payload,
                                     std::function<void(std::string_view)> token_callback) noexcept
    -> boost::cobalt::task<std::expected<common::StreamStats, common::NetworkError>> {
    if (m_is_streaming.exchange(true, std::memory_order_acq_rel)) {
        spdlog::warn("Rejected concurrent stream request while generation is already active.");
        co_return std::unexpected(common::NetworkError::HostUnreachable);
    }

    StreamingGuard guard{m_is_streaming, m_stream_mutex, m_active_stream};

    m_cancellation_requested.store(false, std::memory_order_release);
    m_residual_line_accumulator.clear();
    m_accumulator_read_offset = 0UZ;

    std::string target_host;
    std::string target_port;
    {
        std::lock_guard<std::mutex> lock(m_endpoint_mutex);
        target_host = m_host;
        target_port = m_port;
    }

    auto request_expected = PrepareHttpRequest(std::move(model_name), history,
                                               std::move(prompt_text), params,
                                               std::move(images_payload), target_host);
    if (!request_expected.has_value()) {
        co_return std::unexpected(request_expected.error());
    }

    auto executor = co_await boost::asio::this_coro::executor;
    boost::asio::ip::tcp::resolver resolver(executor);

    auto [resolve_err, endpoints] =
        co_await resolver.async_resolve(target_host, target_port, boost::asio::as_tuple);
    if (resolve_err) {
        spdlog::error("Failed to resolve Ollama host '{}:{}': {}", target_host, target_port,
                      resolve_err.message());
        co_return std::unexpected(common::NetworkError::HostUnreachable);
    }

    auto stream_ptr = std::make_shared<boost::beast::tcp_stream>(executor);
    {
        std::lock_guard<std::mutex> lock(m_stream_mutex);
        m_active_stream = stream_ptr;
    }

    stream_ptr->expires_after(std::chrono::seconds(constants::NETWORK_CONNECT_TIMEOUT_SEC));
    auto [connect_err, connected_endpoint] =
        co_await stream_ptr->async_connect(endpoints, boost::asio::as_tuple);
    if (connect_err) {
        spdlog::error("Failed to connect to Ollama at '{}:{}': {}", target_host, target_port,
                      connect_err.message());
        co_return std::unexpected(common::NetworkError::HostUnreachable);
    }

    stream_ptr->expires_after(std::chrono::seconds(constants::NETWORK_WRITE_TIMEOUT_SEC));
    auto [write_err, bytes_written] = co_await boost::beast::http::async_write(
        *stream_ptr, request_expected.value(), boost::asio::as_tuple);
    if (write_err) {
        if (m_cancellation_requested.load(std::memory_order_acquire)) {
            co_return std::unexpected(common::NetworkError::ExecutionCancelled);
        }
        spdlog::error("HTTP write to Ollama failed: {}", write_err.message());
        co_return std::unexpected(common::NetworkError::StreamInterrupted);
    }

    boost::beast::flat_buffer read_buffer;
    boost::beast::http::response_parser<boost::beast::http::string_body> response_parser;
    response_parser.body_limit(std::numeric_limits<std::uint64_t>::max());

    stream_ptr->expires_after(std::chrono::seconds(constants::NETWORK_READ_TIMEOUT_SEC));
    auto [header_err, header_bytes] = co_await boost::beast::http::async_read_header(
        *stream_ptr, read_buffer, response_parser, boost::asio::as_tuple);
    if (header_err) {
        if (m_cancellation_requested.load(std::memory_order_acquire)) {
            co_return std::unexpected(common::NetworkError::ExecutionCancelled);
        }
        spdlog::error("HTTP header read from Ollama failed: {}", header_err.message());
        co_return std::unexpected(common::NetworkError::InvalidResponse);
    }

    const unsigned status_code = response_parser.get().result_int();
    common::StreamStats stats{};

    while (!response_parser.is_done()) {
        if (m_cancellation_requested.load(std::memory_order_acquire)) {
            stats.m_was_cancelled = true;
            if (token_callback) {
                token_callback("\n\n*[Generation stopped by user.]*");
            }
            boost::system::error_code close_err;
            stream_ptr->socket().close(close_err);
            break;
        }

        stream_ptr->expires_after(std::chrono::seconds(constants::NETWORK_READ_TIMEOUT_SEC));
        auto [read_error, bytes_transferred] = co_await boost::beast::http::async_read_some(
            *stream_ptr, read_buffer, response_parser, boost::asio::as_tuple);

        if (bytes_transferred > 0UZ) {
            auto &body_chunk = response_parser.get().body();
            if (!body_chunk.empty()) {
                m_residual_line_accumulator.append(body_chunk);
                body_chunk.clear();
                ParseStreamAccumulator(token_callback, stats);
            }
        }

        if (read_error == boost::beast::http::error::need_buffer) {
            continue;
        }
        if (read_error == boost::beast::http::error::end_of_stream) {
            break;
        }
        if (read_error) {
            if (m_cancellation_requested.load(std::memory_order_acquire)) {
                stats.m_was_cancelled = true;
                break;
            }
            spdlog::error("Ollama stream read interrupted: {}", read_error.message());
            co_return std::unexpected(common::NetworkError::StreamInterrupted);
        }
    }

    // Flush any remaining trailing JSON frame without a terminating newline
    if (m_accumulator_read_offset < m_residual_line_accumulator.size()) {
        const std::string_view trailing(
            m_residual_line_accumulator.data() + m_accumulator_read_offset,
            m_residual_line_accumulator.size() - m_accumulator_read_offset);
        ProcessLine(trailing, token_callback, stats);
    }
    m_residual_line_accumulator.clear();
    m_accumulator_read_offset = 0UZ;

    if (status_code >= 400U) {
        stats.m_has_error = true;
        if (stats.m_error_message.empty()) {
            stats.m_error_message = std::format("Ollama HTTP error {}", status_code);
        }
        spdlog::error("Ollama returned HTTP {}: {}", status_code, stats.m_error_message);
        co_return stats;
    }

    co_return stats;
}

}  // namespace malama::network
