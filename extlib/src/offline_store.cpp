#include "offline_store.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_set>

namespace ra::storage {

namespace {

// Standard SHA-256 implementation (FIPS 180-4)
constexpr std::array<uint32_t, 64> kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

bool atomic_write_file(const std::filesystem::path& path, const std::string& content) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::filesystem::path tmp = path;
    tmp += ".tmp";

    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (out.fail()) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }

    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        // Windows rename does not overwrite an existing destination reliably.
        std::error_code rm_ec;
        std::filesystem::remove(path, rm_ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::filesystem::remove(tmp, rm_ec);
            return false;
        }
    }
    return true;
}

bool read_file_bytes(const std::filesystem::path& path, std::string& out) {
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
    if (in.bad()) {
        return false;
    }
    out = ss.str();
    return true;
}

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
                } else {
                    char buf[8] = {};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                }
                break;
        }
    }
    return out;
}

// Strict lightweight JSON AST parser for internal persisted files
struct JsonValue {
    enum class Type {
        Null,
        Bool,
        Int,
        String,
        Array,
        Object
    };

    Type type = Type::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::map<std::string, JsonValue> obj_val;

    const JsonValue* find(const std::string& k) const {
        if (type != Type::Object) {
            return nullptr;
        }
        auto it = obj_val.find(k);
        return (it == obj_val.end()) ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : src_(src) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out)) {
            return false;
        }
        skip_ws();
        return pos_ == src_.size();
    }

private:
    void skip_ws() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out) {
        skip_ws();
        if (pos_ >= src_.size()) {
            return false;
        }
        char c = src_[pos_];
        if (c == '{') return parse_object(out);
        if (c == '[') return parse_array(out);
        if (c == '\"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return parse_string(out.str_val);
        }
        if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = JsonValue{};
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parse_int(out);
        }
        return false;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '\"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '\"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return false;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    return false;
                }
                char esc = src_[pos_++];
                switch (esc) {
                    case '\"': out.push_back('\"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) {
                            return false;
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                            else return false;
                        }
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_int(JsonValue& out) {
        size_t start = pos_;
        if (src_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            return false;
        }
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
            return false; // Only integer numeric fields are valid in store files
        }
        try {
            size_t idx = 0;
            std::string num_str = src_.substr(start, pos_ - start);
            long long val = std::stoll(num_str, &idx, 10);
            if (idx != num_str.size()) {
                return false;
            }
            out = JsonValue{};
            out.type = JsonValue::Type::Int;
            out.int_val = static_cast<int64_t>(val);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool parse_array(JsonValue& out) {
        if (pos_ >= src_.size() || src_[pos_] != '[') {
            return false;
        }
        ++pos_;
        out = JsonValue{};
        out.type = JsonValue::Type::Array;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            if (!parse_value(elem)) {
                return false;
            }
            out.arr_val.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) {
                return false;
            }
            if (src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') {
                return false;
            }
            ++pos_;
        }
        return false;
    }

    bool parse_object(JsonValue& out) {
        if (pos_ >= src_.size() || src_[pos_] != '{') {
            return false;
        }
        ++pos_;
        out = JsonValue{};
        out.type = JsonValue::Type::Object;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val)) {
                return false;
            }
            out.obj_val[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= src_.size()) {
                return false;
            }
            if (src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') {
                return false;
            }
            ++pos_;
        }
        return false;
    }

    const std::string& src_;
    size_t pos_ = 0;
};

bool get_req_str(const JsonValue& obj, const char* key, std::string& out) {
    const JsonValue* v = obj.find(key);
    if (!v || v->type != JsonValue::Type::String) {
        return false;
    }
    out = v->str_val;
    return true;
}

bool get_req_u32(const JsonValue& obj, const char* key, uint32_t& out) {
    const JsonValue* v = obj.find(key);
    if (!v || v->type != JsonValue::Type::Int || v->int_val < 0 || v->int_val > 0xFFFFFFFFLL) {
        return false;
    }
    out = static_cast<uint32_t>(v->int_val);
    return true;
}

bool get_req_i32(const JsonValue& obj, const char* key, int32_t& out) {
    const JsonValue* v = obj.find(key);
    if (!v || v->type != JsonValue::Type::Int || v->int_val < -0x80000000LL || v->int_val > 0x7FFFFFFFLL) {
        return false;
    }
    out = static_cast<int32_t>(v->int_val);
    return true;
}

