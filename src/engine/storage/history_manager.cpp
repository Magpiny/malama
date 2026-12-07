/////////////////////////////////////////////////////////////////////////////
// Name:        src/engine/storage/history_manager.cpp
// Purpose:     Implements thread-safe, transaction-locked queries for history
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-06-11
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
/////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "engine/storage/history_manager.hpp"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <chrono>
#include <sqlite3.h>

namespace malama::engine::storage {

namespace {

[[nodiscard]] auto safe_column_text(sqlite3_stmt *stmt, int col) -> std::string {
    const auto *raw = reinterpret_cast<const char *>(sqlite3_column_text(stmt, col));
    return (raw != nullptr) ? std::string(raw) : std::string{};
}

}  // namespace

HistoryManager::HistoryManager(std::filesystem::path storage_dir)
    : m_storage_dir(std::move(storage_dir)) {
    std::error_code fs_err;
    if (!std::filesystem::exists(m_storage_dir, fs_err)) {
        std::filesystem::create_directories(m_storage_dir, fs_err);
    }
    std::filesystem::permissions(m_storage_dir, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, fs_err);
    m_db_path = m_storage_dir / "history.db";
    InitializeDatabase();
}

auto HistoryManager::GenerateUuidString() -> std::string {
    thread_local boost::uuids::random_generator generator;
    return boost::uuids::to_string(generator());
}

auto HistoryManager::GetCurrentEpoch() -> uint64_t {
    auto time_point = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(time_point).count());
}

