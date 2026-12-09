#pragma once

#include <filesystem>
#include <string>

namespace ra::storage {

struct SavedSession {
    std::string username;
    std::string token;
};

class TokenStore {
public:
    explicit TokenStore(std::filesystem::path data_dir = {});

    void set_data_dir(std::filesystem::path data_dir);

    bool has_session() const;
    bool load(SavedSession& out) const;
    bool save(const std::string& username, const std::string& token) const;
    void clear() const;

    std::filesystem::path session_file_path() const;

private:
    std::filesystem::path data_dir_;
};

} // namespace ra::storage
