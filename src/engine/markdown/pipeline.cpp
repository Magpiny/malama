// /////////////////////////////////////////////////////////////////////////////
// Name:        src/engine/markdown/pipeline.cpp
// Purpose:     Markdown-to-HTML rendering pipeline with byte-bounded fragment
//              caching, full inline character/tag support, and indexed code blocks.
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-07-01
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "engine/markdown/pipeline.hpp"

#include <algorithm>
#include <array>
#include <boost/regex.hpp>
#include <cctype>
#include <cstdint>
#include <format>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "engine/markdown/syntax_registry.hpp"

namespace malama::engine::markdown {

namespace local_constants {
constexpr std::size_t step_past_delimiter = 1UZ;
constexpr std::size_t structural_zero_index = 0UZ;
constexpr std::size_t minimum_valid_table_rows = 2UZ;
constexpr std::size_t minimum_divider_length = 3UZ;

constexpr std::string_view break_line_marker = "\n";
constexpr std::string_view spaces_accumulation = " ";
constexpr std::string_view horizontal_rule_tag = "<hr>";
constexpr std::string_view paragraph_start_tag = "<p>";
constexpr std::string_view paragraph_close_tag = "</p>";
constexpr std::string_view unordered_list_tag = "ul";
constexpr std::string_view ordered_list_tag = "ol";
constexpr std::string_view header_1_size = "+2";
constexpr std::string_view header_2_size = "+1";
constexpr std::string_view header_3_size = "+0";
constexpr std::string_view header_4_size = "-1";

constexpr std::string_view fence_tag = "```";
constexpr std::string_view head_6_tag = "###### ";
constexpr std::string_view head_5_tag = "##### ";
constexpr std::string_view head_4_tag = "#### ";
constexpr std::string_view head_3_tag = "### ";
constexpr std::string_view head_2_tag = "## ";
constexpr std::string_view head_1_tag = "# ";
constexpr std::string_view list_star_tag = "* ";
constexpr std::string_view list_dash_tag = "- ";
constexpr std::string_view blockquote_tag = "> ";
}  // namespace local_constants

namespace {

/// Byte-bounded + count-bounded LRU cache preventing unbounded RAM growth.
class FragmentCache final {
   public:
    static constexpr std::size_t max_entries = 256UZ;
    static constexpr std::size_t max_total_bytes = 2UZ * 1024UZ * 1024UZ;  // 2 MB hard cap

    [[nodiscard]] auto get(std::size_t key) -> std::optional<std::string> {
        const std::scoped_lock lock(m_mutex);
        auto entry_it = m_map.find(key);
        if (entry_it == m_map.end()) {
            return std::nullopt;
        }
        touch(entry_it->second.m_order_it, key);
        return entry_it->second.m_html;
    }

    void put(std::size_t key, std::string html) {
        if (html.size() > max_total_bytes / 4UZ) {
            return;  // Don't cache oversized fragments
        }
        const std::scoped_lock lock(m_mutex);
        if (m_map.contains(key)) {
            return;
        }
        while (!m_map.empty() &&
               (m_map.size() >= max_entries || m_total_bytes + html.size() > max_total_bytes)) {
            evict_oldest();
        }
        m_total_bytes += html.size();
        m_order.push_back(key);
        m_map.emplace(key,
                      Entry{.m_html = std::move(html), .m_order_it = std::prev(m_order.end())});
    }

   private:
    struct Entry final {
        std::string m_html;
        std::list<std::size_t>::iterator m_order_it;
    };

    void touch(std::list<std::size_t>::iterator &order_it, std::size_t key) {
        m_order.erase(order_it);
        m_order.push_back(key);
        order_it = std::prev(m_order.end());
    }

    void evict_oldest() {
        if (m_order.empty()) {
            return;
        }
        const std::size_t oldest_key = m_order.front();
        m_order.pop_front();
        if (const auto it = m_map.find(oldest_key); it != m_map.end()) {
            m_total_bytes -= it->second.m_html.size();
            m_map.erase(it);
        }
    }

