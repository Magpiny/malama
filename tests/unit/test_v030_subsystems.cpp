// /////////////////////////////////////////////////////////////////////////////
// Name:        tests/unit/test_v030_subsystems.cpp
// Purpose:     Unit tests for v0.3.0 token estimation, export, and history subsystems
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-08-10
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <glaze/glaze.hpp>
#include <string>
#include <vector>

#include "config/config_manager.hpp"
#include "core/models.hpp"
#include "engine/markdown/pipeline.hpp"
#include "engine/storage/attachment_manager.hpp"
#include "engine/storage/history_manager.hpp"
#include "engine/token/token_estimator.hpp"
#include "network/ollama_client.hpp"
#include "network/ollama_requests.hpp"

namespace malama::tests {

TEST_CASE("TokenEstimator calculates text and payload tokens accurately", "[unit][token][budget]") {
    const engine::token::TokenEstimator estimator;
    const std::vector<engine::storage::AttachmentInfo> pending_attachments;
    const std::vector<core::Message> history;

    SECTION("Estimates raw text token counts based on heuristic ratio") {
        // 12 characters should estimate to ~3 tokens (4 chars per token ratio)
        const std::string text = "123456789012";
        const std::size_t estimated_tokens = estimator.estimate_text_tokens(text);

        REQUIRE(estimated_tokens == 3UZ);
    }

    SECTION("Flags context limit overflow when payload exceeds limit") {
        // 3000 characters ≈ 750 tokens
        const std::string massive_prompt(3000, 'x');
        const std::size_t num_ctx_limit = 500UZ;

        const std::size_t estimated_tokens =
            estimator.estimate_payload_tokens(massive_prompt, pending_attachments, history);

        const bool is_overflow = estimated_tokens >= num_ctx_limit;

        REQUIRE(estimated_tokens >= num_ctx_limit);
        REQUIRE(is_overflow == true);
    }

    SECTION("Normal prompt payload fits safely within context budget") {
        const std::string short_prompt = "Hello Ollama";
        const std::size_t num_ctx_limit = 2048UZ;

        const std::size_t estimated_tokens =
            estimator.estimate_payload_tokens(short_prompt, pending_attachments, history);

        const bool is_overflow = estimated_tokens >= num_ctx_limit;
        const float usage_percentage =
            (static_cast<float>(estimated_tokens) / static_cast<float>(num_ctx_limit)) * 100.0F;

        REQUIRE(is_overflow == false);
        REQUIRE(usage_percentage < 10.0F);
    }
}

TEST_CASE("HistoryManager handles custom SessionParameters properly", "[unit][storage][params]") {
    std::filesystem::path test_dir =
        std::filesystem::temp_directory_path() / "malama_params_test";
    std::filesystem::remove_all(test_dir);

    engine::storage::HistoryManager manager(test_dir);

    core::ModelParameters custom_params{
        .m_temperature = 1.35F,
        .m_top_p = 0.85F,
        .m_top_k = 75,
        .m_repeat_penalty = 1.25F,
        .m_num_ctx = 32768,
        .m_system_prompt = "You are an expert C++ assistant."
    };

    auto meta = manager.CreateSession("Params Test Session", custom_params);
    auto loaded = manager.LoadSession(meta.m_session_id);

    REQUIRE(loaded.has_value());
    REQUIRE(loaded->m_metadata.m_parameters.m_temperature == Catch::Approx(1.35F));
    REQUIRE(loaded->m_metadata.m_parameters.m_top_p == Catch::Approx(0.85F));
    REQUIRE(loaded->m_metadata.m_parameters.m_top_k == 75);
    REQUIRE(loaded->m_metadata.m_parameters.m_repeat_penalty == Catch::Approx(1.25F));
    REQUIRE(loaded->m_metadata.m_parameters.m_num_ctx == 32768);
    REQUIRE(loaded->m_metadata.m_parameters.m_system_prompt == "You are an expert C++ assistant.");

    // Test parameter mutation update
    custom_params.m_temperature = 0.2F;
    custom_params.m_num_ctx = 65536;
    manager.UpdateSessionParameters(meta.m_session_id, custom_params);

    auto updated = manager.LoadSession(meta.m_session_id);
    REQUIRE(updated.has_value());
    REQUIRE(updated->m_metadata.m_parameters.m_temperature == Catch::Approx(0.2F));
    REQUIRE(updated->m_metadata.m_parameters.m_num_ctx == 65536);

    std::filesystem::remove_all(test_dir);
}

TEST_CASE("Markdown Pipeline renders full characters, tags, entities, and indexed code blocks",
          "[unit][markdown][rendering]") {
    config::AppearanceConfig theme{};
    engine::markdown::Pipeline pipeline(theme);

    SECTION("Renders subscript, superscript, strikethrough, italic, and HTML entities") {
        const std::string md =
            "Water is H~2~O and H<sub>2</sub>O. Energy is E=mc^2^ and x<sup>3</sup>. "
            "~~removed~~ and <del>old</del> with *italic* and &alpha; &rarr; &#x2211;.";
        const std::string html = pipeline.process(md, nullptr, false);

        REQUIRE(html.contains("H<sub>2</sub>O"));
        REQUIRE(html.contains("mc<sup>2</sup>"));
        REQUIRE(html.contains("x<sup>3</sup>"));
        REQUIRE(html.contains("<s>removed</s>"));
        REQUIRE(html.contains("<s>old</s>"));
        REQUIRE(html.contains("<i>italic</i>"));
        REQUIRE(html.contains("&alpha;"));
        REQUIRE(html.contains("&rarr;"));
        REQUIRE(html.contains("&#x2211;"));
    }

    SECTION("Neutralizes raw HTML script tags and sentinel control bytes") {
        const std::string md = "<script>alert(1)</script>\n```cpp\nint x = \x05 1;\n```";
        std::vector<std::string> blocks;
        const std::string html = pipeline.process(md, &blocks, false);

        REQUIRE(!html.contains("<script>"));
        REQUIRE(html.contains("&lt;script&gt;"));
        REQUIRE(blocks.size() == 1UZ);
        REQUIRE(html.contains("malama://copy_code:0"));
        REQUIRE(html.contains("malama://download_code:0"));
    }

    SECTION("HTML code block comments highlight cleanly without infinite/degenerate expansion") {
        const std::string md = "```html\n<!-- hello -->\n<div class=\"a\">hi</div>\n```";
        const std::string html = pipeline.process(md, nullptr, false);

        REQUIRE(html.contains("&lt;!-- hello --&gt;"));
        REQUIRE(html.contains("&lt;div"));
    }

    SECTION("Renders LaTeX math symbols, braces sub/sup, tables, lists, blockquotes, and links") {
        const std::string md =
            "# Title\n"
            "> Quoted insight\n"
            "- Item one with ***bold italic*** and [Malama](https://magpiny.github.io/malama)\n"
            "1. Formula: \\alpha + \\beta \\rightarrow \\sum x_{i}^{2} \\leq \\infty\n"
            "\n"
            "| Col A | Col B |\n"
            "| --- | --- |\n"
            "| \\pi | \\pm 3.14 |\n";
        const std::string html = pipeline.process(md, nullptr, false);

        REQUIRE(html.contains("Title"));
        REQUIRE(html.contains("<blockquote>"));
        REQUIRE(html.contains("<b><i>bold italic</i></b>"));
        REQUIRE(html.contains(R"(<a href="https://magpiny.github.io/malama">Malama</a>)"));
        REQUIRE(html.contains("α"));
        REQUIRE(html.contains("β"));
        REQUIRE(html.contains("→"));
        REQUIRE(html.contains("∑"));
        REQUIRE(html.contains("x<sub>i</sub><sup>2</sup>"));
        REQUIRE(html.contains("≤"));
        REQUIRE(html.contains("∞"));
        REQUIRE(html.contains("<table"));
        REQUIRE(html.contains("π"));
        REQUIRE(html.contains("±"));
    }

    SECTION("Unrecognized backslash sequences, double backslashes, and unknown entities never render blank") {
        const std::string md =
            "Path: C:\\\\Users\\\\malama\\\\file.txt | "
            "Unknown cmd: \\foobar{x} | "
            "Matrix break: a \\\\ b | "
            "Unknown entity: &notrealentity; | "
            "Double backticks: ``raw `code` here`` | "
            "Unclosed markers: **unclosed *still visible ~~tilde";
        const std::string html = pipeline.process(md, nullptr, false);

        REQUIRE(!html.empty());
        REQUIRE(html.contains("C:\\\\Users\\\\malama\\\\file.txt"));
        REQUIRE(html.contains("\\foobar{x}"));
        REQUIRE(html.contains("a \\\\ b"));
        // Unknown named entity must be escaped to &amp;notrealentity; so wxHtmlWindow won't blank it
        REQUIRE(html.contains("&amp;notrealentity;"));
        REQUIRE(html.contains("raw `code` here"));
        REQUIRE(html.contains("**unclosed"));
        REQUIRE(html.contains("*still visible"));
        REQUIRE(html.contains("~~tilde"));
    }
}

TEST_CASE("OllamaChatRequest omits empty images and serializes tuning options accurately",
          "[unit][network][serialization]") {
    network::OllamaChatRequest req{
        .m_model = "ornith:latest",
        .m_messages =
            {
                {.m_role = "system", .m_content = "Speak like a pirate.", .m_images = std::nullopt},
                {.m_role = "user", .m_content = "Hello", .m_images = std::nullopt},
            },
        .m_stream = true,
        .m_options = {.m_temperature = 0.25F,
                      .m_top_p = 0.85F,
                      .m_top_k = 30,
                      .m_repeat_penalty = 1.2F,
                      .m_num_ctx = 4096U},
    };

    std::string json;
    const auto err = glz::write<glz::opts{.skip_null_members = true}>(req, json);
    REQUIRE(!err);
    REQUIRE(!json.contains("\"images\""));
    REQUIRE(json.contains("\"role\":\"system\""));
    REQUIRE(json.contains("\"temperature\":0.25"));
    REQUIRE(json.contains("\"num_ctx\":4096"));

    // Verify ResponseChunk parses Ollama final ground-truth telemetry
    const std::string done_frame =
        R"({"model":"ornith:latest","message":{"role":"assistant","content":""},"done":true,"eval_count":120,"eval_duration":3000000000,"prompt_eval_count":42})";
    network::ResponseChunk chunk{};
    const auto parse_err =
        glz::read<glz::opts{.error_on_unknown_keys = false}>(chunk, done_frame);
    REQUIRE(!parse_err);
    REQUIRE(chunk.m_done);
    REQUIRE(chunk.m_eval_count == 120ULL);
    REQUIRE(chunk.m_eval_duration == 3000000000ULL);
    REQUIRE(chunk.m_prompt_eval_count == 42ULL);
}

TEST_CASE("ConfigManager hex color sanitization rejects invalid inputs", "[unit][config]") {
    REQUIRE(config::is_valid_hex_color("#282c34"));
    REQUIRE(config::is_valid_hex_color("#ABCDEF"));
    REQUIRE(!config::is_valid_hex_color("#282c34\" onload=\"x"));
    REQUIRE(!config::is_valid_hex_color("red"));
    REQUIRE(config::sanitize_hex_color("invalid", "#11111b") == "#11111b");
}

}  // namespace malama::tests