bool get_req_u64(const JsonValue& obj, const char* key, uint64_t& out) {
    const JsonValue* v = obj.find(key);
    if (!v || v->type != JsonValue::Type::Int || v->int_val < 0) {
        return false;
    }
    out = static_cast<uint64_t>(v->int_val);
    return true;
}

} // namespace

std::string sha256_hex(const std::string& input) {
    std::array<uint32_t, 8> h = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::vector<uint8_t> msg(input.begin(), input.end());
    const uint64_t bit_len = static_cast<uint64_t>(msg.size()) * 8ULL;

    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) {
        msg.push_back(0x00u);
    }
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }

    for (size_t offset = 0; offset < msg.size(); offset += 64u) {
        std::array<uint32_t, 64> w{};
        for (size_t i = 0; i < 16; ++i) {
            size_t j = offset + i * 4u;
            w[i] = (static_cast<uint32_t>(msg[j]) << 24) |
                   (static_cast<uint32_t>(msg[j + 1]) << 16) |
                   (static_cast<uint32_t>(msg[j + 2]) << 8) |
                   (static_cast<uint32_t>(msg[j + 3]));
        }
        for (size_t i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7u) ^ rotr32(w[i - 15], 18u) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17u) ^ rotr32(w[i - 2], 19u) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (size_t i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + kSha256K[i] + w[i];
            uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    static constexpr const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint32_t word : h) {
        for (int shift = 28; shift >= 0; shift -= 4) {
            out.push_back(kHex[(word >> shift) & 0x0Fu]);
        }
    }
    return out;
}

OfflineStore::OfflineStore(std::filesystem::path data_dir)
    : data_dir_(std::move(data_dir)) {}

void OfflineStore::set_data_dir(std::filesystem::path data_dir) {
    data_dir_ = std::move(data_dir);
}

