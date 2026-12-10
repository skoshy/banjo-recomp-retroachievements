#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ra::storage {

std::string sha256_hex(const std::string& input);

struct CachedProfile {
    std::string username;
    std::string display_name;
    uint32_t score = 0;
    uint32_t score_softcore = 0;
    uint64_t cached_at = 0;
};

struct UnlockRecord {
    uint32_t id = 0;
    uint64_t when = 0;
};

struct PendingAwardEntry {
    uint32_t index = 0;
    uint32_t achievement_id = 0;
    std::string game_hash;
    int32_t hardcore = 0; // Always 0 (Casual Mode only)
    uint64_t unlocked_at = 0;
    uint32_t fail_count = 0;
    std::string prev_hash;
    std::string hash;
};

struct LedgerLoadResult {
    bool ok = false;
    bool corrupted = false;
    int32_t corrupted_index = -1;
    std::string error_message;
    std::vector<PendingAwardEntry> entries;
};

struct QuarantinedAwardEntry {
    uint32_t achievement_id = 0;
    std::string game_hash;
    uint64_t unlocked_at = 0;
    std::string reason;
};

class OfflineStore {
public:
    explicit OfflineStore(std::filesystem::path data_dir = {});

    void set_data_dir(std::filesystem::path data_dir);
    std::filesystem::path user_dir(const std::string& username) const;

    bool has_cached_bundle(const std::string& username) const;

    bool save_profile(const CachedProfile& profile) const;
    bool load_profile(const std::string& username, CachedProfile& out_profile) const;

    bool save_achievement_sets(const std::string& username, const std::string& raw_json) const;
    bool load_achievement_sets(const std::string& username, std::string& out_json) const;

    bool save_confirmed_unlocks(const std::string& username, const std::vector<UnlockRecord>& unlocks) const;
    bool load_confirmed_unlocks(const std::string& username, std::vector<UnlockRecord>& out_unlocks) const;
    bool add_confirmed_unlock(const std::string& username, uint32_t achievement_id, uint64_t when) const;

    LedgerLoadResult load_and_verify_ledger(const std::string& username) const;
    bool append_pending_unlock(const std::string& username,
                               uint32_t achievement_id,
                               const std::string& game_hash,
                               int32_t hardcore,
                               uint64_t unlocked_at,
                               std::string& err_out) const;
    bool remove_pending_ids(const std::string& username, const std::vector<uint32_t>& ids) const;
    bool increment_entry_fail_count(const std::string& username,
                                    uint32_t achievement_id,
                                    uint32_t max_failures,
                                    const std::string& reason,
                                    bool& quarantined_out) const;
    void clear_pending_ledger(const std::string& username) const;
    uint32_t get_pending_count(const std::string& username) const;

    std::vector<QuarantinedAwardEntry> load_quarantined(const std::string& username) const;

    static std::string compute_entry_hash(const std::string& username,
                                          uint32_t index,
                                          uint32_t achievement_id,
                                          const std::string& game_hash,
                                          uint64_t unlocked_at,
                                          const std::string& prev_hash);

    static std::string build_offline_login_json(const std::string& username,
                                                const std::string& token,
                                                const CachedProfile& profile);
    static std::string build_start_session_json(const std::vector<UnlockRecord>& confirmed_unlocks,
                                                const std::vector<PendingAwardEntry>& pending_entries,
                                                uint64_t server_now);
    static std::string build_offline_award_json(uint32_t achievement_id,
                                                uint32_t score,
                                                uint32_t softcore_score,
                                                uint32_t remaining);

private:
    static std::string sanitize_username(const std::string& username);

    std::filesystem::path profile_path(const std::string& username) const;
    std::filesystem::path achievement_sets_path(const std::string& username) const;
    std::filesystem::path unlocks_path(const std::string& username) const;
    std::filesystem::path ledger_path(const std::string& username) const;
    std::filesystem::path quarantine_path(const std::string& username) const;

    bool write_ledger_entries(const std::string& username, const std::vector<PendingAwardEntry>& entries) const;
    bool append_quarantined_entry(const std::string& username, const QuarantinedAwardEntry& entry) const;

    std::filesystem::path data_dir_;
};

} // namespace ra::storage