auto HistoryManager::InitializeDatabase() noexcept -> bool {
    std::lock_guard<std::mutex> lock(m_mutex);

    int result_code = sqlite3_open(m_db_path.c_str(), &m_db_handle);
    if (result_code != SQLITE_OK) {
        return false;
    }

    std::error_code perm_err;
    std::filesystem::permissions(m_db_path,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, perm_err);

    // Enforce ON DELETE CASCADE, WAL concurrency, and bounded 2 MB page cache
    sqlite3_exec(m_db_handle, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
    sqlite3_exec(m_db_handle, "PRAGMA journal_mode = WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(m_db_handle, "PRAGMA cache_size = -2000;", nullptr, nullptr, nullptr);

    const char *sql_sessions =
        "CREATE TABLE IF NOT EXISTS sessions ("
        "session_id TEXT PRIMARY KEY, "
        "title TEXT, "
        "created_at INTEGER, "
        "updated_at INTEGER, "
        "is_pinned INTEGER DEFAULT 0, "
        "temperature REAL DEFAULT 0.7, "
        "top_p REAL DEFAULT 0.9, "
        "top_k INTEGER DEFAULT 40, "
        "repeat_penalty REAL DEFAULT 1.1, "
        "num_ctx INTEGER DEFAULT 8192, "
        "system_prompt TEXT DEFAULT '');";

    char *error_message = nullptr;
    result_code = sqlite3_exec(m_db_handle, sql_sessions, nullptr, nullptr, &error_message);
    if (result_code != SQLITE_OK) {
        sqlite3_free(error_message);
        return false;
    }

    // NON-DESTRUCTIVE SCHEMA UPGRADE: Safe column additions for pre-v0.3.0 databases
    std::array<std::string, 6> alter_queries = {
        "ALTER TABLE sessions ADD COLUMN temperature REAL DEFAULT 0.7;",
        "ALTER TABLE sessions ADD COLUMN top_p REAL DEFAULT 0.9;",
        "ALTER TABLE sessions ADD COLUMN top_k INTEGER DEFAULT 40;",
        "ALTER TABLE sessions ADD COLUMN repeat_penalty REAL DEFAULT 1.1;",
        "ALTER TABLE sessions ADD COLUMN num_ctx INTEGER DEFAULT 16384;",
        "ALTER TABLE sessions ADD COLUMN system_prompt TEXT DEFAULT '';"};

    for (const std::string &query : alter_queries) {
        sqlite3_exec(m_db_handle, query.c_str(), nullptr, nullptr, nullptr);
    }

    const char *sql_messages =
        "CREATE TABLE IF NOT EXISTS messages ("
        "message_id TEXT PRIMARY KEY, "
        "session_id TEXT, "
        "role INTEGER, "
        "content TEXT, "
        "timestamp INTEGER, "
        "is_starred INTEGER DEFAULT 0, "
        "FOREIGN KEY(session_id) REFERENCES sessions(session_id) ON DELETE CASCADE);";

    result_code = sqlite3_exec(m_db_handle, sql_messages, nullptr, nullptr, &error_message);
    if (result_code != SQLITE_OK) {
        sqlite3_free(error_message);
        return false;
    }
    return true;
}

auto HistoryManager::CreateSession(const std::string &initial_title,
                                   const core::ModelParameters &params) -> core::SessionMetadata {
    std::lock_guard<std::mutex> lock(m_mutex);

    core::SessionMetadata metadata;
    metadata.m_session_id = GenerateUuidString();
    metadata.m_title = initial_title;
    metadata.m_created_at = GetCurrentEpoch();
    metadata.m_updated_at = metadata.m_created_at;
    metadata.m_is_pinned = false;
    metadata.m_parameters = params;

    if (m_db_handle == nullptr) {
        return metadata;
    }

    const char *sql_insert =
        "INSERT INTO sessions (session_id, title, created_at, updated_at, is_pinned, "
        "temperature, top_p, top_k, repeat_penalty, num_ctx, system_prompt) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_insert, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, metadata.m_session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement_ptr, 2, metadata.m_title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement_ptr, 3, static_cast<sqlite3_int64>(metadata.m_created_at));
        sqlite3_bind_int64(statement_ptr, 4, static_cast<sqlite3_int64>(metadata.m_updated_at));
        sqlite3_bind_int(statement_ptr, 5, metadata.m_is_pinned ? 1 : 0);
        sqlite3_bind_double(statement_ptr, 6,
                            static_cast<double>(metadata.m_parameters.m_temperature));
        sqlite3_bind_double(statement_ptr, 7, static_cast<double>(metadata.m_parameters.m_top_p));
        sqlite3_bind_int(statement_ptr, 8, metadata.m_parameters.m_top_k);
        sqlite3_bind_double(statement_ptr, 9,
                            static_cast<double>(metadata.m_parameters.m_repeat_penalty));
        sqlite3_bind_int(statement_ptr, 10, static_cast<int>(metadata.m_parameters.m_num_ctx));
        sqlite3_bind_text(statement_ptr, 11, metadata.m_parameters.m_system_prompt.c_str(), -1,
                          SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
    return metadata;
}

auto HistoryManager::DeleteSession(const std::string &session_id) -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_delete = "DELETE FROM sessions WHERE session_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_delete, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::UpdateSessionTitle(const std::string &session_id, const std::string &new_title)
    -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_update = "UPDATE sessions SET title = ?, updated_at = ? WHERE session_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_update, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, new_title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement_ptr, 2, static_cast<sqlite3_int64>(GetCurrentEpoch()));
        sqlite3_bind_text(statement_ptr, 3, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::UpdateSessionParameters(const std::string &session_id,
                                             const core::ModelParameters &params) -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_update =
        "UPDATE sessions SET temperature = ?, top_p = ?, top_k = ?, repeat_penalty = ?, "
        "num_ctx = ?, system_prompt = ?, updated_at = ? WHERE session_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_update, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_double(statement_ptr, 1, static_cast<double>(params.m_temperature));
        sqlite3_bind_double(statement_ptr, 2, static_cast<double>(params.m_top_p));
        sqlite3_bind_int(statement_ptr, 3, params.m_top_k);
        sqlite3_bind_double(statement_ptr, 4, static_cast<double>(params.m_repeat_penalty));
        sqlite3_bind_int(statement_ptr, 5, static_cast<int>(params.m_num_ctx));
        sqlite3_bind_text(statement_ptr, 6, params.m_system_prompt.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement_ptr, 7, static_cast<sqlite3_int64>(GetCurrentEpoch()));
        sqlite3_bind_text(statement_ptr, 8, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::ToggleSessionPin(const std::string &session_id) -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_toggle = "UPDATE sessions SET is_pinned = NOT is_pinned WHERE session_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_toggle, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::AppendMessage(const std::string &session_id, const core::Message &message)
    -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_insert =
        "INSERT INTO messages (message_id, session_id, role, content, timestamp, is_starred) "
        "VALUES (?, ?, ?, ?, ?, ?);";

    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_insert, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        std::string msg_id = message.m_id.empty() ? GenerateUuidString() : message.m_id;
        sqlite3_bind_text(statement_ptr, 1, msg_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement_ptr, 2, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement_ptr, 3, static_cast<int>(message.m_role));
        sqlite3_bind_text(statement_ptr, 4, message.m_content.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement_ptr, 5, static_cast<sqlite3_int64>(message.m_timestamp));
        sqlite3_bind_int(statement_ptr, 6, message.m_is_starred ? 1 : 0);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }

    const char *sql_touch = "UPDATE sessions SET updated_at = ? WHERE session_id = ?;";
    if (sqlite3_prepare_v2(m_db_handle, sql_touch, -1, &statement_ptr, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(statement_ptr, 1, static_cast<sqlite3_int64>(GetCurrentEpoch()));
        sqlite3_bind_text(statement_ptr, 2, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::ToggleMessageStar(const std::string &session_id, const std::string &message_id)
    -> void {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle == nullptr) {
        return;
    }

    const char *sql_star =
        "UPDATE messages SET is_starred = NOT is_starred "
        "WHERE session_id = ? AND message_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_star, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement_ptr, 2, message_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement_ptr);
        sqlite3_finalize(statement_ptr);
    }
}

auto HistoryManager::LoadAllMetadata() const -> std::vector<core::SessionMetadata> {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<core::SessionMetadata> metadata_list;
    if (m_db_handle == nullptr) {
        return metadata_list;
    }

    const char *sql_select =
        "SELECT session_id, title, created_at, updated_at, is_pinned, "
        "temperature, top_p, top_k, repeat_penalty, num_ctx, system_prompt FROM sessions;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_select, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        while (sqlite3_step(statement_ptr) == SQLITE_ROW) {
            core::SessionMetadata metadata;
            metadata.m_session_id = safe_column_text(statement_ptr, 0);
            metadata.m_title = safe_column_text(statement_ptr, 1);
            metadata.m_created_at = static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 2));
            metadata.m_updated_at = static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 3));
            metadata.m_is_pinned = sqlite3_column_int(statement_ptr, 4) != 0;
            metadata.m_parameters.m_temperature =
                static_cast<float>(sqlite3_column_double(statement_ptr, 5));
            metadata.m_parameters.m_top_p =
                static_cast<float>(sqlite3_column_double(statement_ptr, 6));
            metadata.m_parameters.m_top_k = sqlite3_column_int(statement_ptr, 7);
            metadata.m_parameters.m_repeat_penalty =
                static_cast<float>(sqlite3_column_double(statement_ptr, 8));
            metadata.m_parameters.m_num_ctx =
                static_cast<uint32_t>(sqlite3_column_int(statement_ptr, 9));
            metadata.m_parameters.m_system_prompt = safe_column_text(statement_ptr, 10);

            metadata_list.push_back(std::move(metadata));
        }
        sqlite3_finalize(statement_ptr);
    }
    return metadata_list;
}