std::string OfflineStore::sanitize_username(const std::string& username) {
    std::string out;
    out.reserve(username.size());
    for (unsigned char ch : username) {
        unsigned char lc = static_cast<unsigned char>(std::tolower(ch));
        if ((lc >= 'a' && lc <= 'z') ||
            (lc >= '0' && lc <= '9') ||
            lc == '_' || lc == '-') {
            out.push_back(static_cast<char>(lc));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        return "_user";
    }
    return out;
}

std::filesystem::path OfflineStore::user_dir(const std::string& username) const {
    if (data_dir_.empty() || username.empty()) {
        return {};
    }
    return data_dir_ / sanitize_username(username);
}

std::filesystem::path OfflineStore::profile_path(const std::string& username) const {
    auto d = user_dir(username);
    return d.empty() ? std::filesystem::path{} : (d / "profile.json");
}

std::filesystem::path OfflineStore::achievement_sets_path(const std::string& username) const {
    auto d = user_dir(username);
    return d.empty() ? std::filesystem::path{} : (d / "achievementsets.json");
}

std::filesystem::path OfflineStore::unlocks_path(const std::string& username) const {
    auto d = user_dir(username);
    return d.empty() ? std::filesystem::path{} : (d / "unlocks.json");
}

std::filesystem::path OfflineStore::ledger_path(const std::string& username) const {
    auto d = user_dir(username);
    return d.empty() ? std::filesystem::path{} : (d / "pending_ledger.json");
}

std::filesystem::path OfflineStore::quarantine_path(const std::string& username) const {
    auto d = user_dir(username);
    return d.empty() ? std::filesystem::path{} : (d / "quarantined_ledger.json");
}

bool OfflineStore::has_cached_bundle(const std::string& username) const {
    if (data_dir_.empty() || username.empty()) {
        return false;
    }
    std::error_code ec;
    auto p_path = profile_path(username);
    auto s_path = achievement_sets_path(username);
    if (!std::filesystem::exists(p_path, ec) || !std::filesystem::exists(s_path, ec)) {
        return false;
    }
    return std::filesystem::file_size(p_path, ec) > 0 && !ec &&
           std::filesystem::file_size(s_path, ec) > 0 && !ec;
}

bool OfflineStore::save_profile(const CachedProfile& profile) const {
    if (profile.username.empty()) {
        return false;
    }
    std::ostringstream out;
    out << "{\n"
        << "  \"username\": \"" << json_escape(profile.username) << "\",\n"
        << "  \"display_name\": \"" << json_escape(profile.display_name) << "\",\n"
        << "  \"score\": " << profile.score << ",\n"
        << "  \"score_softcore\": " << profile.score_softcore << ",\n"
        << "  \"cached_at\": " << profile.cached_at << "\n"
        << "}\n";
    return atomic_write_file(profile_path(profile.username), out.str());
}

bool OfflineStore::load_profile(const std::string& username, CachedProfile& out_profile) const {
    std::string raw;
    if (!read_file_bytes(profile_path(username), raw)) {
        return false;
    }
    JsonValue root;
    JsonParser parser(raw);
    if (!parser.parse(root) || root.type != JsonValue::Type::Object) {
        return false;
    }
    CachedProfile p;
    if (!get_req_str(root, "username", p.username)) {
        return false;
    }
    if (!get_req_str(root, "display_name", p.display_name)) {
        p.display_name = p.username;
    }
    get_req_u32(root, "score", p.score);
    get_req_u32(root, "score_softcore", p.score_softcore);
    get_req_u64(root, "cached_at", p.cached_at);
    out_profile = std::move(p);
    return true;
}

bool OfflineStore::save_achievement_sets(const std::string& username, const std::string& raw_json) const {
    if (username.empty() || raw_json.empty()) {
        return false;
    }
    return atomic_write_file(achievement_sets_path(username), raw_json);
}

bool OfflineStore::load_achievement_sets(const std::string& username, std::string& out_json) const {
    if (!read_file_bytes(achievement_sets_path(username), out_json)) {
        return false;
    }
    return !out_json.empty();
}

bool OfflineStore::save_confirmed_unlocks(const std::string& username,
                                          const std::vector<UnlockRecord>& unlocks) const {
    if (username.empty()) {
        return false;
    }
    std::ostringstream out;
    out << "{\n  \"unlocks\": [\n";
    for (size_t i = 0; i < unlocks.size(); ++i) {
        out << "    {\"id\": " << unlocks[i].id << ", \"when\": " << unlocks[i].when << "}";
        if (i + 1 < unlocks.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ]\n}\n";
    return atomic_write_file(unlocks_path(username), out.str());
}

bool OfflineStore::load_confirmed_unlocks(const std::string& username,
                                          std::vector<UnlockRecord>& out_unlocks) const {
    out_unlocks.clear();
    auto path = unlocks_path(username);
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return true;
    }
    std::string raw;
    if (!read_file_bytes(path, raw)) {
        return false;
    }
    JsonValue root;
    JsonParser parser(raw);
    if (!parser.parse(root) || root.type != JsonValue::Type::Object) {
        return false;
    }
    const JsonValue* arr = root.find("unlocks");
    if (!arr || arr->type != JsonValue::Type::Array) {
        return false;
    }
    for (const auto& item : arr->arr_val) {
        UnlockRecord rec;
        if (!get_req_u32(item, "id", rec.id) || !get_req_u64(item, "when", rec.when)) {
            return false;
        }
        out_unlocks.push_back(rec);
    }
    return true;
}

bool OfflineStore::add_confirmed_unlock(const std::string& username, uint32_t achievement_id, uint64_t when) const {
    if (username.empty() || achievement_id == 0) {
        return false;
    }
    std::vector<UnlockRecord> unlocks;
    if (!load_confirmed_unlocks(username, unlocks)) {
        unlocks.clear();
    }
    for (const auto& u : unlocks) {
        if (u.id == achievement_id) {
            return true;
        }
    }
    unlocks.push_back(UnlockRecord{achievement_id, when});
    return save_confirmed_unlocks(username, unlocks);
}

std::string OfflineStore::compute_entry_hash(const std::string& username,
                                               uint32_t index,
                                               uint32_t achievement_id,
                                               const std::string& game_hash,
                                               uint64_t unlocked_at,
                                               const std::string& prev_hash) {
    std::string canonical = "BanjoRecompRA:v1|" + username + "|" +
                            std::to_string(index) + "|" +
                            std::to_string(achievement_id) + "|" +
                            game_hash + "|0|" +
                            std::to_string(unlocked_at) + "|" +
                            prev_hash;
    return sha256_hex(canonical);
}