    std::unordered_map<std::size_t, Entry> m_map;
    std::list<std::size_t> m_order;
    std::size_t m_total_bytes{0UZ};
    std::mutex m_mutex;
};

[[nodiscard]] auto inline_text_cache() -> FragmentCache & {
    static FragmentCache cache;
    return cache;
}

[[nodiscard]] auto code_block_cache() -> FragmentCache & {
    static FragmentCache cache;
    return cache;
}

inline constexpr std::size_t fnv_offset_basis = 14695981039346656037ULL;
inline constexpr std::size_t fnv_prime = 1099511628211ULL;

[[nodiscard]] auto hash_with_seed(std::string_view text, std::size_t seed) noexcept -> std::size_t {
    std::size_t hash_value = seed;
    for (const char byte_char : text) {
        const auto byte_value = static_cast<unsigned char>(byte_char);
        hash_value ^= byte_value;
        hash_value *= fnv_prime;
    }
    return hash_value;
}

[[nodiscard]] auto theme_fingerprint(const config::AppearanceConfig &theme) -> std::string {
    std::string fingerprint;
    fingerprint.reserve(64UZ);
    fingerprint += theme.m_code_string;
    fingerprint += '\x1f';
    fingerprint += theme.m_code_comment;
    fingerprint += '\x1f';
    fingerprint += theme.m_code_keyword;
    fingerprint += '\x1f';
    fingerprint += theme.m_code_bg;
    fingerprint += '\x1f';
    fingerprint += theme.m_chat_text;
    return fingerprint;
}

[[nodiscard]] auto is_divider_line(std::string_view line) noexcept -> bool {
    if (line.size() < local_constants::minimum_divider_length) {
        return false;
    }
    return std::ranges::all_of(line, [](char character) { return character == '-'; });
}

[[nodiscard]] auto is_ordered_list_line(std::string_view line, std::size_t &prefix_length) noexcept
    -> bool {
    std::size_t digit_count = 0UZ;
    while (digit_count < line.size() &&
           (std::isdigit(static_cast<unsigned char>(line[digit_count])) != 0)) {
        ++digit_count;
    }
    if (digit_count == 0UZ || line.size() < digit_count + 2UZ) {
        return false;
    }
    if (line[digit_count] != '.' || line[digit_count + 1UZ] != ' ') {
        return false;
    }
    prefix_length = digit_count + 2UZ;
    return true;
}

[[nodiscard]] auto has_table_pipe(std::string_view line) noexcept -> bool {
    std::string_view trimmed = line;
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front())) != 0) {
        trimmed.remove_prefix(1UZ);
    }
    if (trimmed.empty()) {
        return false;
    }
    for (std::size_t char_idx = 0UZ; char_idx < trimmed.size(); ++char_idx) {
        if (trimmed[char_idx] == '|' && (char_idx == 0UZ || trimmed[char_idx - 1UZ] != '\\')) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] auto is_valid_delimiter_cell(std::string_view cell_content) noexcept -> bool {
    std::string_view cell = cell_content;
    while (!cell.empty() && std::isspace(static_cast<unsigned char>(cell.front())) != 0) {
        cell.remove_prefix(1UZ);
    }
    while (!cell.empty() && std::isspace(static_cast<unsigned char>(cell.back())) != 0) {
        cell.remove_suffix(1UZ);
    }
    if (cell.empty()) {
        return false;
    }
    if (cell.front() == ':') {
        cell.remove_prefix(1UZ);
    }
    if (!cell.empty() && cell.back() == ':') {
        cell.remove_suffix(1UZ);
    }
    if (cell.empty()) {
        return false;
    }
    return std::ranges::all_of(cell, [](char symbol) { return symbol == '-'; });
}

[[nodiscard]] auto is_known_wxhtml_entity(std::string_view name) noexcept -> bool {
    static constexpr std::array<std::string_view, 71UZ> known_entities = {
        "amp",    "lt",     "gt",     "quot",   "apos",   "nbsp",   "ndash",  "mdash",  "hellip",
        "copy",   "reg",    "trade",  "times",  "divide", "plusmn", "ne",     "le",     "ge",
        "larr",   "rarr",   "uarr",   "darr",   "harr",   "lArr",   "rArr",   "hArr",   "alpha",
        "beta",   "gamma",  "delta",  "epsilon","theta",  "lambda", "mu",     "pi",     "sigma",
        "tau",    "phi",    "psi",    "omega",  "Alpha",  "Beta",   "Gamma",  "Delta",  "Theta",
        "Lambda", "Pi",     "Sigma",  "Phi",    "Psi",    "Omega",  "infin",  "sum",    "prod",
        "int",    "radic",  "part",   "nabla",  "deg",    "middot", "bull",   "sect",   "para",
        "euro",   "pound",  "yen",    "cent",   "frac12", "frac14", "frac34", "micro"};
    return std::ranges::find(known_entities, name) != known_entities.end();
}

/// Checks whether text starting at pos is a valid wxHtmlWindow-supported HTML entity.
/// Unknown &foo; names return 0 so they get escaped to &amp;foo; instead of rendering blank!
[[nodiscard]] auto match_html_entity(std::string_view text, std::size_t pos) noexcept
    -> std::size_t {
    if (pos >= text.size() || text[pos] != '&') {
        return 0UZ;
    }
    const std::size_t semi = text.find(';', pos + 1UZ);
    if (semi == std::string_view::npos || semi - pos > 12UZ || semi == pos + 1UZ) {
        return 0UZ;
    }
    const std::string_view body = text.substr(pos + 1UZ, semi - pos - 1UZ);
    if (body.front() == '#') {
        if (body.size() < 2UZ) {
            return 0UZ;
        }
        if (body[1UZ] == 'x' || body[1UZ] == 'X') {
            if (body.size() < 3UZ) {
                return 0UZ;
            }
            const bool valid_hex = std::ranges::all_of(body.substr(2UZ), [](char ch) {
                return std::isxdigit(static_cast<unsigned char>(ch)) != 0;
            });
            return valid_hex ? (semi - pos + 1UZ) : 0UZ;
        }
        const bool valid_dec = std::ranges::all_of(body.substr(1UZ), [](char ch) {
            return std::isdigit(static_cast<unsigned char>(ch)) != 0;
        });
        return valid_dec ? (semi - pos + 1UZ) : 0UZ;
    }
    return is_known_wxhtml_entity(body) ? (semi - pos + 1UZ) : 0UZ;
}