auto HistoryManager::LoadSession(const std::string &session_id) const
    -> std::optional<core::ChatSession> {
    std::lock_guard<std::mutex> lock(m_mutex);
    core::ChatSession session_obj;
    bool session_exists = false;

    if (m_db_handle == nullptr) {
        return std::nullopt;
    }

    const char *sql_session =
        "SELECT session_id, title, created_at, updated_at, is_pinned, "
        "temperature, top_p, top_k, repeat_penalty, num_ctx, system_prompt "
        "FROM sessions WHERE session_id = ?;";
    sqlite3_stmt *statement_ptr = nullptr;
    int result_code = sqlite3_prepare_v2(m_db_handle, sql_session, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(statement_ptr) == SQLITE_ROW) {
            session_obj.m_metadata.m_session_id = safe_column_text(statement_ptr, 0);
            session_obj.m_metadata.m_title = safe_column_text(statement_ptr, 1);
            session_obj.m_metadata.m_created_at =
                static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 2));
            session_obj.m_metadata.m_updated_at =
                static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 3));
            session_obj.m_metadata.m_is_pinned = sqlite3_column_int(statement_ptr, 4) != 0;
            session_obj.m_metadata.m_parameters.m_temperature =
                static_cast<float>(sqlite3_column_double(statement_ptr, 5));
            session_obj.m_metadata.m_parameters.m_top_p =
                static_cast<float>(sqlite3_column_double(statement_ptr, 6));
            session_obj.m_metadata.m_parameters.m_top_k = sqlite3_column_int(statement_ptr, 7);
            session_obj.m_metadata.m_parameters.m_repeat_penalty =
                static_cast<float>(sqlite3_column_double(statement_ptr, 8));
            session_obj.m_metadata.m_parameters.m_num_ctx =
                static_cast<uint32_t>(sqlite3_column_int(statement_ptr, 9));
            session_obj.m_metadata.m_parameters.m_system_prompt =
                safe_column_text(statement_ptr, 10);

            session_exists = true;
        }
        sqlite3_finalize(statement_ptr);
    }

    if (!session_exists) {
        return std::nullopt;
    }

    const char *sql_messages =
        "SELECT message_id, role, content, timestamp, is_starred "
        "FROM messages WHERE session_id = ? ORDER BY timestamp ASC;";
    result_code = sqlite3_prepare_v2(m_db_handle, sql_messages, -1, &statement_ptr, nullptr);
    if (result_code == SQLITE_OK) {
        sqlite3_bind_text(statement_ptr, 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(statement_ptr) == SQLITE_ROW) {
            core::Message message_obj;
            message_obj.m_id = safe_column_text(statement_ptr, 0);
            message_obj.m_role =
                static_cast<core::MessageRole>(sqlite3_column_int(statement_ptr, 1));
            message_obj.m_content = safe_column_text(statement_ptr, 2);
            message_obj.m_timestamp = static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 3));
            message_obj.m_is_starred = sqlite3_column_int(statement_ptr, 4) != 0;
            session_obj.m_messages.push_back(std::move(message_obj));
        }
        sqlite3_finalize(statement_ptr);
    }
    return session_obj;
}

