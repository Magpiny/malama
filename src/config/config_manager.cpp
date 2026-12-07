// /////////////////////////////////////////////////////////////////////////////
// Name:        src/config/config_manager.cpp
// Purpose:     Thread-safe configuration reflection architecture implementation
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-12
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "config/config_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <spdlog/spdlog.h>

namespace malama::config {

namespace {

constexpr int min_font_size = 8;
constexpr int max_font_size = 40;

}  // namespace

auto is_valid_hex_color(std::string_view color) noexcept -> bool {
    if (color.size() != 7UZ || color.front() != '#') {
        return false;
    }
    return std::ranges::all_of(color.substr(1UZ), [](char ch) {
        return std::isxdigit(static_cast<unsigned char>(ch)) != 0;
    });
}

auto sanitize_hex_color(std::string_view color, std::string_view fallback) noexcept -> std::string {
    if (is_valid_hex_color(color)) {
        return std::string(color);
    }
    return std::string(fallback);
}

auto ConfigManager::get_instance() noexcept -> ConfigManager & {
    static ConfigManager instance;
    return instance;
}

auto ConfigManager::resolve_default_config_path() noexcept -> std::filesystem::path {
    namespace fs = std::filesystem;
    if (const char *xdg_config = std::getenv("XDG_CONFIG_HOME");
        xdg_config != nullptr && xdg_config[0] != '\0') {
        return fs::path(xdg_config) / "malama" / "malama_config.json";
    }
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return fs::path(home) / ".config" / "malama" / "malama_config.json";
    }
    return fs::path("malama_config.json");
}

void ConfigManager::sanitize_config_locked() noexcept {
    auto &app = m_current_config.m_appearance;
    app.m_bg_color = sanitize_hex_color(app.m_bg_color, constants::chatpanel_bg_color);
    app.m_surface_color = sanitize_hex_color(app.m_surface_color, constants::chatinput_bg_color);
    app.m_text_primary = sanitize_hex_color(app.m_text_primary, constants::chatinput_text_color);
    app.m_text_accent = sanitize_hex_color(app.m_text_accent, constants::headers_text_color);
    app.m_code_bg = sanitize_hex_color(app.m_code_bg, constants::codeblock_bg_color);
    app.m_code_keyword = sanitize_hex_color(app.m_code_keyword, "#ff7b72");
    app.m_code_string = sanitize_hex_color(app.m_code_string, "#a5d6ff");
    app.m_code_type = sanitize_hex_color(app.m_code_type, "#d2a8ff");
    app.m_code_comment = sanitize_hex_color(app.m_code_comment, "#8b949e");
    app.m_code_line_num = sanitize_hex_color(app.m_code_line_num, "#666666");
    app.m_sidebar_bg = sanitize_hex_color(app.m_sidebar_bg, constants::sidebar_bg_color);
    app.m_sidebar_text = sanitize_hex_color(app.m_sidebar_text, constants::body_text_color);
    app.m_chat_bg = sanitize_hex_color(app.m_chat_bg, app.m_bg_color);
    app.m_chat_text = sanitize_hex_color(app.m_chat_text, app.m_text_primary);

    app.m_font_size = std::clamp(app.m_font_size, min_font_size, max_font_size);
    app.m_chat_font_size = std::clamp(app.m_chat_font_size, min_font_size, max_font_size);

    // Strip any control chars / CR / LF from host and port to prevent header injection
    auto strip_ctrl = [](std::string &value) {
        std::erase_if(value, [](char ch) {
            const auto uch = static_cast<unsigned char>(ch);
            return uch < 0x20U || uch == 0x7FU || std::isspace(uch) != 0;
        });
    };
    strip_ctrl(m_current_config.m_engine.m_host);
    strip_ctrl(m_current_config.m_engine.m_port);
    if (m_current_config.m_engine.m_host.empty()) {
        m_current_config.m_engine.m_host = std::string(constants::default_ollama_host);
    }
    if (m_current_config.m_engine.m_port.empty()) {
        m_current_config.m_engine.m_port = std::string(constants::default_ollama_port);
    }
}