/// Translates common LaTeX backslash math symbols to native UTF-8 Unicode glyphs.
/// Unknown \commands and literal \\ are ALWAYS preserved verbatim so nothing renders blank.
[[nodiscard]] auto expand_latex_symbols(std::string_view input) -> std::string {
    struct SymbolEntry final {
        std::string_view m_cmd;
        std::string_view m_utf8;
    };
    static constexpr std::array<SymbolEntry, 37UZ> latex_table = {{
        {"alpha", "α"},       {"beta", "β"},         {"gamma", "γ"},       {"delta", "δ"},
        {"epsilon", "ε"},     {"theta", "θ"},        {"lambda", "λ"},      {"mu", "μ"},
        {"pi", "π"},          {"sigma", "σ"},        {"tau", "τ"},         {"phi", "φ"},
        {"psi", "ψ"},         {"omega", "ω"},        {"Delta", "Δ"},       {"Sigma", "Σ"},
        {"Omega", "Ω"},       {"infty", "∞"},        {"pm", "±"},          {"times", "×"},
        {"div", "÷"},         {"neq", "≠"},          {"leq", "≤"},         {"geq", "≥"},
        {"approx", "≈"},      {"rightarrow", "→"},   {"leftarrow", "←"},   {"leftrightarrow", "↔"},
        {"Rightarrow", "⇒"},  {"cdot", "·"},         {"sum", "∑"},         {"prod", "∏"},
        {"int", "∫"},         {"sqrt", "√"},         {"partial", "∂"},     {"nabla", "∇"},
        {"in", "∈"},
    }};

    std::string out;
    out.reserve(input.size());

    for (std::size_t idx = 0UZ; idx < input.size();) {
        if (input[idx] == '\\' && idx + 1UZ < input.size()) {
            const char next = input[idx + 1UZ];
            // Preserve double backslash \\ visibly (never drop to blank!)
            if (next == '\\') {
                out += "\\\\";
                idx += 2UZ;
                continue;
            }
            // Match alphabetic \command (only if followed by non-alpha)
            if (std::isalpha(static_cast<unsigned char>(next)) != 0) {
                std::size_t end = idx + 1UZ;
                while (end < input.size() &&
                       std::isalpha(static_cast<unsigned char>(input[end])) != 0) {
                    ++end;
                }
                const std::string_view cmd = input.substr(idx + 1UZ, end - idx - 1UZ);
                const auto it = std::ranges::find_if(
                    latex_table, [cmd](const SymbolEntry &e) { return e.m_cmd == cmd; });
                if (it != latex_table.end()) {
                    out.append(it->m_utf8);
                    idx = end;
                    continue;
                }
                // Unrecognized \command: preserve verbatim so it NEVER renders blank
                out.append(input.substr(idx, end - idx));
                idx = end;
                continue;
            }
        }
        out.push_back(input[idx]);
        ++idx;
    }
    return out;
}

/// Whitelisted safe inline HTML tags that LLMs commonly emit (mapped to wxHtmlWindow tags).
struct SafeTagMatch final {
    std::size_t m_consumed{0UZ};
    std::string_view m_replacement{};
};

[[nodiscard]] auto match_safe_inline_html_tag(std::string_view text, std::size_t pos) noexcept
    -> SafeTagMatch {
    if (pos >= text.size() || text[pos] != '<') {
        return {};
    }
    const std::size_t close = text.find('>', pos + 1UZ);
    if (close == std::string_view::npos || close - pos > 10UZ) {
        return {};
    }
    std::string tag(text.substr(pos, close - pos + 1UZ));
    std::ranges::transform(tag, tag.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });

    const std::size_t len = close - pos + 1UZ;
    if (tag == "<sub>") return {len, "<sub>"};
    if (tag == "</sub>") return {len, "</sub>"};
    if (tag == "<sup>") return {len, "<sup>"};
    if (tag == "</sup>") return {len, "</sup>"};
    if (tag == "<s>" || tag == "<del>" || tag == "<strike>") return {len, "<s>"};
    if (tag == "</s>" || tag == "</del>" || tag == "</strike>") return {len, "</s>"};
    if (tag == "<u>") return {len, "<u>"};
    if (tag == "</u>") return {len, "</u>"};
    if (tag == "<br>" || tag == "<br/>" || tag == "<br />") return {len, "<br>"};
    return {};
}

/// Escapes raw text for HTML while preserving valid HTML entities and whitelisted inline tags.
[[nodiscard]] auto escape_inline_preserving_safe_markup(std::string_view text) -> std::string {
    std::string out;
    out.reserve((text.size() * 11UZ) / 10UZ);

    for (std::size_t idx = 0UZ; idx < text.size();) {
        const char ch = text[idx];
        if (ch == '&') {
            if (const std::size_t ent_len = match_html_entity(text, idx); ent_len > 0UZ) {
                out.append(text.substr(idx, ent_len));
                idx += ent_len;
                continue;
            }
            out += "&amp;";
            ++idx;
        } else if (ch == '<') {
            if (const auto tag = match_safe_inline_html_tag(text, idx); tag.m_consumed > 0UZ) {
                out.append(tag.m_replacement);
                idx += tag.m_consumed;
                continue;
            }
            out += "&lt;";
            ++idx;
        } else if (ch == '>') {
            out += "&gt;";
            ++idx;
        } else if (ch == '\n') {
            out += "<br>";
            ++idx;
        } else {
            out.push_back(ch);
            ++idx;
        }
    }
    return out;
}

/// Escapes plain code text completely (no HTML tags or entities preserved).
[[nodiscard]] auto escape_plain_code(std::string_view text) -> std::string {
    std::string out;
    out.reserve((text.size() * 11UZ) / 10UZ);
    for (const char ch : text) {
        switch (ch) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            default:
                out.push_back(ch);
                break;
        }
    }
    return out;
}

}  // namespace

Pipeline::Pipeline(config::AppearanceConfig theme) noexcept : m_theme(std::move(theme)) {}

