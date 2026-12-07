// /////////////////////////////////////////////////////////////////////////////
// Name:        include/common/types.hpp
// Purpose:     Core type definitions and scoped error matrices for malama
// Author:      Wanjare <samuelwanjare@protonmail.com>
// Created:     2026-06-06
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>
#include <vector>

#include "common/constants.hpp"
#include "core/models.hpp"

namespace malama::common {

// Optimized: Explicitly pinned to 1 byte to minimize structure allocation overheads
enum class AuthorRole : std::uint8_t { System, User, Assistant };

// Optimized: Explicitly pinned to 1 byte for non-throwing return paths
enum class ConfigError : std::uint8_t {
    FileNotFound,
    PermissionDenied,
    InvalidJsonSyntax,
    SchemaMismatch
};

// Explicitly pinned to 1 byte network failure classification
enum class NetworkError : std::uint8_t {
    HostUnreachable,
    InvalidResponse,
    StreamInterrupted,
    ExecutionCancelled
};

struct Message {
    AuthorRole m_role;
    std::string m_content;
};

struct ModelInfo {
    std::string m_name;
    std::string m_details;
    std::size_t m_parameter_size{0UZ};
};

struct Session {
    std::string m_uuid;
    std::string m_title;
    std::vector<Message> m_historical_chain;
};

struct AppSettings {
    std::string m_ollama_endpoint{constants::default_ollama_endpoint};
    std::string m_fallback_model{constants::fallback_model_name};
    std::size_t m_context_window_limit{constants::default_context_window_limit};
    bool m_stream_tokens{true};
};

/// Single source of truth for per-session inference parameters.
using SessionParameters = core::ModelParameters;

/// Final / streaming telemetry reported by Ollama's /api/chat stream.
struct StreamStats final {
    std::uint64_t m_eval_count{0ULL};
    std::uint64_t m_eval_duration_ns{0ULL};
    std::uint64_t m_prompt_eval_count{0ULL};
    bool m_is_final{false};
    bool m_has_error{false};
    bool m_was_cancelled{false};
    std::string m_error_message{};
};

}  // namespace malama::common
