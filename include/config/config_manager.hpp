// /////////////////////////////////////////////////////////////////////////////
// Name:        include/config/config_manager.hpp
// Purpose:     Thread-safe configuration reflection architecture
// Author:      Wanjare <wanjare@magpiny.dev>
// Created:     2026-06-12
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

#pragma once

// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <functional>
#include <glaze/glaze.hpp>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "common/constants.hpp"

namespace malama::config {

/**
 * @brief Validates a CSS/HTML hex color string (#RRGGBB).
 */
[[nodiscard]] auto is_valid_hex_color(std::string_view color) noexcept -> bool;

/**
 * @brief Returns color if valid #RRGGBB, otherwise returns fallback.
 */
[[nodiscard]] auto sanitize_hex_color(std::string_view color, std::string_view fallback) noexcept
    -> std::string;

/**
 * @brief Ollama endpoint settings and model defaults.
 */
struct EngineConfig final {
    std::string m_host{constants::default_ollama_host};
    std::string m_port{constants::default_ollama_port};
    std::string m_active_model{constants::fallback_model_name};
    bool m_thinking_enabled{false};
};

/**
 * @brief UI styling rules, colors, and typography settings.
 */
struct AppearanceConfig final {
    std::string m_theme_name{"malama_fluent2_dark"};
    std::string m_bg_color{constants::chatpanel_bg_color};
    std::string m_surface_color{constants::chatinput_bg_color};
    std::string m_text_primary{constants::chatinput_text_color};
    std::string m_text_accent{constants::headers_text_color};
    std::string m_code_bg{constants::codeblock_bg_color};
    std::string m_code_keyword{"#ff7b72"};
    std::string m_code_string{"#a5d6ff"};
    std::string m_code_type{"#d2a8ff"};
    std::string m_code_comment{"#8b949e"};
    std::string m_code_line_num{"#666666"};

    // Sidebar customization
    std::string m_sidebar_bg{constants::sidebar_bg_color};
    std::string m_sidebar_text{constants::body_text_color};

    // Dedicated chat canvas customization
    std::string m_chat_bg{constants::chatpanel_bg_color};
    std::string m_chat_text{constants::chatinput_text_color};
    int m_chat_font_size{constants::default_font_size};
    std::string m_chat_font_family{"Sans"};

    // Global UI font settings
    int m_font_size{constants::default_font_size};
    std::string m_font_family{"Sans"};
};

/**
 * @brief Interactive delay metrics and UI timing options.
 */
struct InteractionConfig final {
    int m_typewriter_delay_ms{constants::typewriter_delay_timer_ms};
};

/**
 * @brief Consolidated root application configuration state structure.
 */
struct AppConfig final {
    EngineConfig m_engine{};
    AppearanceConfig m_appearance{};
    InteractionConfig m_interaction{};
};

/**
 * @brief Singleton configuration controller handling file I/O and UI observers.
 */
class ConfigManager final {
   public:
    static auto get_instance() noexcept -> ConfigManager &;

    ~ConfigManager() = default;

    ConfigManager(const ConfigManager &) = delete;
    auto operator=(const ConfigManager &) -> ConfigManager & = delete;
    ConfigManager(ConfigManager &&) noexcept = delete;
    auto operator=(ConfigManager &&) noexcept -> ConfigManager & = delete;

    /**
     * @brief Resolve XDG-compliant configuration file path ($XDG_CONFIG_HOME/malama/malama_config.json).
     */
    [[nodiscard]] static auto resolve_default_config_path() noexcept -> std::filesystem::path;

    /**
     * @brief Load configuration from JSON disk file into memory.
     *        If filepath is empty, resolves XDG config path automatically.
     */
    auto load_config(const std::string &filepath = "") noexcept -> void;

    /**
     * @brief Save active configuration state to JSON file on disk with 0600 permissions.
     *        If filepath is empty, writes to the active resolved config path.
     */
    auto save_config(const std::string &filepath = "") noexcept -> void;

    /**
     * @brief Thread-safe getter for current AppConfig state.
     */
    [[nodiscard]] auto get_config() const noexcept -> AppConfig;

    /**
     * @brief Update active AppConfig and flush changes to observers and disk.
     */
    auto update_config(const AppConfig &new_config, const std::string &filepath = "") noexcept
        -> void;

    using observer_callback = std::function<void(const AppConfig &)>;

    /**
     * @brief Register UI observer callback triggered on configuration changes.
     */
    auto register_observer(observer_callback callback) noexcept -> void;

   private:
    ConfigManager() = default;

    void sanitize_config_locked() noexcept;
    void write_config_file_locked(const std::filesystem::path &target_path) noexcept;

    AppConfig m_current_config{};
    std::filesystem::path m_config_path{};
    std::vector<observer_callback> m_observers{};
    mutable std::mutex m_mutex{};
};

}  // namespace malama::config

template<>
struct glz::meta<malama::config::EngineConfig> {
    using Type = malama::config::EngineConfig;
    static constexpr auto value =
        glz::object("host", &Type::m_host, "port", &Type::m_port, "active_model",
                    &Type::m_active_model, "thinking_enabled", &Type::m_thinking_enabled);
};

template<>
struct glz::meta<malama::config::AppearanceConfig> {
    using Type = malama::config::AppearanceConfig;
    static constexpr auto value = glz::object(
        "theme_name", &Type::m_theme_name, "bg_color", &Type::m_bg_color, "surface_color",
        &Type::m_surface_color, "text_primary", &Type::m_text_primary, "text_accent",
        &Type::m_text_accent, "code_bg", &Type::m_code_bg, "code_keyword", &Type::m_code_keyword,
        "code_string", &Type::m_code_string, "code_type", &Type::m_code_type, "code_comment",
        &Type::m_code_comment, "code_line_num", &Type::m_code_line_num, "sidebar_bg",
        &Type::m_sidebar_bg, "sidebar_text", &Type::m_sidebar_text, "chat_bg", &Type::m_chat_bg,
        "chat_text", &Type::m_chat_text, "chat_font_size", &Type::m_chat_font_size,
        "chat_font_family", &Type::m_chat_font_family, "font_size", &Type::m_font_size,
        "font_family", &Type::m_font_family);
};

template<>
struct glz::meta<malama::config::InteractionConfig> {
    using Type = malama::config::InteractionConfig;
    static constexpr auto value = glz::object("typewriter_delay_ms", &Type::m_typewriter_delay_ms);
};

template<>
struct glz::meta<malama::config::AppConfig> {
    using Type = malama::config::AppConfig;
    static constexpr auto value =
        glz::object("engine", &Type::m_engine, "appearance", &Type::m_appearance, "interaction",
                    &Type::m_interaction);
};
