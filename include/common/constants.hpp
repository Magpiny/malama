// /////////////////////////////////////////////////////////////////////////////
// Name:        include/common/constants.hpp
// Purpose:     Global compile-time named constants for malama fallbacks
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-06
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace malama::constants {

// Application Metadata
inline constexpr std::string_view app_version = "0.4.2";

// Default Window Sizing Metrics
inline constexpr int default_window_width = 1200;
inline constexpr int default_window_height = 800;
inline constexpr int default_font_size = 13;

// Internal API & Network Target Anchors (Strictly Used as Initial Configuration Fallbacks)
inline constexpr std::string_view default_ollama_endpoint = "http://localhost:11434";
inline constexpr std::string_view default_ollama_host = "127.0.0.1";
inline constexpr std::string_view default_ollama_port = "11434";
inline constexpr std::string_view ollama_generate_path = "/api/generate";
inline constexpr std::string_view ollama_chat_path = "/api/chat";
inline constexpr std::string_view fallback_model_name = "ornith:latest";

// Memory & Processing Constraints
inline constexpr std::size_t absolute_max_buffer_bytes = 1024UZ * 1024UZ;
inline constexpr std::size_t default_context_window_limit = 4096UZ;

// Protocol Handshake Definitions
inline constexpr unsigned http_version_1_1 = 11U;

// Layout Workspace Sizing & Proportional Scaling Constants
inline constexpr int default_margin_padding = 8;
inline constexpr int zero_margin_padding = 0;
inline constexpr int layout_proportion_fixed = 0;
inline constexpr int layout_proportion_stretch = 1;
inline constexpr int sidebar_layout_weight = 1;
inline constexpr int chat_layout_weight = 3;
inline constexpr int input_area_height_pixels = 80;

// Draggable Splitter Window Geometric Constraints
inline constexpr int default_sash_position = 300;
inline constexpr int minimum_pane_size_pixels = 200;

// Fluent 2 Dark Theme Palette Mappings (harmonious low-clash dark tones)
inline constexpr std::string_view body_text_color = "#f3f3f3";
inline constexpr std::string_view secondary_text_color = "#9fa4b0";
inline constexpr std::string_view headers_text_color = "#7aa2f7";
inline constexpr std::string_view sidebar_bg_color = "#1f2229";
inline constexpr std::string_view chatpanel_bg_color = "#1a1d23";
inline constexpr std::string_view chatinput_text_color = "#f3f3f3";
inline constexpr std::string_view chatinput_bg_color = "#232730";
inline constexpr std::string_view appwindow_bg_color = "#1a1d23";
inline constexpr std::string_view codeblock_bg_color = "#14171c";
inline constexpr std::string_view fluent_card_bg = "#232730";
inline constexpr std::string_view fluent_card_border = "#323744";
inline constexpr std::string_view fluent_user_bubble_bg = "#252f42";
inline constexpr std::string_view fluent_user_bubble_border = "#364663";
inline constexpr std::string_view fluent_accent_blue = "#7aa2f7";
inline constexpr std::string_view fluent_accent_fill = "#2d5a88";
inline constexpr std::string_view fluent_accent_hover = "#376ca1";
inline constexpr std::string_view fluent_accent_press = "#24496e";

// Button & Icon Styling Metrics
inline constexpr int icon_button_margin = 4;

// Asynchronous Network Timeout Thresholds (Seconds)
inline constexpr int NETWORK_RESOLVE_TIMEOUT_SEC = 15;
inline constexpr int NETWORK_CONNECT_TIMEOUT_SEC = 10;
inline constexpr int NETWORK_WRITE_TIMEOUT_SEC = 30;
inline constexpr int NETWORK_READ_TIMEOUT_SEC = 120;

// Typewriter Rendering Parameters
inline constexpr int typewriter_delay_timer_ms = 5;

// AI Tuning Defaults
inline constexpr float chat_temperature{0.7F};
inline constexpr float top_p{0.9F};
inline constexpr int top_k{40};
inline constexpr float rpt_penalty{1.1F};
inline constexpr std::uint32_t max_chat_length{8192U};

}  // namespace malama::constants