LedgerLoadResult OfflineStore::load_and_verify_ledger(const std::string& username) const {
    LedgerLoadResult res;
    auto path = ledger_path(username);
    if (path.empty()) {
        res.error_message = "Invalid offline ledger path.";
        return res;
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        res.ok = true;
        res.corrupted = false;
        res.corrupted_index = -1;
        return res;
    }

    std::string raw;
    if (!read_file_bytes(path, raw)) {
        res.corrupted = true;
        res.corrupted_index = 0;
        res.error_message = "Unable to read offline pending ledger.";
        return res;
    }

    JsonValue root;
    JsonParser parser(raw);
    if (!parser.parse(root) || root.type != JsonValue::Type::Object) {
        res.corrupted = true;
        res.corrupted_index = 0;
        res.error_message = "Offline pending ledger JSON is malformed.";
        return res;
    }

    int32_t version = 0;
    std::string file_user;
    if (!get_req_i32(root, "version", version) || version != 1 ||
        !get_req_str(root, "username", file_user) || file_user != username) {
        res.corrupted = true;
        res.corrupted_index = 0;
        res.error_message = "Offline pending ledger header or username mismatch.";
        return res;
    }

    const JsonValue* arr = root.find("entries");
    if (!arr || arr->type != JsonValue::Type::Array) {
        res.corrupted = true;
        res.corrupted_index = 0;
        res.error_message = "Offline pending ledger missing entries array.";
        return res;
    }

    std::string expected_prev = "GENESIS";
    res.entries.reserve(arr->arr_val.size());

    for (size_t i = 0; i < arr->arr_val.size(); ++i) {
        const JsonValue& item = arr->arr_val[i];
        PendingAwardEntry entry;
        if (item.type != JsonValue::Type::Object ||
            !get_req_u32(item, "index", entry.index) ||
            !get_req_u32(item, "achievement_id", entry.achievement_id) ||
            !get_req_str(item, "game_hash", entry.game_hash) ||
            !get_req_i32(item, "hardcore", entry.hardcore) ||
            !get_req_u64(item, "unlocked_at", entry.unlocked_at) ||
            !get_req_u32(item, "fail_count", entry.fail_count) ||
            !get_req_str(item, "prev_hash", entry.prev_hash) ||
            !get_req_str(item, "hash", entry.hash)) {
            res.corrupted = true;
            res.corrupted_index = static_cast<int32_t>(i);
            res.error_message = "Chain broken at index " + std::to_string(i) + " (malformed entry).";
            res.entries.clear();
            return res;
        }

        if (entry.index != static_cast<uint32_t>(i) ||
            entry.achievement_id == 0 ||
            entry.hardcore != 0 ||
            entry.prev_hash != expected_prev) {
            res.corrupted = true;
            res.corrupted_index = static_cast<int32_t>(i);
            res.error_message = "Chain broken at index " + std::to_string(i) + ".";
            res.entries.clear();
            return res;
        }

        std::string expected_hash = compute_entry_hash(
            username,
            entry.index,
            entry.achievement_id,
            entry.game_hash,
            entry.unlocked_at,
            entry.prev_hash);
        if (entry.hash != expected_hash) {
            res.corrupted = true;
            res.corrupted_index = static_cast<int32_t>(i);
            res.error_message = "Chain broken at index " + std::to_string(i) + " (hash mismatch).";
            res.entries.clear();
            return res;
        }

        expected_prev = entry.hash;
        res.entries.push_back(std::move(entry));
    }

    res.ok = true;
    res.corrupted = false;
    res.corrupted_index = -1;
    return res;
}

bool OfflineStore::write_ledger_entries(const std::string& username,
                                        const std::vector<PendingAwardEntry>& entries) const {
    auto path = ledger_path(username);
    if (path.empty()) {
        return false;
    }
    if (entries.empty()) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return true;
    }

    std::ostringstream out;
    out << "{\n"
        << "  \"version\": 1,\n"
        << "  \"username\": \"" << json_escape(username) << "\",\n"
        << "  \"entries\": [\n";
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        out << "    {\n"
            << "      \"index\": " << e.index << ",\n"
            << "      \"achievement_id\": " << e.achievement_id << ",\n"
            << "      \"game_hash\": \"" << json_escape(e.game_hash) << "\",\n"
            << "      \"hardcore\": 0,\n"
            << "      \"unlocked_at\": " << e.unlocked_at << ",\n"
            << "      \"fail_count\": " << e.fail_count << ",\n"
            << "      \"prev_hash\": \"" << json_escape(e.prev_hash) << "\",\n"
            << "      \"hash\": \"" << json_escape(e.hash) << "\"\n"
            << "    }";
        if (i + 1 < entries.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ]\n}\n";
    return atomic_write_file(path, out.str());
}

