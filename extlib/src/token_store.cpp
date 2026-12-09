#include "token_store.hpp"

#include <cctype>
#include <fstream>
#include <sstream>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace ra::storage {

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

bool extract_json_string(const std::string& json, const std::string& key, std::string& value_out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) {
        return false;
    }
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return false;
    }
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
    if (pos >= json.size() || json[pos] != '\"') {
        return false;
    }
    ++pos;
    std::string out;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\"') {
            value_out = std::move(out);
            return true;
        }
        if (c == '\\' && pos < json.size()) {
            char esc = json[pos++];
            switch (esc) {
                case '\"': out.push_back('\"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:   out.push_back(esc); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

} // namespace

TokenStore::TokenStore(std::filesystem::path data_dir)
    : data_dir_(std::move(data_dir)) {}

void TokenStore::set_data_dir(std::filesystem::path data_dir) {
    data_dir_ = std::move(data_dir);
}

std::filesystem::path TokenStore::session_file_path() const {
    if (data_dir_.empty()) {
        return {};
    }
    return data_dir_ / "ra_session.json";
}

bool TokenStore::has_session() const {
    SavedSession s;
    return load(s);
}

bool TokenStore::load(SavedSession& out) const {
    auto path = session_file_path();
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string content = ss.str();

    std::string user, token;
    if (!extract_json_string(content, "username", user) ||
        !extract_json_string(content, "token", token)) {
        return false;
    }
    if (user.empty() || token.empty()) {
        return false;
    }
    out.username = std::move(user);
    out.token = std::move(token);
    return true;
}

bool TokenStore::save(const std::string& username, const std::string& token) const {
    auto path = session_file_path();
    if (path.empty() || username.empty() || token.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out << "{\n"
        << "  \"username\": \"" << json_escape(username) << "\",\n"
        << "  \"token\": \"" << json_escape(token) << "\"\n"
        << "}\n";
    out.close();

#if !defined(_WIN32)
    ::chmod(path.c_str(), S_IRUSR | S_IWUSR);
#endif
    return !out.fail();
}

void TokenStore::clear() const {
    auto path = session_file_path();
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

} // namespace ra::storage