void Pipeline::set_theme(config::AppearanceConfig theme) noexcept {
    m_theme = std::move(theme);
}

auto Pipeline::process(std::string_view raw_markdown, std::vector<std::string> *code_blocks_out,
                       bool cache_fragments) const -> std::string {
    const auto tokens = tokenize(raw_markdown);
    return emit(tokens, code_blocks_out, cache_fragments);
}

struct TokenizerState final {
    std::vector<Token> m_tokens;
    std::string m_buffer;
    std::string m_language;
    bool m_in_block{false};

    void push_buffer(token_type type) {
        if (!m_buffer.empty()) {
            Token token;
            token.m_type = type;
            token.m_content = std::move(m_buffer);
            token.m_language = std::move(m_language);
            m_tokens.push_back(std::move(token));
            m_buffer.clear();
            m_language.clear();
        }
    }
};

static void parse_markdown_elements(std::string_view line_view, TokenizerState &state) {
    std::size_t ordered_prefix_length = 0UZ;

    if (line_view.starts_with(local_constants::head_6_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_6_tag.size()));
        state.push_buffer(token_type::header_4);
    } else if (line_view.starts_with(local_constants::head_5_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_5_tag.size()));
        state.push_buffer(token_type::header_4);
    } else if (line_view.starts_with(local_constants::head_4_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_4_tag.size()));
        state.push_buffer(token_type::header_4);
    } else if (line_view.starts_with(local_constants::head_3_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_3_tag.size()));
        state.push_buffer(token_type::header_3);
    } else if (line_view.starts_with(local_constants::head_2_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_2_tag.size()));
        state.push_buffer(token_type::header_2);
    } else if (line_view.starts_with(local_constants::head_1_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::head_1_tag.size()));
        state.push_buffer(token_type::header_1);
    } else if (is_divider_line(line_view)) {
        state.push_buffer(token_type::paragraph);
        Token divider_tok;
        divider_tok.m_type = token_type::divider;
        state.m_tokens.push_back(std::move(divider_tok));
    } else if (line_view.starts_with(local_constants::blockquote_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::blockquote_tag.size()));
        state.push_buffer(token_type::blockquote);
    } else if (line_view.starts_with(local_constants::list_star_tag) ||
               line_view.starts_with(local_constants::list_dash_tag)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(local_constants::list_star_tag.size()));
        state.push_buffer(token_type::list_unordered);
    } else if (is_ordered_list_line(line_view, ordered_prefix_length)) {
        state.push_buffer(token_type::paragraph);
        state.m_buffer = std::string(line_view.substr(ordered_prefix_length));
        state.push_buffer(token_type::list_ordered);
    } else {
        if (has_table_pipe(line_view)) {
            state.push_buffer(token_type::paragraph);
            Token table_token;
            table_token.m_type = token_type::paragraph;
            table_token.m_content = std::string(line_view);
            state.m_tokens.push_back(std::move(table_token));
        } else if (line_view.empty()) {
            state.m_buffer += local_constants::break_line_marker;
        } else {
            state.m_buffer += std::string(line_view);
            state.m_buffer += local_constants::spaces_accumulation;
        }
    }
}

static void evaluate_line_tokens(std::string_view line_view, TokenizerState &state) {
    if (line_view.starts_with(local_constants::fence_tag)) {
        if (state.m_in_block) {
            state.push_buffer(token_type::code_block);
            state.m_in_block = false;
        } else {
            state.push_buffer(token_type::paragraph);
            state.m_in_block = true;
            std::string_view lang_view = line_view.substr(local_constants::fence_tag.size());
            while (!lang_view.empty() &&
                   (std::isspace(static_cast<unsigned char>(lang_view.front())) != 0)) {
                lang_view.remove_prefix(1UZ);
            }
            while (!lang_view.empty() &&
                   (std::isspace(static_cast<unsigned char>(lang_view.back())) != 0)) {
                lang_view.remove_suffix(1UZ);
            }
            state.m_language = std::string(lang_view);
        }
        return;
    }

    if (state.m_in_block) {
        state.m_buffer += std::string(line_view);
        state.m_buffer += "\n";
        return;
    }

    parse_markdown_elements(line_view, state);
}

auto Pipeline::tokenize(std::string_view text_content) -> std::vector<Token> {
    TokenizerState state;
    std::size_t current_position = local_constants::structural_zero_index;
    const std::size_t total_length = text_content.size();

    while (current_position < total_length) {
        const std::size_t newline_position = text_content.find('\n', current_position);

        const std::size_t segment_length = (newline_position == std::string_view::npos)
                                               ? total_length - current_position
                                               : newline_position - current_position;

        std::string_view line_view = text_content.substr(current_position, segment_length);

        if (!line_view.empty() && line_view.back() == '\r') {
            line_view.remove_suffix(local_constants::step_past_delimiter);
        }

        evaluate_line_tokens(line_view, state);

        if (newline_position == std::string_view::npos) {
            break;
        }

        current_position = newline_position + local_constants::step_past_delimiter;
    }

    state.push_buffer(state.m_in_block ? token_type::code_block : token_type::paragraph);
    return state.m_tokens;
}