bool OfflineStore::append_pending_unlock(const std::string& username,
                                         uint32_t achievement_id,
                                         const std::string& game_hash,
                                         int32_t hardcore,
                                         uint64_t unlocked_at,
                                         std::string& err_out) const {
    err_out.clear();
    if (hardcore != 0) {
        err_out = "Hardcore unlocks cannot be queued offline (Casual Mode only).";
        return false;
    }
    if (username.empty() || achievement_id == 0) {
        err_out = "Invalid username or achievement ID.";
        return false;
    }

    LedgerLoadResult cur = load_and_verify_ledger(username);
    if (!cur.ok || cur.corrupted) {
        err_out = cur.error_message.empty() ? "Offline ledger is corrupted." : cur.error_message;
        return false;
    }

    // Deduplicate against confirmed server unlocks
    std::vector<UnlockRecord> confirmed;
    if (load_confirmed_unlocks(username, confirmed)) {
        for (const auto& u : confirmed) {
            if (u.id == achievement_id) {
                return true;
            }
        }
    }

    // Deduplicate against existing pending entries
    for (const auto& e : cur.entries) {
        if (e.achievement_id == achievement_id) {
            return true;
        }
    }

    PendingAwardEntry next;
    next.index = static_cast<uint32_t>(cur.entries.size());
    next.achievement_id = achievement_id;
    next.game_hash = game_hash;
    next.hardcore = 0;
    next.unlocked_at = unlocked_at;
    next.fail_count = 0;
    next.prev_hash = cur.entries.empty() ? "GENESIS" : cur.entries.back().hash;
    next.hash = compute_entry_hash(
        username, next.index, next.achievement_id, next.game_hash, next.unlocked_at, next.prev_hash);

    cur.entries.push_back(std::move(next));
    if (!write_ledger_entries(username, cur.entries)) {
        err_out = "Failed to persist pending offline ledger.";
        return false;
    }
    return true;
}

bool OfflineStore::remove_pending_ids(const std::string& username, const std::vector<uint32_t>& ids) const {
    if (ids.empty()) {
        return true;
    }
    LedgerLoadResult cur = load_and_verify_ledger(username);
    if (!cur.ok || cur.corrupted) {
        return false;
    }

    std::unordered_set<uint32_t> drop_set(ids.begin(), ids.end());
    std::vector<PendingAwardEntry> kept;
    kept.reserve(cur.entries.size());
    for (const auto& e : cur.entries) {
        if (drop_set.find(e.achievement_id) == drop_set.end()) {
            kept.push_back(e);
        }
    }
    if (kept.size() == cur.entries.size()) {
        return true;
    }

    std::string prev = "GENESIS";
    for (size_t i = 0; i < kept.size(); ++i) {
        kept[i].index = static_cast<uint32_t>(i);
        kept[i].hardcore = 0;
        kept[i].prev_hash = prev;
        kept[i].hash = compute_entry_hash(
            username, kept[i].index, kept[i].achievement_id, kept[i].game_hash, kept[i].unlocked_at, prev);
        prev = kept[i].hash;
    }
    return write_ledger_entries(username, kept);
}

bool OfflineStore::append_quarantined_entry(const std::string& username,
                                            const QuarantinedAwardEntry& entry) const {
    std::vector<QuarantinedAwardEntry> list = load_quarantined(username);
    list.push_back(entry);

    std::ostringstream out;
    out << "{\n  \"quarantined\": [\n";
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& q = list[i];
        out << "    {\n"
            << "      \"achievement_id\": " << q.achievement_id << ",\n"
            << "      \"game_hash\": \"" << json_escape(q.game_hash) << "\",\n"
            << "      \"unlocked_at\": " << q.unlocked_at << ",\n"
            << "      \"reason\": \"" << json_escape(q.reason) << "\"\n"
            << "    }";
        if (i + 1 < list.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ]\n}\n";
    return atomic_write_file(quarantine_path(username), out.str());
}