auto HistoryManager::LoadStarredMessages() const -> std::vector<StarredMessageEntry> {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<StarredMessageEntry> results;
    if (m_db_handle == nullptr) {
        return results;
    }

    const char *sql_starred =
        "SELECT m.session_id, s.title, m.message_id, m.role, m.content, m.timestamp "
        "FROM messages m "
        "JOIN sessions s ON s.session_id = m.session_id "
        "WHERE m.is_starred = 1 "
        "ORDER BY m.timestamp DESC;";

    sqlite3_stmt *statement_ptr = nullptr;
    if (sqlite3_prepare_v2(m_db_handle, sql_starred, -1, &statement_ptr, nullptr) == SQLITE_OK) {
        while (sqlite3_step(statement_ptr) == SQLITE_ROW) {
            StarredMessageEntry entry;
            entry.m_session_id = safe_column_text(statement_ptr, 0);
            entry.m_session_title = safe_column_text(statement_ptr, 1);
            entry.m_message.m_id = safe_column_text(statement_ptr, 2);
            entry.m_message.m_role =
                static_cast<core::MessageRole>(sqlite3_column_int(statement_ptr, 3));
            entry.m_message.m_content = safe_column_text(statement_ptr, 4);
            entry.m_message.m_timestamp =
                static_cast<uint64_t>(sqlite3_column_int64(statement_ptr, 5));
            entry.m_message.m_is_starred = true;
            results.push_back(std::move(entry));
        }
        sqlite3_finalize(statement_ptr);
    }
    return results;
}

HistoryManager::~HistoryManager() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db_handle != nullptr) {
        sqlite3_close(m_db_handle);
        m_db_handle = nullptr;
    }
}

}  // namespace malama::engine::storage