auto Pipeline::decorate_inline_text(std::string_view text_content, bool cache_fragments) const
    -> std::string {
    std::size_t cache_key = 0UZ;
    if (cache_fragments) {
        const std::string fingerprint = theme_fingerprint(m_theme);
        cache_key = hash_with_seed(text_content, hash_with_seed(fingerprint, fnv_offset_basis));
        if (auto cached = inline_text_cache().get(cache_key)) {
            return std::move(*cached);
        }
    }

    // Protect inline `code` (and ``code``) spans first so markdown markers inside aren't rewritten
    std::vector<std::string> code_spans;
    std::string without_code;
    without_code.reserve(text_content.size());

    for (std::size_t idx = 0UZ; idx < text_content.size();) {
        if (text_content[idx] == '`') {
            const bool is_double =
                (idx + 1UZ < text_content.size() && text_content[idx + 1UZ] == '`');
            const std::size_t delim_len = is_double ? 2UZ : 1UZ;
            const std::string_view delim = is_double ? "``" : "`";
            const std::size_t end_tick = text_content.find(delim, idx + delim_len);
            if (end_tick != std::string_view::npos && end_tick > idx + delim_len) {
                const std::string_view code_view =
                    text_content.substr(idx + delim_len, end_tick - idx - delim_len);
                const std::size_t span_id = code_spans.size();
                code_spans.push_back("<font color=\"" + m_theme.m_code_string +
                                     "\" face=\"monospace\">" + escape_plain_code(code_view) +
                                     "</font>");
                without_code += std::format("\x1E{}\x1F", span_id);
                idx = end_tick + delim_len;
                continue;
            }
        }
        without_code.push_back(text_content[idx]);
        ++idx;
    }

    std::string processed =
        escape_inline_preserving_safe_markup(expand_latex_symbols(without_code));

    static const boost::regex bold_italic_pattern(R"(\*\*\*([^\*]+?)\*\*\*)");
    static const boost::regex bold_pattern(R"(\*\*([^\*]+?)\*\*)");
    static const boost::regex italic_pattern(R"((?<!\*)\*([^\*\n]+?)\*(?!\*))");
    static const boost::regex strike_pattern(R"(~~([^~]+?)~~)");
    static const boost::regex latex_sup_pattern(R"(\^\{([^\}<]+?)\})");
    static const boost::regex latex_sub_pattern(R"(_\{([^\}<]+?)\})");
    static const boost::regex sup_pattern(R"(\^([^\^\s<][^\^<]*?)\^)");
    static const boost::regex sub_pattern(R"((?<!~)~([^~\s<][^~<]*?)~(?!~))");
    static const boost::regex link_pattern(R"(\[([^\]]+)\]\((https?://[^\s\)]+)\))");

    processed = boost::regex_replace(processed, bold_italic_pattern, "<b><i>$1</i></b>");
    processed = boost::regex_replace(processed, bold_pattern, "<b>$1</b>");
    processed = boost::regex_replace(processed, italic_pattern, "<i>$1</i>");
    // wxHtmlWindow supports <s> natively (unlike <del>)
    processed = boost::regex_replace(processed, strike_pattern, "<s>$1</s>");
    processed = boost::regex_replace(processed, latex_sup_pattern, "<sup>$1</sup>");
    processed = boost::regex_replace(processed, latex_sub_pattern, "<sub>$1</sub>");
    processed = boost::regex_replace(processed, sup_pattern, "<sup>$1</sup>");
    processed = boost::regex_replace(processed, sub_pattern, "<sub>$1</sub>");
    processed = boost::regex_replace(processed, link_pattern, R"(<a href="$2">$1</a>)");

    // Restore protected inline code spans
    if (!code_spans.empty()) {
        std::string restored;
        restored.reserve(processed.size() + 64UZ);
        for (std::size_t idx = 0UZ; idx < processed.size();) {
            if (processed[idx] == '\x1E') {
                const std::size_t end_marker = processed.find('\x1F', idx + 1UZ);
                if (end_marker != std::string::npos) {
                    const std::string_view id_str(processed.data() + idx + 1UZ,
                                                  end_marker - idx - 1UZ);
                    std::size_t span_id = 0UZ;
                    bool ok = !id_str.empty();
                    for (char d : id_str) {
                        if (d < '0' || d > '9') {
                            ok = false;
                            break;
                        }
                        span_id = (span_id * 10UZ) + static_cast<std::size_t>(d - '0');
                    }
                    if (ok && span_id < code_spans.size()) {
                        restored += code_spans[span_id];
                        idx = end_marker + 1UZ;
                        continue;
                    }
                }
            }
            restored.push_back(processed[idx]);
            ++idx;
        }
        processed = std::move(restored);
    }

    if (cache_fragments) {
        inline_text_cache().put(cache_key, processed);
    }
    return processed;
}

