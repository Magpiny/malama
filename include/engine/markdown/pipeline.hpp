// /////////////////////////////////////////////////////////////////////////////
// Name:        include/engine/markdown/pipeline.hpp
// Purpose:     Decoupled markdown-to-HTML rendering pipeline header
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-07-01
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "config/config_manager.hpp"
#include "engine/markdown/token.hpp"

namespace malama::engine::markdown {

struct ListStatePair final {
    std::reference_wrapper<bool> m_is_active;
    std::reference_wrapper<bool> m_is_alternative;
};

class Pipeline final {
   public:
    explicit Pipeline(config::AppearanceConfig theme) noexcept;
    ~Pipeline() = default;

    Pipeline(const Pipeline &) = default;
    auto operator=(const Pipeline &) -> Pipeline & = default;
    Pipeline(Pipeline &&) noexcept = default;
    auto operator=(Pipeline &&) noexcept -> Pipeline & = default;

    /// Updates active theme configuration without reconstructing the pipeline.
    void set_theme(config::AppearanceConfig theme) noexcept;

    /**
     * @brief Renders raw Markdown to wxHtmlWindow-compatible HTML.
     * @param raw_markdown Input Markdown text.
     * @param code_blocks_out Optional sink receiving raw code blocks indexed by ID for
     *        compact malama://copy_code:<id> links (avoids 4x hex HTML bloat).
     * @param cache_fragments Set to false while actively streaming tokens to prevent
     *        partial-snapshot cache pollution.
     */
    [[nodiscard]] auto process(std::string_view raw_markdown,
                               std::vector<std::string> *code_blocks_out = nullptr,
                               bool cache_fragments = true) const -> std::string;

   private:
    [[nodiscard]] static auto tokenize(std::string_view text_content) -> std::vector<Token>;

    [[nodiscard]] auto decorate_inline_text(std::string_view text_content,
                                            bool cache_fragments) const -> std::string;

    [[nodiscard]] auto decorate_code_block(std::string_view code, const std::string &lang,
                                           std::vector<std::string> *code_blocks_out,
                                           bool cache_fragments) const -> std::string;

    [[nodiscard]] auto emit(const std::vector<Token> &tokens,
                            std::vector<std::string> *code_blocks_out,
                            bool cache_fragments) const -> std::string;

    void handle_header(const Token &token_ref, std::string &html_output,
                       std::string_view size_modifier, bool cache_fragments) const;

    void handle_list(const Token &token_ref, std::string &html_output, ListStatePair flags,
                     std::string_view list_tag, bool cache_fragments) const;

    void handle_paragraph(const Token &token_ref, std::string &html_output,
                          bool cache_fragments) const;

    void handle_blockquote(const Token &token_ref, std::string &html_output,
                           bool cache_fragments) const;

    void handle_code_block(const Token &token_ref, std::string &html_output,
                           std::vector<std::string> *code_blocks_out,
                           bool cache_fragments) const;

    static void handle_divider(std::string &html_output);

    auto scan_and_emit_table(const std::vector<Token> &tokens, std::size_t &current_idx,
                             std::string &html_output,
                             const std::function<void()> &close_active_lists,
                             bool cache_fragments) const -> bool;

    config::AppearanceConfig m_theme;
};

}  // namespace malama::engine::markdown