std::vector<QuarantinedAwardEntry> OfflineStore::load_quarantined(const std::string& username) const {
    std::vector<QuarantinedAwardEntry> out;
    std::string raw;
    if (!read_file_bytes(quarantine_path(username), raw)) {
        return out;
    }
    JsonValue root;
    JsonParser parser(raw);
    if (!parser.parse(root) || root.type != JsonValue::Type::Object) {
        return out;
    }
    const JsonValue* arr = root.find("quarantined");
    if (!arr || arr->type != JsonValue::Type::Array) {
        return out;
    }
    for (const auto& item : arr->arr_val) {
        QuarantinedAwardEntry q;
        if (get_req_u32(item, "achievement_id", q.achievement_id)) {
            get_req_str(item, "game_hash", q.game_hash);
            get_req_u64(item, "unlocked_at", q.unlocked_at);
            get_req_str(item, "reason", q.reason);
            out.push_back(std::move(q));
        }
    }
    return out;
}

bool OfflineStore::increment_entry_fail_count(const std::string& username,
                                              uint32_t achievement_id,
                                              uint32_t max_failures,
                                              const std::string& reason,
                                              bool& quarantined_out) const {
    quarantined_out = false;
    LedgerLoadResult cur = load_and_verify_ledger(username);
    if (!cur.ok || cur.corrupted) {
        return false;
    }

    for (size_t i = 0; i < cur.entries.size(); ++i) {
        if (cur.entries[i].achievement_id == achievement_id) {
            cur.entries[i].fail_count += 1;
            if (max_failures > 0 && cur.entries[i].fail_count >= max_failures) {
                QuarantinedAwardEntry q;
                q.achievement_id = cur.entries[i].achievement_id;
                q.game_hash = cur.entries[i].game_hash;
                q.unlocked_at = cur.entries[i].unlocked_at;
                q.reason = reason;
                if (!append_quarantined_entry(username, q)) {
                    return false;
                }
                quarantined_out = true;
                return remove_pending_ids(username, {achievement_id});
            }
            return write_ledger_entries(username, cur.entries);
        }
    }
    return false;
}

void OfflineStore::clear_pending_ledger(const std::string& username) const {
    auto path = ledger_path(username);
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

uint32_t OfflineStore::get_pending_count(const std::string& username) const {
    LedgerLoadResult res = load_and_verify_ledger(username);
    if (!res.ok) {
        return 0;
    }
    return static_cast<uint32_t>(res.entries.size());
}

std::string OfflineStore::build_offline_login_json(const std::string& username,
                                                   const std::string& token,
                                                   const CachedProfile& profile) {
    const std::string& user = profile.username.empty() ? username : profile.username;
    std::ostringstream out;
    out << "{\"Success\":true"
        << ",\"User\":\"" << json_escape(user) << "\""
        << ",\"Token\":\"" << json_escape(token) << "\""
        << ",\"Score\":" << profile.score
        << ",\"SoftcoreScore\":" << profile.score_softcore
        << ",\"Messages\":0"
        << "}";
    return out.str();
}

std::string OfflineStore::build_start_session_json(const std::vector<UnlockRecord>& confirmed_unlocks,
                                                   const std::vector<PendingAwardEntry>& pending_entries,
                                                   uint64_t server_now) {
    std::unordered_set<uint32_t> seen;
    std::vector<UnlockRecord> merged;
    merged.reserve(confirmed_unlocks.size() + pending_entries.size());

    for (const auto& u : confirmed_unlocks) {
        if (u.id != 0 && seen.insert(u.id).second) {
            merged.push_back(u);
        }
    }
    for (const auto& p : pending_entries) {
        if (p.achievement_id != 0 && seen.insert(p.achievement_id).second) {
            merged.push_back(UnlockRecord{p.achievement_id, p.unlocked_at});
        }
    }

    std::ostringstream out;
    out << "{\"Success\":true,\"Unlocks\":[";
    for (size_t i = 0; i < merged.size(); ++i) {
        out << "{\"ID\":" << merged[i].id << ",\"When\":" << merged[i].when << "}";
        if (i + 1 < merged.size()) {
            out << ",";
        }
    }
    out << "],\"HardcoreUnlocks\":[],\"ServerNow\":" << server_now << "}";
    return out.str();
}

std::string OfflineStore::build_offline_award_json(uint32_t achievement_id,
                                                   uint32_t score,
                                                   uint32_t softcore_score,
                                                   uint32_t remaining) {
    std::ostringstream out;
    out << "{\"Success\":true"
        << ",\"Score\":" << score
        << ",\"SoftcoreScore\":" << softcore_score
        << ",\"AchievementID\":" << achievement_id
        << ",\"AchievementsRemaining\":" << remaining
        << "}";
    return out.str();
}

} // namespace ra::storage