auto Pipeline::decorate_code_block(std::string_view code, const std::string &lang,
                                   std::vector<std::string> *code_blocks_out,
                                   bool cache_fragments) const -> std::string {
    std::string highlighted_body;
    std::size_t cache_key = 0UZ;
    bool cache_hit = false;

    if (cache_fragments) {
        const std::string fingerprint = theme_fingerprint(m_theme);
        cache_key = hash_with_seed(code, fnv_offset_basis);
        cache_key = hash_with_seed(lang, cache_key);
        cache_key = hash_with_seed(fingerprint, cache_key);
        if (auto cached = code_block_cache().get(cache_key)) {
            highlighted_body = std::move(*cached);
            cache_hit = true;
        }
    }

    if (!cache_hit) {
        // Strip '\r' and sanitize internal sentinel bytes (\x01..\x14) so LLM output
        // cannot inject raw <font> tags during marker expansion.
        std::string sanitized;
        sanitized.reserve(code.size());
        for (const char ch : code) {
            const auto uch = static_cast<unsigned char>(ch);
            if (ch == '\r') {
                continue;
            }
            if ((uch >= 0x01U && uch <= 0x08U) || (uch >= 0x0FU && uch <= 0x14U)) {
                continue;
            }
            sanitized.push_back(ch);
        }

        // STEP 1: Run grammar regexes on sanitized raw code (skip heavy regexes mid-stream)
        const auto *syntax = cache_fragments ? SyntaxRegistry::GetSyntaxFor(lang) : nullptr;
        if (syntax != nullptr) {
            std::string marked;
            marked.reserve(sanitized.size() + 64UZ);
            std::size_t current_pos = 0UZ;
            while (current_pos < sanitized.size()) {
                bool found_any = false;
                std::size_t best_start = sanitized.size();
                std::size_t best_final = current_pos;
                std::size_t best_rule_idx = 0UZ;
                boost::smatch best_match;

                for (std::size_t rule_idx = 0UZ; rule_idx < syntax->m_rules.size(); ++rule_idx) {
                    boost::smatch match_results;
                    const auto start_iter =
                        std::next(sanitized.cbegin(), static_cast<std::ptrdiff_t>(current_pos));
                    const auto &rule_ref = syntax->m_rules[rule_idx];
                    if (boost::regex_search(start_iter, sanitized.cend(), match_results,
                                            rule_ref.m_compiled_pattern)) {
                        const std::size_t match_start =
                            current_pos + static_cast<std::size_t>(match_results.position());
                        const std::size_t match_final =
                            match_start + static_cast<std::size_t>(match_results.length());
                        if (match_start < best_start) {
                            best_start = match_start;
                            best_final = match_final;
                            best_rule_idx = rule_idx;
                            best_match = match_results;
                            found_any = true;
                        }
                    }
                }

                if (!found_any) {
                    marked.append(sanitized, current_pos);
                    break;
                }

                marked.append(sanitized, current_pos, best_start - current_pos);
                const auto &rule_ref = syntax->m_rules[best_rule_idx];
                marked += best_match.format(rule_ref.m_replacement_format);
                current_pos = (best_final == current_pos) ? current_pos + 1UZ : best_final;
            }
            sanitized = std::move(marked);
        }

        // STEP 2-4: Single-pass HTML escaping + whitespace + sentinel marker expansion
        highlighted_body.reserve(sanitized.size() * 2UZ);
        const std::string str_tag = "<font color=\"" + m_theme.m_code_string + "\">";
        const std::string cmt_tag = "<font color=\"" + m_theme.m_code_comment + "\">";
        const std::string kw_tag = "<font color=\"" + m_theme.m_code_keyword + "\">";

        for (std::size_t idx = 0UZ; idx < sanitized.size(); ++idx) {
            const char ch = sanitized[idx];
            switch (ch) {
                case '&':
                    highlighted_body += "&amp;";
                    break;
                case '<':
                    highlighted_body += "&lt;";
                    break;
                case '>':
                    highlighted_body += "&gt;";
                    break;
                case '\n':
                    highlighted_body += "<br>";
                    break;
                case '\t':
                    highlighted_body += "&nbsp;&nbsp;&nbsp;&nbsp;";
                    break;
                case ' ':
                    if (idx + 1UZ < sanitized.size() && sanitized[idx + 1UZ] == ' ') {
                        highlighted_body += "&nbsp;&nbsp;";
                        ++idx;
                    } else {
                        highlighted_body.push_back(' ');
                    }
                    break;
                case '\x01':
                    highlighted_body += str_tag;
                    break;
                case '\x03':
                    highlighted_body += cmt_tag;
                    break;
                case '\x05':
                    highlighted_body += kw_tag;
                    break;
                case '\x07':
                    highlighted_body += R"(<font color="#E5C07B">)";
                    break;
                case '\x0F':
                    highlighted_body += R"(<font color="#D19A66">)";
                    break;
                case '\x11':
                    highlighted_body += R"(<font color="#98C379">)";
                    break;
                case '\x13':
                    highlighted_body += R"(<font color="#43A047">)";
                    break;
                case '\x02':
                case '\x04':
                case '\x06':
                case '\x08':
                case '\x10':
                case '\x12':
                case '\x14':
                    highlighted_body += "</font>";
                    break;
                default:
                    highlighted_body.push_back(ch);
                    break;
            }
        }

        if (cache_fragments) {
            code_block_cache().put(cache_key, highlighted_body);
        }
    }

    // Build compact indexed action links (zero 4x hex bloat!)
    std::string actions_html;
    if (code_blocks_out != nullptr) {
        const std::size_t block_id = code_blocks_out->size();
        code_blocks_out->emplace_back(code);
        actions_html = std::format(
            R"(<div align="right"><a href="malama://copy_code:{0}" title="Copy"><font size="-1" color="#F3F3F3"><b>&#x1F4CB; Copy</b></font></a>&nbsp;&nbsp;&nbsp;<a href="malama://download_code:{0}" title="Save"><font size="-1" color="#F3F3F3"><b>&#x1F4E5; Save</b></font></a></div>)",
            block_id);
    }

    std::string html_output;
    html_output.reserve(highlighted_body.size() + actions_html.size() + 160UZ);
    html_output += R"(<br><table width="100%" bgcolor=")";
    html_output += m_theme.m_code_bg;
    html_output += R"(" cellpadding="10"><tr><td valign="top"><font color=")";
    html_output += m_theme.m_chat_text;
    html_output += R"(" face="monospace">)";
    html_output += highlighted_body;
    html_output += "</font>";
    html_output += actions_html;
    html_output += "</td></tr></table><br>";
    return html_output;
}