void ConfigManager::write_config_file_locked(const std::filesystem::path &target_path) noexcept {
    namespace fs = std::filesystem;
    std::error_code fs_err;

    if (target_path.has_parent_path()) {
        fs::create_directories(target_path.parent_path(), fs_err);
        if (!fs_err) {
            fs::permissions(target_path.parent_path(), fs::perms::owner_all,
                            fs::perm_options::replace, fs_err);
        }
    }

    std::string json_buffer;
    if (auto err = glz::write_json(m_current_config, json_buffer); err) {
        spdlog::error("Failed to serialize application configuration.");
        return;
    }

    std::ofstream out_stream(target_path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out_stream.is_open()) {
        spdlog::error("Failed to persist application configuration to disk: {}",
                      target_path.string());
        return;
    }
    out_stream.write(json_buffer.data(), static_cast<std::streamsize>(json_buffer.size()));
    out_stream.close();

    fs::permissions(target_path, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, fs_err);
    spdlog::info("Application configuration written to {}", target_path.string());
}

auto ConfigManager::load_config(const std::string &filepath) noexcept -> void {
    std::lock_guard<std::mutex> lock(m_mutex);

    m_config_path =
        filepath.empty() ? resolve_default_config_path() : std::filesystem::path(filepath);

    std::error_code fs_err;
    if (!std::filesystem::exists(m_config_path, fs_err) || fs_err) {
        // One-time migration fallback from legacy CWD malama_config.json if present
        const std::filesystem::path legacy_path("malama_config.json");
        if (filepath.empty() && std::filesystem::exists(legacy_path, fs_err) && !fs_err) {
            std::string legacy_buf;
            if (auto err = glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(
                    m_current_config, legacy_path.string(), legacy_buf);
                !err) {
                sanitize_config_locked();
                write_config_file_locked(m_config_path);
                spdlog::info("Migrated legacy configuration to {}", m_config_path.string());
                return;
            }
        }
        spdlog::warn("Config file not found at {}. Writing default configuration.",
                     m_config_path.string());
        sanitize_config_locked();
        write_config_file_locked(m_config_path);
        return;
    }

    std::string buffer;
    if (auto err = glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(
            m_current_config, m_config_path.string(), buffer);
        err) {
        spdlog::warn("Failed to parse config file: {}. Preserving defaults.",
                     m_config_path.string());
        sanitize_config_locked();
        write_config_file_locked(m_config_path);
    } else {
        sanitize_config_locked();
        spdlog::info("Successfully loaded application configuration from {}",
                     m_config_path.string());
    }
}

auto ConfigManager::save_config(const std::string &filepath) noexcept -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::filesystem::path target_path =
        !filepath.empty()       ? std::filesystem::path(filepath)
        : !m_config_path.empty() ? m_config_path
                                 : resolve_default_config_path();
    sanitize_config_locked();
    write_config_file_locked(target_path);
}

auto ConfigManager::get_config() const noexcept -> AppConfig {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_current_config;
}

auto ConfigManager::update_config(const AppConfig &new_config, const std::string &filepath) noexcept
    -> void {
    std::vector<observer_callback> observers_snapshot;
    AppConfig sanitized_copy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_current_config = new_config;
        sanitize_config_locked();
        sanitized_copy = m_current_config;

        const std::filesystem::path target_path =
            !filepath.empty()       ? std::filesystem::path(filepath)
            : !m_config_path.empty() ? m_config_path
                                     : resolve_default_config_path();
        write_config_file_locked(target_path);
        observers_snapshot = m_observers;
    }

    for (const auto &observer : observers_snapshot) {
        if (observer) {
            observer(sanitized_copy);
        }
    }
}

auto ConfigManager::register_observer(observer_callback callback) noexcept -> void {
    AppConfig snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_observers.push_back(callback);
        snapshot = m_current_config;
    }

    if (callback) {
        callback(snapshot);
    }
}

}  // namespace malama::config
