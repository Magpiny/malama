// /////////////////////////////////////////////////////////////////////////////
// Name:        include/engine/markdown/syntax_registry.hpp
// Purpose:     Pluggable, zero-copy grammar definitions for syntax highlighting
// Author:      Wanjare S. <samuewanjare@protonmail.com>
// Created:     2026-06-12
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <boost/regex.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace malama::engine::markdown {

// Maps a regex pattern to an intermediate replacement containing control characters
struct SyntaxRule final {
    std::string m_pattern_string;
    boost::regex m_compiled_pattern;
    std::string m_replacement_format;
};

// Represents a complete grammar definition for a language
struct LanguageSyntax final {
    std::string m_name;
    std::vector<SyntaxRule> m_rules;
};

// Zero-copy centralized grammar manager backed by a process-wide static registry
class SyntaxRegistry final {
   public:
    SyntaxRegistry() = default;
    ~SyntaxRegistry() = default;

    static auto LoadFromJson(const std::string &filepath) -> bool;

    [[nodiscard]] static auto GetSyntaxFor(std::string_view lang_id) noexcept
        -> const LanguageSyntax *;
};

}  // namespace malama::engine::markdown