void Pipeline::handle_header(const Token &token_ref, std::string &html_output,
                             std::string_view size_modifier, bool cache_fragments) const {
    html_output += R"(<br><b><font )";
    if (!size_modifier.empty()) {
        html_output += "size=\"" + std::string(size_modifier) + "\" ";
    }
    html_output += "color=\"" + m_theme.m_text_accent + "\">" +
                   decorate_inline_text(token_ref.m_content, cache_fragments);
    html_output += "</font></b><br><br>";
}

void Pipeline::handle_list(const Token &token_ref, std::string &html_output, ListStatePair flags,
                           std::string_view list_tag, bool cache_fragments) const {
    if (flags.m_is_alternative.get()) {
        html_output += (list_tag == local_constants::unordered_list_tag) ? "</ol><br>" : "</ul>";
        flags.m_is_alternative.get() = false;
    }
    if (!flags.m_is_active.get()) {
        html_output += "<" + std::string(list_tag) + ">";
        flags.m_is_active.get() = true;
    }
    html_output += "<li>" + decorate_inline_text(token_ref.m_content, cache_fragments) + "</li>";
}

void Pipeline::handle_paragraph(const Token &token_ref, std::string &html_output,
                                bool cache_fragments) const {
    if (!token_ref.m_content.empty()) {
        html_output += std::string(local_constants::paragraph_start_tag) +
                       decorate_inline_text(token_ref.m_content, cache_fragments) +
                       std::string(local_constants::paragraph_close_tag);
    }
}

void Pipeline::handle_blockquote(const Token &token_ref, std::string &html_output,
                                 bool cache_fragments) const {
    if (!token_ref.m_content.empty()) {
        html_output += "<blockquote><i>" +
                       decorate_inline_text(token_ref.m_content, cache_fragments) +
                       "</i></blockquote>";
    }
}

void Pipeline::handle_code_block(const Token &token_ref, std::string &html_output,
                                 std::vector<std::string> *code_blocks_out,
                                 bool cache_fragments) const {
    html_output += decorate_code_block(token_ref.m_content, token_ref.m_language, code_blocks_out,
                                       cache_fragments);
}

void Pipeline::handle_divider(std::string &html_output) {
    html_output += local_constants::horizontal_rule_tag;
}

static auto parse_row_cells(std::string_view row_text) -> std::vector<std::string> {
    auto is_space = [](unsigned char character) { return std::isspace(character) != 0; };
    std::string_view trimmed_row = row_text;

    while (!trimmed_row.empty() && is_space(static_cast<unsigned char>(trimmed_row.front()))) {
        trimmed_row.remove_prefix(1UZ);
    }
    while (!trimmed_row.empty() && is_space(static_cast<unsigned char>(trimmed_row.back()))) {
        trimmed_row.remove_suffix(1UZ);
    }
    if (trimmed_row.empty()) {
        return {};
    }

    const bool has_leading_pipe = (trimmed_row.front() == '|');
    const bool has_trailing_pipe = (trimmed_row.back() == '|' && trimmed_row.size() > 1UZ &&
                                    trimmed_row[trimmed_row.size() - 2UZ] != '\\');

    const std::size_t start_pos = has_leading_pipe ? 1UZ : 0UZ;
    const std::size_t end_pos = has_trailing_pipe ? trimmed_row.size() - 1UZ : trimmed_row.size();

    std::vector<std::string> parsed_cells;
    std::string current_cell;

    for (std::size_t char_idx = start_pos; char_idx < end_pos; ++char_idx) {
        if (trimmed_row[char_idx] == '|' && (char_idx == 0UZ || trimmed_row[char_idx - 1UZ] != '\\')) {
            parsed_cells.push_back(std::move(current_cell));
            current_cell.clear();
        } else {
            if (trimmed_row[char_idx] == '|' && char_idx > 0UZ &&
                trimmed_row[char_idx - 1UZ] == '\\') {
                if (!current_cell.empty() && current_cell.back() == '\\') {
                    current_cell.pop_back();
                }
            }
            current_cell.push_back(trimmed_row[char_idx]);
        }
    }
    parsed_cells.push_back(std::move(current_cell));
    return parsed_cells;
}

static void emit_rendered_cells(std::string &html_output, const std::vector<std::string> &cells,
                                std::size_t rendered_row_idx, const config::AppearanceConfig &theme,
                                const std::function<std::string(std::string_view)> &decorator) {
    auto is_space = [](unsigned char character) { return std::isspace(character) != 0; };

    for (const auto &cell_content : cells) {
        std::string trimmed = cell_content;
        trimmed.erase(trimmed.begin(), std::ranges::find_if_not(trimmed, is_space));
        trimmed.erase(std::ranges::find_if_not(std::views::reverse(trimmed), is_space).base(),
                      trimmed.end());

        if (rendered_row_idx == 0UZ) {
            html_output += R"(<th bgcolor=")" + theme.m_surface_color + R"("><b><font color=")" +
                           theme.m_text_accent + R"(">)" + decorator(trimmed) +
                           R"(</font></b></th>)";
        } else {
            html_output += R"(<td bgcolor=")" + theme.m_code_bg + R"("><font color=")" +
                           theme.m_chat_text + R"(">)" + decorator(trimmed) + R"(</font></td>)";
        }
    }
}

auto Pipeline::scan_and_emit_table(const std::vector<Token> &tokens, std::size_t &current_idx,
                                   std::string &html_output,
                                   const std::function<void()> &close_active_lists,
                                   bool cache_fragments) const -> bool {
    auto is_candidate_token = [](const Token &tok) -> bool {
        return tok.m_type == token_type::paragraph && !tok.m_content.empty() &&
               has_table_pipe(tok.m_content);
    };

    if (!is_candidate_token(tokens[current_idx])) {
        return false;
    }

    std::vector<std::string_view> table_rows;
    std::size_t lookahead_idx = current_idx;

    while (lookahead_idx < tokens.size() && is_candidate_token(tokens[lookahead_idx])) {
        table_rows.push_back(tokens[lookahead_idx].m_content);
        ++lookahead_idx;
    }

    if (table_rows.size() < local_constants::minimum_valid_table_rows) {
        return false;
    }

    std::vector<std::string> header_cells = parse_row_cells(table_rows[0UZ]);
    const std::size_t column_count = header_cells.size();
    if (column_count == 0UZ) {
        return false;
    }

    std::vector<std::string> separator_cells = parse_row_cells(table_rows[1UZ]);
    if (separator_cells.size() != column_count) {
        return false;
    }

    const bool valid_separator = std::ranges::all_of(
        separator_cells, [](const std::string &cell) { return is_valid_delimiter_cell(cell); });

    if (!valid_separator) {
        return false;
    }

    std::vector<std::vector<std::string>> normalized_data_rows;
    std::size_t accepted_row_count = 2UZ;

    for (std::size_t row_idx = 2UZ; row_idx < table_rows.size(); ++row_idx) {
        std::vector<std::string> data_cells = parse_row_cells(table_rows[row_idx]);
        data_cells.resize(column_count);
        normalized_data_rows.push_back(std::move(data_cells));
        ++accepted_row_count;
    }

    close_active_lists();

    html_output +=
        R"(<br><table width="100%" border="1" cellspacing="0" cellpadding="6" bgcolor=")";
    html_output += m_theme.m_code_bg;
    html_output += R"(">)";

    auto decorator_wrapper = [this, cache_fragments](std::string_view text) {
        return decorate_inline_text(text, cache_fragments);
    };

    html_output += "<tr>";
    emit_rendered_cells(html_output, header_cells, 0UZ, m_theme, decorator_wrapper);
    html_output += "</tr>";

    for (std::size_t data_row_idx = 0UZ; data_row_idx < normalized_data_rows.size();
         ++data_row_idx) {
        html_output += "<tr>";
        emit_rendered_cells(html_output, normalized_data_rows[data_row_idx], data_row_idx + 1UZ,
                            m_theme, decorator_wrapper);
        html_output += "</tr>";
    }

    html_output += "</table><br>";
    current_idx += accepted_row_count;
    return true;
}

auto Pipeline::emit(const std::vector<Token> &tokens, std::vector<std::string> *code_blocks_out,
                    bool cache_fragments) const -> std::string {
    std::string html_output;
    bool in_unordered_list = false;
    bool in_ordered_list = false;

    auto close_active_lists = [&]() {
        if (in_unordered_list) {
            html_output += "</ul>";
            in_unordered_list = false;
        }
        if (in_ordered_list) {
            html_output += "</ol><br>";
            in_ordered_list = false;
        }
    };

    std::size_t token_idx = 0UZ;
    while (token_idx < tokens.size()) {
        if (scan_and_emit_table(tokens, token_idx, html_output, close_active_lists,
                                cache_fragments)) {
            continue;
        }

        const auto &token_ref = tokens[token_idx];

        if (token_ref.m_type != token_type::list_unordered &&
            token_ref.m_type != token_type::list_ordered) {
            close_active_lists();
        }
        switch (token_ref.m_type) {
            case token_type::header_1:
                handle_header(token_ref, html_output, local_constants::header_1_size,
                              cache_fragments);
                break;
            case token_type::header_2:
                handle_header(token_ref, html_output, local_constants::header_2_size,
                              cache_fragments);
                break;
            case token_type::header_3:
                handle_header(token_ref, html_output, local_constants::header_3_size,
                              cache_fragments);
                break;
            case token_type::header_4:
                handle_header(token_ref, html_output, local_constants::header_4_size,
                              cache_fragments);
                break;
            case token_type::divider:
                handle_divider(html_output);
                break;
            case token_type::blockquote:
                handle_blockquote(token_ref, html_output, cache_fragments);
                break;
            case token_type::list_unordered:
                handle_list(token_ref, html_output,
                            ListStatePair{.m_is_active = std::ref(in_unordered_list),
                                          .m_is_alternative = std::ref(in_ordered_list)},
                            local_constants::unordered_list_tag, cache_fragments);
                break;
            case token_type::list_ordered:
                handle_list(token_ref, html_output,
                            ListStatePair{.m_is_active = std::ref(in_ordered_list),
                                          .m_is_alternative = std::ref(in_unordered_list)},
                            local_constants::ordered_list_tag, cache_fragments);
                break;
            case token_type::code_block:
                handle_code_block(token_ref, html_output, code_blocks_out, cache_fragments);
                break;
            case token_type::paragraph:
            default:
                handle_paragraph(token_ref, html_output, cache_fragments);
                break;
        }
        ++token_idx;
    }

    close_active_lists();
    return html_output;
}

}  // namespace malama::engine::markdown
