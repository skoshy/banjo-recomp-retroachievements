#include "offline_store.hpp"
#include "ra_engine.hpp"
#include "ra_ipc.h"
#include "recomp_abi.hpp"

extern "C" {
#include "../../thirdparty/rcheevos/src/rhash/md5.h"
}

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
#define INVALID_SOCK INVALID_SOCKET
static void close_sock(sock_t s) { closesocket(s); }
static void set_env_var(const char *k, const char *v) { _putenv_s(k, v); }
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
#define INVALID_SOCK (-1)
static void close_sock(sock_t s) { ::close(s); }
static void set_env_var(const char *k, const char *v) { ::setenv(k, v, 1); }
#endif

namespace {

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED (%s:%d): %s\n", __FILE__, __LINE__,   \
                   #cond);                                                     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

std::string compute_ra_award_sig_md5(uint32_t ach_id,
                                     const std::string &username,
                                     int hardcore) {
  md5_state_t ctx{};
  md5_byte_t digest[16]{};
  char buf[128] = {};
  md5_init(&ctx);
  std::snprintf(buf, sizeof(buf), "%u", ach_id);
  md5_append(&ctx, reinterpret_cast<const md5_byte_t *>(buf),
             static_cast<int>(std::strlen(buf)));
  md5_append(&ctx, reinterpret_cast<const md5_byte_t *>(username.data()),
             static_cast<int>(username.size()));
  std::snprintf(buf, sizeof(buf), "%d", hardcore ? 1 : 0);
  md5_append(&ctx, reinterpret_cast<const md5_byte_t *>(buf),
             static_cast<int>(std::strlen(buf)));
  md5_finish(&ctx, digest);

  static constexpr const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(32);
  for (int i = 0; i < 16; ++i) {
    out.push_back(kHex[(digest[i] >> 4) & 0xF]);
    out.push_back(kHex[digest[i] & 0xF]);
  }
  return out;
}

std::string extract_param(const std::string &params, const std::string &key) {
  size_t pos = 0;
  while (pos < params.size()) {
    size_t amp = params.find('&', pos);
    if (amp == std::string::npos)
      amp = params.size();
    size_t eq = params.find('=', pos);
    if (eq != std::string::npos && eq < amp &&
        params.compare(pos, eq - pos, key) == 0) {
      return params.substr(eq + 1, amp - (eq + 1));
    }
    pos = amp + 1;
  }
  return {};
}

std::vector<uint8_t> make_test_png_4x4() {
  auto write_be32 = [](std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
  };
  auto crc32_calc = [](const uint8_t *data, size_t len) -> uint32_t {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
      crc ^= data[i];
      for (int b = 0; b < 8; ++b) {
        crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
      }
    }
    return ~crc;
  };
  auto append_chunk = [&](std::vector<uint8_t> &out, const char type[4],
                          const std::vector<uint8_t> &data) {
    write_be32(out, static_cast<uint32_t>(data.size()));
    size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = crc32_calc(out.data() + type_pos, 4 + data.size());
    write_be32(out, crc);
  };

  std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<uint8_t> ihdr = {0, 0, 0, 4, 0, 0, 0, 4, 8, 6, 0, 0, 0};
  append_chunk(png, "IHDR", ihdr);

  std::vector<uint8_t> raw;
  for (int y = 0; y < 4; ++y) {
    raw.push_back(0);
    for (int x = 0; x < 4; ++x) {
      raw.push_back(244);
      raw.push_back(196);
      raw.push_back(48);
      raw.push_back(255);
    }
  }
  std::vector<uint8_t> zlib = {0x78, 0x01, 0x01};
  uint16_t len = static_cast<uint16_t>(raw.size());
  uint16_t nlen = static_cast<uint16_t>(~len);
  zlib.push_back(static_cast<uint8_t>(len & 0xFF));
  zlib.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
  zlib.push_back(static_cast<uint8_t>(nlen & 0xFF));
  zlib.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
  zlib.insert(zlib.end(), raw.begin(), raw.end());
  uint32_t s1 = 1, s2 = 0;
  for (uint8_t b : raw) {
    s1 = (s1 + b) % 65521u;
    s2 = (s2 + s1) % 65521u;
  }
  write_be32(zlib, (s2 << 16) | s1);
  append_chunk(png, "IDAT", zlib);
  append_chunk(png, "IEND", {});
  return png;
}

struct RecordedAwardCall {
  uint32_t achievement_id = 0;
  std::string username;
  std::string hardcore;
  std::string sig_v;
  std::chrono::steady_clock::time_point timestamp;
};

class OfflineMockRaServer {
public:
  OfflineMockRaServer() : png_bytes_(make_test_png_4x4()) {}
  ~OfflineMockRaServer() { stop(); }

  bool start() {
#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
      return false;
#endif
    listen_sock_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_sock_ == INVALID_SOCK)
      return false;
    int opt = 1;
    setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char *>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listen_sock_, reinterpret_cast<sockaddr *>(&addr),
               sizeof(addr)) != 0 ||
        ::listen(listen_sock_, 32) != 0) {
      close_sock(listen_sock_);
      listen_sock_ = INVALID_SOCK;
      return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(listen_sock_, reinterpret_cast<sockaddr *>(&addr),
                      &len) != 0) {
      close_sock(listen_sock_);
      listen_sock_ = INVALID_SOCK;
      return false;
    }
    port_ = ntohs(addr.sin_port);
    running_ = true;
    thread_ = std::thread(&OfflineMockRaServer::serve_loop, this);
    return true;
  }

  void stop() {
    running_ = false;
    if (listen_sock_ != INVALID_SOCK) {
#if defined(_WIN32)
      close_sock(listen_sock_);
      listen_sock_ = INVALID_SOCK;
#else
      ::shutdown(listen_sock_, SHUT_RDWR);
#endif
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    if (listen_sock_ != INVALID_SOCK) {
      close_sock(listen_sock_);
      listen_sock_ = INVALID_SOCK;
    }
  }

  std::string base_url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }

  void set_simulate_offline(bool offline) { simulate_offline_ = offline; }
  void set_reject_login(bool reject) { reject_login_ = reject; }
  void set_fail_next_connections(int count) { fail_next_connections_ = count; }

  void set_pre_unlocked(const std::set<uint32_t> &ids) {
    std::lock_guard<std::mutex> lk(mu_);
    pre_unlocked_ = ids;
  }
  void set_already_has_ids(const std::set<uint32_t> &ids) {
    std::lock_guard<std::mutex> lk(mu_);
    already_has_ids_ = ids;
  }
  void set_perm_reject_ids(const std::set<uint32_t> &ids) {
    std::lock_guard<std::mutex> lk(mu_);
    perm_reject_ids_ = ids;
  }

  int total_requests() const { return total_requests_.load(); }
  int login_requests() const { return login_requests_.load(); }
  int badge_requests() const { return badge_requests_.load(); }
  int invalid_ua_count() const { return invalid_ua_count_.load(); }
  int hardcore_flag_count() const { return hardcore_flag_count_.load(); }

  std::vector<RecordedAwardCall> award_calls() const {
    std::lock_guard<std::mutex> lk(mu_);
    return award_calls_;
  }

  void reset_counters() {
    std::lock_guard<std::mutex> lk(mu_);
    total_requests_ = 0;
    login_requests_ = 0;
    badge_requests_ = 0;
    invalid_ua_count_ = 0;
    hardcore_flag_count_ = 0;
    award_calls_.clear();
  }

private:
  void serve_loop() {
    while (running_) {
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(listen_sock_, &rfds);
      timeval tv{0, 50000};
#if defined(_WIN32)
      int sel = ::select(0, &rfds, nullptr, nullptr, &tv);
#else
      int sel = ::select(listen_sock_ + 1, &rfds, nullptr, nullptr, &tv);
#endif
      if (!running_)
        break;
      if (sel <= 0)
        continue;
      sockaddr_in cli{};
      socklen_t clilen = sizeof(cli);
      sock_t client =
          ::accept(listen_sock_, reinterpret_cast<sockaddr *>(&cli), &clilen);
      if (client == INVALID_SOCK)
        break;
      if (simulate_offline_.load()) {
        // Immediately drop connection to simulate offline transport error
        // (<1ms).
        close_sock(client);
        continue;
      }
      {
        int prev = fail_next_connections_.load();
        while (prev > 0 &&
               !fail_next_connections_.compare_exchange_weak(prev, prev - 1)) {
        }
        if (prev > 0) {
          close_sock(client);
          continue;
        }
      }
      handle_connection(client);
      close_sock(client);
    }
  }

  void handle_connection(sock_t client) {
    std::string req;
    char buf[4096];
    size_t header_end = std::string::npos;
    size_t content_len = 0;

    while (true) {
      int n = ::recv(client, buf, sizeof(buf), 0);
      if (n <= 0)
        break;
      req.append(buf, static_cast<size_t>(n));
      if (header_end == std::string::npos) {
        header_end = req.find("\r\n\r\n");
        if (header_end != std::string::npos) {
          std::string headers = req.substr(0, header_end);
          size_t cl_pos = headers.find("Content-Length:");
          if (cl_pos == std::string::npos)
            cl_pos = headers.find("content-length:");
          if (cl_pos != std::string::npos) {
            content_len = static_cast<size_t>(
                std::strtoul(headers.c_str() + cl_pos + 15, nullptr, 10));
          }
        }
      }
      if (header_end != std::string::npos &&
          req.size() >= header_end + 4 + content_len)
        break;
    }
    if (header_end == std::string::npos)
      return;

    std::string head = req.substr(0, header_end);
    std::string body = req.substr(header_end + 4, content_len);
    total_requests_++;

    std::string ua;
    size_t ua_pos = head.find("User-Agent:");
    if (ua_pos == std::string::npos)
      ua_pos = head.find("user-agent:");
    if (ua_pos != std::string::npos) {
      size_t line_end = head.find("\r\n", ua_pos);
      ua = head.substr(ua_pos + 11, line_end == std::string::npos
                                        ? std::string::npos
                                        : (line_end - (ua_pos + 11)));
      while (!ua.empty() && ua.front() == ' ')
        ua.erase(ua.begin());
    }
    if (ua.rfind("BanjoRecompRA/" RA_MOD_VERSION_STR " (", 0) != 0 ||
        ua.find("rcheevos/") == std::string::npos) {
      invalid_ua_count_++;
    }

    size_t sp1 = head.find(' ');
    size_t sp2 = (sp1 != std::string::npos) ? head.find(' ', sp1 + 1)
                                            : std::string::npos;
    std::string path = (sp1 != std::string::npos && sp2 != std::string::npos)
                           ? head.substr(sp1 + 1, sp2 - sp1 - 1)
                           : "";
    std::string params = body;
    size_t q = path.find('?');
    if (q != std::string::npos) {
      if (!params.empty())
        params += "&";
      params += path.substr(q + 1);
    }

    if (ra::RaEngine::contains_hardcore_param(path.c_str(), body.c_str())) {
      hardcore_flag_count_++;
    }

    if (path.rfind("/Images/", 0) == 0 || path.rfind("/Badge/", 0) == 0) {
      badge_requests_++;
      std::string resp_hdr =
          "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: "
          "close\r\nContent-Length: " +
          std::to_string(png_bytes_.size()) + "\r\n\r\n";
      ::send(client, resp_hdr.data(), static_cast<int>(resp_hdr.size()), 0);
      ::send(client, reinterpret_cast<const char *>(png_bytes_.data()),
             static_cast<int>(png_bytes_.size()), 0);
      return;
    }

    int http_status = 200;
    std::string resp_json =
        "{\"Success\":false,\"Error\":\"Unhandled mock endpoint\"}";

    std::string r_api = extract_param(params, "r");
    std::string u_user = extract_param(params, "u");
    if (u_user.empty())
      u_user = "BanjoTester";

    if (r_api == "login2") {
      login_requests_++;
      if (reject_login_.load()) {
        http_status = 401;
        resp_json = "{\"Success\":false,\"Error\":\"Invalid User/Token "
                    "combination.\",\"Code\":\"invalid_credentials\"}";
      } else {
        resp_json = "{\"Success\":true,\"User\":\"" + u_user +
                    "\",\"Token\":\"TokMock_" + u_user +
                    "\","
                    "\"Score\":500,\"SoftcoreScore\":320,\"Messages\":0,"
                    "\"Permissions\":1,\"AccountType\":\"Registered\"}";
      }
    } else if (r_api == "achievementsets") {
      resp_json =
          "{\"Success\":true,\"GameId\":10210,\"Title\":\"Banjo-Kazooie\","
          "\"ConsoleId\":2,"
          "\"ImageIconUrl\":\"https://media.retroachievements.org/Images/"
          "010210.png\","
          "\"RichPresenceGameId\":10210,"
          "\"RichPresencePatch\":\"Display:\\r\\nSpiral Mountain "
          "(@Number(0xH000100) Jiggies)\","
          "\"Sets\":[{"
          "\"AchievementSetId\":10210,\"GameId\":10210,\"Title\":null,\"Type\":"
          "\"core\","
          "\"ImageIconUrl\":\"https://media.retroachievements.org/Images/"
          "010210.png\","
          "\"Achievements\":["
          "{\"ID\":9001,\"Title\":\"First Jiggy\",\"Description\":\"Collect "
          "your first Jiggy\","
          "\"Flags\":3,\"Points\":10,\"Type\":\"progression\",\"Rarity\":82.5,"
          "\"MemAddr\":\"0xH000100=1\",\"Author\":\"Dev\",\"BadgeName\":"
          "\"90001\","
          "\"Created\":1500000000,\"Modified\":1600000000},"
          "{\"ID\":9002,\"Title\":\"Note Collector\",\"Description\":\"Collect "
          "100 notes\","
          "\"Flags\":3,\"Points\":25,\"Type\":\"missable\",\"Rarity\":14.25,"
          "\"MemAddr\":\"1=1_M:0xH000104=100\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90002\","
          "\"Created\":1500000000,\"Modified\":1600000000},"
          "{\"ID\":9003,\"Title\":\"Challenge Master\",\"Description\":\"Win "
          "without damage\","
          "\"Flags\":3,\"Points\":15,\"Type\":\"\",\"Rarity\":22.0,"
          "\"MemAddr\":\"0xH000108=1_T:0xH00010C=1\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90003\","
          "\"Created\":1500000000,\"Modified\":1600000000},"
          "{\"ID\":9004,\"Title\":\"Word Check\",\"Description\":\"32-bit "
          "RDRAM check\","
          "\"Flags\":3,\"Points\":5,\"Type\":\"\",\"Rarity\":50.0,"
          "\"MemAddr\":\"0xX000110=305419896\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90004\","
          "\"Created\":1500000000,\"Modified\":1600000000}"
          "],"
          "\"Leaderboards\":[]"
          "}]}";
    } else if (r_api == "startsession") {
      std::set<uint32_t> unlocked;
      {
        std::lock_guard<std::mutex> lk(mu_);
        unlocked = pre_unlocked_;
      }
      std::string arr = "[";
      bool first = true;
      for (uint32_t id : unlocked) {
        if (!first)
          arr += ",";
        first = false;
        arr += "{\"ID\":" + std::to_string(id) + ",\"When\":1733000000}";
      }
      arr += "]";
      resp_json = "{\"Success\":true,\"Unlocks\":" + arr +
                  ",\"HardcoreUnlocks\":[],\"ServerNow\":1733000100}";
    } else if (r_api == "ping") {
      resp_json = "{\"Success\":true}";
    } else if (r_api == "awardachievement") {
      uint32_t ach_id = static_cast<uint32_t>(
          std::strtoul(extract_param(params, "a").c_str(), nullptr, 10));
      std::string h_val = extract_param(params, "h");
      std::string v_val = extract_param(params, "v");

      bool is_perm_reject = false;
      bool is_already_has = false;
      {
        std::lock_guard<std::mutex> lk(mu_);
        award_calls_.push_back(RecordedAwardCall{
            ach_id, u_user, h_val, v_val, std::chrono::steady_clock::now()});
        is_perm_reject = (perm_reject_ids_.count(ach_id) > 0);
        is_already_has = (already_has_ids_.count(ach_id) > 0);
      }
      if (is_perm_reject) {
        resp_json = "{\"Success\":false,\"Error\":\"Unknown achievement\"}";
      } else if (is_already_has) {
        resp_json = "{\"Success\":false,\"Error\":\"User already has this "
                    "achievement awarded.\"}";
      } else {
        resp_json = "{\"Success\":true,\"Score\":500,\"SoftcoreScore\":335,"
                    "\"AchievementID\":" +
                    std::to_string(ach_id) + ",\"AchievementsRemaining\":2}";
      }
    }

    std::string status_line =
        (http_status == 401) ? "HTTP/1.1 401 Unauthorized" : "HTTP/1.1 200 OK";
    std::string http_resp = status_line +
                            "\r\nContent-Type: application/json\r\nConnection: "
                            "close\r\nContent-Length: " +
                            std::to_string(resp_json.size()) + "\r\n\r\n" +
                            resp_json;
    ::send(client, http_resp.data(), static_cast<int>(http_resp.size()), 0);
  }

  sock_t listen_sock_ = INVALID_SOCK;
  uint16_t port_ = 0;
  std::atomic<bool> running_{false};
  std::atomic<bool> simulate_offline_{false};
  std::atomic<bool> reject_login_{false};
  std::atomic<int> fail_next_connections_{0};
  std::thread thread_;
  std::vector<uint8_t> png_bytes_;

  mutable std::mutex mu_;
  std::set<uint32_t> pre_unlocked_;
  std::set<uint32_t> already_has_ids_;
  std::set<uint32_t> perm_reject_ids_;
  std::vector<RecordedAwardCall> award_calls_;

  std::atomic<int> total_requests_{0};
  std::atomic<int> login_requests_{0};
  std::atomic<int> badge_requests_{0};
  std::atomic<int> invalid_ua_count_{0};
  std::atomic<int> hardcore_flag_count_{0};
};

std::filesystem::path make_temp_dir(const char *name) {
  auto p = std::filesystem::temp_directory_path() / name;
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p, ec);
  return p;
}

template <typename Pred>
bool pump_engine_until(ra::RaEngine &engine, uint8_t *rdram, Pred pred,
                       int timeout_ms = 6000) {
  auto start = std::chrono::steady_clock::now();
  while (std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
             .count() < timeout_ms) {
    engine.tick(rdram, false);
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

std::vector<RaUiEvent> drain_events(ra::RaEngine &engine) {
  std::vector<RaUiEvent> out;
  RaUiEvent evt{};
  while (engine.poll_event(evt)) {
    out.push_back(evt);
    evt = {};
  }
  return out;
}

void run_baseline_frames(ra::RaEngine &engine, std::vector<uint8_t> &rdram,
                         int count = 2) {
  for (int i = 0; i < count; ++i) {
    engine.tick(rdram.data(), false);
  }
}

void trigger_ach_9001(std::vector<uint8_t> &rdram) { rdram[0x000100u] = 1; }
void trigger_ach_9004(std::vector<uint8_t> &rdram) {
  ra::abi::write_mips_u32(rdram.data(), 0x80000110u, 0x12345678u);
}

// ---------------------------------------------------------------------------
// UNIT TESTS: OfflineStore & SHA-256 Hash Chain
// ---------------------------------------------------------------------------

void test_unit_sha256_vectors() {
  std::printf("[TEST 1] SHA-256 NIST known-answer test vectors...\n");
  TEST_CHECK(
      ra::storage::sha256_hex("") ==
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  TEST_CHECK(
      ra::storage::sha256_hex("abc") ==
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  TEST_CHECK(
      ra::storage::sha256_hex(
          "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  std::printf("[PASS 1] SHA-256 vectors verified.\n");
}

void test_unit_store_roundtrip_and_isolation() {
  std::printf("[TEST 2,7] OfflineStore roundtrip, per-user isolation, and path "
              "sanitization...\n");
  auto dir = make_temp_dir("bk_ra_unit_store");
  ra::storage::OfflineStore store(dir);

  TEST_CHECK(!store.has_cached_bundle("Alice"));

  ra::storage::CachedProfile p{"Alice", "AliceDisplay", 1200, 450,
                               1733000000ULL};
  TEST_CHECK(store.save_profile(p));
  TEST_CHECK(
      !store.has_cached_bundle("Alice")); // Still missing achievementsets
  TEST_CHECK(store.save_achievement_sets(
      "Alice", "{\"Success\":true,\"Title\":\"BK\"}"));
  TEST_CHECK(store.has_cached_bundle("Alice"));
  TEST_CHECK(!store.has_cached_bundle("Bob"));

  ra::storage::CachedProfile p_out{};
  TEST_CHECK(store.load_profile("Alice", p_out));
  TEST_CHECK(p_out.username == "Alice" && p_out.score_softcore == 450);

  std::string sets_out;
  TEST_CHECK(store.load_achievement_sets("Alice", sets_out));
  TEST_CHECK(sets_out.find("\"Title\":\"BK\"") != std::string::npos);

  std::vector<ra::storage::UnlockRecord> unlocks = {{101, 1700000001ULL},
                                                    {102, 1700000002ULL}};
  TEST_CHECK(store.save_confirmed_unlocks("Alice", unlocks));
  std::vector<ra::storage::UnlockRecord> loaded_unlocks;
  TEST_CHECK(store.load_confirmed_unlocks("Alice", loaded_unlocks));
  TEST_CHECK(loaded_unlocks.size() == 2 && loaded_unlocks[1].id == 102);

  // Path traversal sanitization: "../evil/user" must stay inside `dir`
  auto evil_dir = store.user_dir("../evil/user");
  TEST_CHECK(evil_dir.parent_path() == dir);
  TEST_CHECK(evil_dir.filename().string().find("..") == std::string::npos);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 2,7] OfflineStore roundtrip & isolation verified.\n");
}

void test_unit_ledger_chain_and_tamper_detection() {
  std::printf("[TEST 3,4,5,6] Ledger hash chain, tamper detection, "
              "re-chaining, and quarantine...\n");
  auto dir = make_temp_dir("bk_ra_unit_ledger");
  ra::storage::OfflineStore store(dir);
  std::string err;

  // Hardcore unlock must be rejected
  TEST_CHECK(!store.append_pending_unlock("Alice", 9001, RA_BK_US_REV0_HASH, 1,
                                          1000, err));
  TEST_CHECK(!err.empty());

  // Confirmed unlock deduplication
  TEST_CHECK(store.add_confirmed_unlock("Alice", 8888, 900));
  TEST_CHECK(store.append_pending_unlock("Alice", 8888, RA_BK_US_REV0_HASH, 0,
                                         1000, err));
  TEST_CHECK(store.get_pending_count("Alice") == 0);

  // Append 3 chained entries + duplicate suppression
  TEST_CHECK(store.append_pending_unlock("Alice", 9001, RA_BK_US_REV0_HASH, 0,
                                         1001, err));
  TEST_CHECK(store.append_pending_unlock("Alice", 9001, RA_BK_US_REV0_HASH, 0,
                                         1001, err)); // dup
  TEST_CHECK(store.append_pending_unlock("Alice", 9002, RA_BK_US_REV0_HASH, 0,
                                         1002, err));
  TEST_CHECK(store.append_pending_unlock("Alice", 9003, RA_BK_US_REV0_HASH, 0,
                                         1003, err));
  TEST_CHECK(store.get_pending_count("Alice") == 3);

  auto loaded = store.load_and_verify_ledger("Alice");
  TEST_CHECK(loaded.ok && !loaded.corrupted && loaded.entries.size() == 3);
  TEST_CHECK(loaded.entries[0].prev_hash == "GENESIS");
  TEST_CHECK(loaded.entries[1].prev_hash == loaded.entries[0].hash);
  TEST_CHECK(loaded.entries[2].prev_hash == loaded.entries[1].hash);

  auto ledger_file = store.user_dir("Alice") / "pending_ledger.json";
  std::string original_raw;
  {
    std::ifstream f(ledger_file, std::ios::binary);
    original_raw.assign(std::istreambuf_iterator<char>(f),
                        std::istreambuf_iterator<char>());
  }
  auto restore_file = [&]() {
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f.write(original_raw.data(),
            static_cast<std::streamsize>(original_raw.size()));
  };

  // Tamper 1: mutate achievement_id at index 1
  {
    std::string s = original_raw;
    size_t p = s.find("9002");
    TEST_CHECK(p != std::string::npos);
    s.replace(p, 4, "9999");
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << s;
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 1);
  }
  restore_file();

  // Tamper 2: mutate unlocked_at at index 2
  {
    std::string s = original_raw;
    size_t p = s.find("1003");
    TEST_CHECK(p != std::string::npos);
    s.replace(p, 4, "1999");
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << s;
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 2);
  }
  restore_file();

  // Tamper 3: mutate hardcore 0 -> 1 at index 0
  {
    std::string s = original_raw;
    size_t p = s.find("\"hardcore\": 0");
    TEST_CHECK(p != std::string::npos);
    s.replace(p, 13, "\"hardcore\": 1");
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << s;
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 0);
  }
  restore_file();

  // Tamper 4: delete middle entry (index 1 -> index 2 becomes index 1 with
  // stale index/prev_hash)
  {
    size_t first_obj = original_raw.find("\"index\": 1");
    size_t second_obj = original_raw.find("\"index\": 2");
    size_t open_1 = original_raw.rfind('{', first_obj);
    size_t open_2 = original_raw.rfind('{', second_obj);
    std::string s =
        original_raw.substr(0, open_1) + original_raw.substr(open_2);
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << s;
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 1);
  }
  restore_file();

  // Tamper 5: forged appended entry with fake hash
  {
    size_t end_arr = original_raw.rfind(']');
    std::string forged = ",\n    "
                         "{\"index\":3,\"achievement_id\":7777,\"game_hash\":"
                         "\"abc\",\"hardcore\":0,"
                         "\"unlocked_at\":1004,\"fail_count\":0,\"prev_hash\":"
                         "\"deadbeef\",\"hash\":\"bad\"}";
    std::string s =
        original_raw.substr(0, end_arr) + forged + original_raw.substr(end_arr);
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << s;
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 3);
  }
  restore_file();

  // Tamper 6: truncated JSON
  {
    std::ofstream f(ledger_file, std::ios::binary | std::ios::trunc);
    f << original_raw.substr(0, original_raw.size() / 2);
    f.close();
    auto r = store.load_and_verify_ledger("Alice");
    TEST_CHECK(!r.ok && r.corrupted && r.corrupted_index == 0);
  }
  restore_file();

  // Pop middle entry -> remaining entries re-chain from GENESIS
  TEST_CHECK(store.remove_pending_ids("Alice", {9002}));
  loaded = store.load_and_verify_ledger("Alice");
  TEST_CHECK(loaded.ok && !loaded.corrupted && loaded.entries.size() == 2);
  TEST_CHECK(loaded.entries[0].index == 0 &&
             loaded.entries[0].achievement_id == 9001);
  TEST_CHECK(loaded.entries[0].prev_hash == "GENESIS");
  TEST_CHECK(loaded.entries[1].index == 1 &&
             loaded.entries[1].achievement_id == 9003);
  TEST_CHECK(loaded.entries[1].prev_hash == loaded.entries[0].hash);

  // Quarantine cap on 9001 while keeping 9003 intact
  bool quarantined = false;
  for (uint32_t k = 1; k < ra::RaEngine::kMaxSyncFailuresPerEntry; ++k) {
    TEST_CHECK(store.increment_entry_fail_count(
        "Alice", 9001, ra::RaEngine::kMaxSyncFailuresPerEntry, "Unknown",
        quarantined));
    TEST_CHECK(!quarantined);
  }
  TEST_CHECK(store.increment_entry_fail_count(
      "Alice", 9001, ra::RaEngine::kMaxSyncFailuresPerEntry, "Unknown",
      quarantined));
  TEST_CHECK(quarantined);

  loaded = store.load_and_verify_ledger("Alice");
  TEST_CHECK(loaded.ok && loaded.entries.size() == 1 &&
             loaded.entries[0].achievement_id == 9003);
  TEST_CHECK(loaded.entries[0].index == 0 &&
             loaded.entries[0].prev_hash == "GENESIS");
  auto qlist = store.load_quarantined("Alice");
  TEST_CHECK(qlist.size() == 1 && qlist[0].achievement_id == 9001 &&
             qlist[0].reason == "Unknown");

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 3,4,5,6] Ledger hash chain, tamper suite, re-chain, & "
              "quarantine verified.\n");
}

// ---------------------------------------------------------------------------
// END-TO-END INTEGRATION TESTS
// ---------------------------------------------------------------------------

void test_e2e_full_offline_lifecycle_and_sync() {
  std::printf("[TEST 8] Full offline lifecycle (online cache -> offline play "
              "-> restart offline -> reconnect sync)...\n");
  auto dir = make_temp_dir("bk_ra_e2e_lifecycle");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // 1. Online boot: login + load game -> populates offline cache
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.logged_in == 1 && st.game_loaded == 1 &&
             st.has_offline_cache == 1;
    }));
    engine.shutdown();
  }

  // 2. Stop server -> offline auto-login fallback -> earn 9001 & 9004
  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.logged_in == 1 && st.game_loaded == 1 && st.offline_active == 1;
    }));

    auto evts = drain_events(engine);
    bool saw_offline_loaded = false;
    for (const auto &e : evts) {
      if (e.type == RA_EVT_OFFLINE_LOADED)
        saw_offline_loaded = true;
    }
    TEST_CHECK(saw_offline_loaded);

    run_baseline_frames(engine, rdram);
    trigger_ach_9001(rdram);
    trigger_ach_9004(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().pending_sync_count == 2;
    }));
    TEST_CHECK(engine.get_status().num_unlocked == 2);
    engine.shutdown();
  }

  // 3. Restart while STILL offline -> verify both stay unlocked & pending
  std::fill(rdram.begin(), rdram.end(), 0);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.logged_in == 1 && st.game_loaded == 1 && st.offline_active == 1;
    }));
    auto st = engine.get_status();
    TEST_CHECK(st.num_unlocked == 2 && st.pending_sync_count == 2);
    engine.shutdown();
  }

  // 4. Bring server back online -> boot online -> verify paced sync submits
  // both with valid signature & UA
  server.reset_counters();
  server.set_simulate_offline(false);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());

    bool saw_sync_complete = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_SYNC_COMPLETE)
          saw_sync_complete = true;
      }
      auto st = engine.get_status();
      return saw_sync_complete && st.pending_sync_count == 0 && !st.syncing;
    }));

    auto calls = server.award_calls();
    TEST_CHECK(calls.size() == 2);
    TEST_CHECK(calls[0].achievement_id == 9001 && calls[0].hardcore == "0");
    TEST_CHECK(calls[0].sig_v ==
               compute_ra_award_sig_md5(9001, "BanjoTester", 0));
    TEST_CHECK(calls[1].achievement_id == 9004 && calls[1].hardcore == "0");
    TEST_CHECK(calls[1].sig_v ==
               compute_ra_award_sig_md5(9004, "BanjoTester", 0));
    TEST_CHECK(server.invalid_ua_count() == 0);
    TEST_CHECK(server.hardcore_flag_count() == 0);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 8] Full offline lifecycle & sync verified.\n");
}

void test_e2e_offline_disabled_and_auth_error_no_fallback() {
  std::printf("[TEST 9,10] Offline disabled & 401 auth errors do NOT fall back "
              "to offline...\n");
  auto dir = make_temp_dir("bk_ra_e2e_disabled");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Cache online first
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  // Test 9: offline_enabled = false + transport error -> must fail login
  // cleanly
  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, false);
    TEST_CHECK(engine.try_auto_login());
    bool saw_fail = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_LOGIN_FAIL)
          saw_fail = true;
      }
      return saw_fail && !engine.get_status().logging_in;
    }));
    auto st = engine.get_status();
    TEST_CHECK(st.logged_in == 0 && st.offline_active == 0 &&
               st.game_loaded == 0);
    TEST_CHECK(engine.has_saved_session()); // Network error keeps saved token
    engine.shutdown();
  }

  // Test 10: HTTP 401 invalid token with offline_enabled = true -> must NOT
  // fall back to offline
  server.set_simulate_offline(false);
  server.set_reject_login(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    bool saw_fail = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_LOGIN_FAIL)
          saw_fail = true;
      }
      return saw_fail && !engine.get_status().logging_in;
    }));
    auto st = engine.get_status();
    TEST_CHECK(st.logged_in == 0 && st.offline_active == 0);
    TEST_CHECK(!engine.has_saved_session()); // Invalid token cleared
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 9,10] Offline disabled & 401 auth rejection verified.\n");
}

void test_e2e_mid_session_disconnect_and_next_launch_sync() {
  std::printf(
      "[TEST 11] Mid-session disconnect -> exit -> next-launch sync...\n");
  auto dir = make_temp_dir("bk_ra_e2e_midsession");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));

    // Drop network mid-session and trigger 9001
    run_baseline_frames(engine, rdram);
    server.set_simulate_offline(true);
    trigger_ach_9001(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().pending_sync_count == 1;
    }));
    engine.shutdown();
  }

  // Verify persisted in pending_ledger.json and syncs on next online launch
  server.reset_counters();
  server.set_simulate_offline(false);
  std::fill(rdram.begin(), rdram.end(), 0);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.pending_sync_count == 0 && !st.syncing;
    }));
    auto calls = server.award_calls();
    TEST_CHECK(calls.size() == 1 && calls[0].achievement_id == 9001);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 11] Mid-session disconnect durability verified.\n");
}

void test_e2e_live_reconnect_and_sync_now() {
  std::printf(
      "[TEST 12] Live Reconnect & Sync (sync_now) without restarting...\n");
  auto dir = make_temp_dir("bk_ra_e2e_livereconnect");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Cache online first
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  // Boot offline, earn 9001 & 9004, try sync_now while still offline, then
  // reconnect live!
  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1 &&
             engine.get_status().offline_active == 1;
    }));

    run_baseline_frames(engine, rdram);
    trigger_ach_9001(rdram);
    trigger_ach_9004(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().pending_sync_count == 2;
    }));

    // Attempt sync while server is still offline -> stays smoothly offline
    drain_events(engine);
    TEST_CHECK(engine.sync_now());
    bool saw_still_offline = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_SERVER_ERROR)
          saw_still_offline = true;
      }
      return saw_still_offline;
    }));
    TEST_CHECK(engine.get_status().offline_active == 1);
    TEST_CHECK(engine.get_status().pending_sync_count == 2);

    // Bring server back -> call sync_now() -> live transition + full sync
    server.reset_counters();
    server.set_simulate_offline(false);
    TEST_CHECK(engine.sync_now());
    bool saw_reconnected = false;
    bool saw_sync_done = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_RECONNECTED)
          saw_reconnected = true;
        if (e.type == RA_EVT_SYNC_COMPLETE)
          saw_sync_done = true;
      }
      auto st = engine.get_status();
      return saw_reconnected && saw_sync_done && st.offline_active == 0 &&
             st.pending_sync_count == 0;
    }));
    TEST_CHECK(server.award_calls().size() == 2);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 12] Live Reconnect & Sync verified.\n");
}

void test_e2e_dedup_pacing_and_quarantine() {
  std::printf("[TEST 13,14,15] Deduplication, 'User already has', pacing, and "
              "permanent error quarantine...\n");
  auto dir = make_temp_dir("bk_ra_e2e_sync_rules");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Online seed
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  // Case A (Test 13): Queue 9001 & 9004 offline, server pre_unlocked={9001},
  // already_has={9004}
  {
    ra::storage::OfflineStore store(dir / "retroachievements" / "offline");
    std::string err;
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9001,
                                           RA_BK_US_REV0_HASH, 0, 1001, err));
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9004,
                                           RA_BK_US_REV0_HASH, 0, 1002, err));

    server.reset_counters();
    server.set_pre_unlocked({9001});
    server.set_already_has_ids({9004});

    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.pending_sync_count == 0 && !st.syncing;
    }));
    auto calls = server.award_calls();
    // 9001 was pruned from startsession; only 9004 was sent and treated as
    // clean success
    TEST_CHECK(calls.size() == 1 && calls[0].achievement_id == 9004);
    engine.shutdown();
  }

  // Case B (Test 14): Pacing enforcement across 3 entries at 120ms pace
  {
    server.set_pre_unlocked({});
    server.set_already_has_ids({});
    server.reset_counters();

    ra::storage::OfflineStore store(dir / "retroachievements" / "offline");
    store.save_confirmed_unlocks("BanjoTester", {});
    std::string err;
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9001,
                                           RA_BK_US_REV0_HASH, 0, 2001, err));
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9002,
                                           RA_BK_US_REV0_HASH, 0, 2002, err));
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9004,
                                           RA_BK_US_REV0_HASH, 0, 2003, err));

    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(120);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(
        engine, rdram.data(),
        [&] {
          auto st = engine.get_status();
          return st.game_loaded == 1 && st.pending_sync_count == 0 &&
                 !st.syncing;
        },
        6000));

    auto calls = server.award_calls();
    TEST_CHECK(calls.size() == 3);
    auto span_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       calls[2].timestamp - calls[0].timestamp)
                       .count();
    TEST_CHECK(span_ms >= 200);
    engine.shutdown();
  }

  // Case C (Test 15): Permanent error quarantine (9001 rejected -> quarantined,
  // 9004 still syncs)
  {
    server.set_pre_unlocked({});
    server.set_perm_reject_ids({9001});
    server.reset_counters();

    ra::storage::OfflineStore store(dir / "retroachievements" / "offline");
    store.save_confirmed_unlocks("BanjoTester", {});
    std::string err;
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9001,
                                           RA_BK_US_REV0_HASH, 0, 3001, err));
    TEST_CHECK(store.append_pending_unlock("BanjoTester", 9004,
                                           RA_BK_US_REV0_HASH, 0, 3002, err));

    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.pending_sync_count == 0 && !st.syncing;
    }));

    auto calls = server.award_calls();
    int c9001 = 0, c9004 = 0;
    for (const auto &c : calls) {
      if (c.achievement_id == 9001)
        c9001++;
      if (c.achievement_id == 9004)
        c9004++;
    }
    TEST_CHECK(c9001 ==
               static_cast<int>(ra::RaEngine::kMaxSyncFailuresPerEntry));
    TEST_CHECK(c9004 == 1);
    auto qlist = store.load_quarantined("BanjoTester");
    TEST_CHECK(qlist.size() == 1 && qlist[0].achievement_id == 9001);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 13,14,15] Dedup, pacing, and permanent error quarantine "
              "verified.\n");
}

void test_e2e_tampered_ledger_blocks_sync_and_recovers() {
  std::printf("[TEST 16] Tampered ledger blocks sync until "
              "clear_offline_ledger()...\n");
  auto dir = make_temp_dir("bk_ra_e2e_tamper");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Online seed + queue 9001
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  ra::storage::OfflineStore store(dir / "retroachievements" / "offline");
  std::string err;
  TEST_CHECK(store.append_pending_unlock("BanjoTester", 9001,
                                         RA_BK_US_REV0_HASH, 0, 4001, err));

  // Tamper pending_ledger.json on disk
  auto ledger_file = store.user_dir("BanjoTester") / "pending_ledger.json";
  {
    std::ifstream f(ledger_file, std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(f)),
                    std::istreambuf_iterator<char>());
    size_t p = raw.find("9001");
    TEST_CHECK(p != std::string::npos);
    raw.replace(p, 4, "9002");
    std::ofstream out(ledger_file, std::ios::binary | std::ios::trunc);
    out << raw;
  }

  server.reset_counters();
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());

    bool saw_corrupted_evt = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_LEDGER_CORRUPTED)
          saw_corrupted_evt = true;
      }
      return engine.get_status().game_loaded == 1 && saw_corrupted_evt;
    }));

    auto st = engine.get_status();
    TEST_CHECK(st.ledger_corrupted == 1 && st.ledger_corrupted_index == 0);
    TEST_CHECK(server.award_calls().empty()); // Zero awards sent!

    engine.clear_offline_ledger();
    st = engine.get_status();
    TEST_CHECK(st.ledger_corrupted == 0 && st.pending_sync_count == 0);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 16] Tampered ledger protection & recovery verified.\n");
}

void test_e2e_offline_badges_rp_challenges_progress() {
  std::printf("[TEST 17] Offline badge disk cache, Rich Presence, challenges, "
              "& progress...\n");
  auto dir = make_temp_dir("bk_ra_e2e_badges_rp");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Online boot -> wait until badge a_90001 and g_010210 are cached on disk
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    std::vector<uint8_t> rgba(RA_BADGE_RGBA_BYTES, 0);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1 &&
             engine.fetch_badge_rgba32("a_90001_lock", rgba.data()) ==
                 RA_BADGE_FETCH_READY &&
             engine.fetch_badge_rgba32("g_010210", rgba.data()) ==
                 RA_BADGE_FETCH_READY;
    }));
    engine.shutdown();
  }

  // Go offline -> verify 0 network calls, badges served from disk, RP +
  // challenge + progress live
  server.set_simulate_offline(true);
  server.reset_counters();
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1 &&
             engine.get_status().offline_active == 1;
    }));

    std::vector<uint8_t> rgba(RA_BADGE_RGBA_BYTES, 0);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.fetch_badge_rgba32("a_90001_lock", rgba.data()) ==
             RA_BADGE_FETCH_READY;
    }));
    TEST_CHECK(rgba[0] == 244 && rgba[1] == 196 && rgba[2] == 48 &&
               rgba[3] == 255);
    TEST_CHECK(server.badge_requests() == 0);

    // Baseline + trigger challenge (0x108=1), measured progress (0x104=42), and
    // RP (0x100=1 -> Wait keep 0x100=0 then 1? 0x100=1 unlocks 9001 and updates
    // RP)
    for (int f = 0; f < 2; ++f)
      engine.tick(rdram.data(), false);
    rdram[0x000108u] = 1;
    rdram[0x00010Cu] = 0;
    rdram[0x000104u] = 42;
    rdram[0x000100u] = 1;
    for (int f = 0; f < 65; ++f)
      engine.tick(rdram.data(), false);

    auto st = engine.get_status();
    TEST_CHECK(st.active_challenge_count == 1);
    TEST_CHECK(st.progress_active == 1);
    TEST_CHECK(std::string(st.rich_presence) == "Spiral Mountain (1 Jiggies)");

    RaProgressInfo pr = engine.get_progress();
    TEST_CHECK(pr.active == 1 && std::string(pr.progress_text) == "42/100");
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf(
      "[PASS 17] Offline badges, RP, challenges, & progress verified.\n");
}

void test_e2e_multi_user_isolation() {
  std::printf("[TEST 18] Multi-user isolation (User A's offline unlocks never "
              "sync under User B)...\n");
  auto dir = make_temp_dir("bk_ra_e2e_multiuser");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // UserA signs in online -> caches -> goes offline -> earns 9001 -> logout
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("UserA", "PassA");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login("UserA"));
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1 &&
             engine.get_status().offline_active == 1;
    }));
    run_baseline_frames(engine, rdram);
    trigger_ach_9001(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().pending_sync_count == 1;
    }));
    engine.logout();
    engine.shutdown();
  }

  // UserB signs in online -> must NOT sync UserA's 9001!
  std::fill(rdram.begin(), rdram.end(), 0);
  server.reset_counters();
  server.set_simulate_offline(false);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    engine.login_with_password("UserB", "PassB");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    for (int f = 0; f < 10; ++f) {
      engine.tick(rdram.data(), false);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    TEST_CHECK(server.award_calls().empty());
    TEST_CHECK(engine.get_status().pending_sync_count == 0);
    engine.shutdown();
  }

  // Verify UserA's pending_ledger still intact
  ra::storage::OfflineStore store(dir / "retroachievements" / "offline");
  TEST_CHECK(store.get_pending_count("UserA") == 1);

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 18] Multi-user isolation verified.\n");
}

void test_e2e_manual_offline_via_exported_abi() {
  std::printf("[TEST 19] Manual ra_ext_start_offline_session & ABI "
              "verification via dlopen...\n");
  auto dir = make_temp_dir("bk_ra_e2e_abi");

  OfflineMockRaServer server;
  TEST_CHECK(server.start());
  std::string url = server.base_url();
  set_env_var("BANJO_RA_TEST_API_HOST", url.c_str());
  set_env_var("BANJO_RA_TEST_MEDIA_HOST", url.c_str());
  set_env_var("BANJO_RA_TEST_SYNC_PACE_MS", "10");

  using RecompFunc = void (*)(uint8_t *rdram, recomp_context *ctx);
#if defined(_WIN32)
  HMODULE mod = LoadLibraryA(RA_TEST_EXTLIB_PATH);
  TEST_CHECK(mod != nullptr);
  auto sym = [&](const char *name) -> RecompFunc {
    return reinterpret_cast<RecompFunc>(GetProcAddress(mod, name));
  };
#else
  void *mod = dlopen(RA_TEST_EXTLIB_PATH, RTLD_NOW | RTLD_LOCAL);
  TEST_CHECK(mod != nullptr);
  auto sym = [&](const char *name) -> RecompFunc {
    return reinterpret_cast<RecompFunc>(dlsym(mod, name));
  };
#endif

  auto fn_init = sym("ra_ext_init");
  auto fn_shutdown = sym("ra_ext_shutdown");
  auto fn_set_options = sym("ra_ext_set_options");
  auto fn_tick = sym("ra_ext_tick");
  auto fn_login_pass = sym("ra_ext_login_password");
  auto fn_get_status = sym("ra_ext_get_status");
  auto fn_start_offline = sym("ra_ext_start_offline_session");
  auto fn_sync_now = sym("ra_ext_sync_now");
  auto fn_clear_ledger = sym("ra_ext_clear_offline_ledger");
  TEST_CHECK(fn_init && fn_shutdown && fn_set_options && fn_tick &&
             fn_login_pass && fn_get_status && fn_start_offline &&
             fn_sync_now && fn_clear_ledger);

  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);
  const uint32_t V_DIR = 0x81001000u;
  const uint32_t V_USER = 0x81002000u;
  const uint32_t V_PASS = 0x81002200u;
  const uint32_t V_STATUS = 0x81003000u;

  auto status_i32 = [&](size_t off) -> int32_t {
    return static_cast<int32_t>(ra::abi::read_mips_u32(
        rdram.data(), V_STATUS + static_cast<uint32_t>(off)));
  };
  auto status_u32 = [&](size_t off) -> uint32_t {
    return ra::abi::read_mips_u32(rdram.data(),
                                  V_STATUS + static_cast<uint32_t>(off));
  };

  recomp_context ctx{};
  ra::abi::write_mips_string(rdram.data(), V_DIR, dir.string().size() + 1,
                             dir.string().c_str());
  ctx.r4 = static_cast<int32_t>(V_DIR);
  fn_init(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);

  ctx.r4 = 0;
  ctx.r5 = 0;
  ctx.r6 = 0;
  ctx.r7 = 1;
  fn_set_options(rdram.data(), &ctx);

  ra::abi::write_mips_string(rdram.data(), V_USER, 16, "BanjoTester");
  ra::abi::write_mips_string(rdram.data(), V_PASS, 16, "Secret");
  ctx.r4 = static_cast<int32_t>(V_USER);
  ctx.r5 = static_cast<int32_t>(V_PASS);
  fn_login_pass(rdram.data(), &ctx);

  auto wait_abi = [&](auto pred) -> bool {
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
               .count() < 5000) {
      ctx.r4 = 0;
      fn_tick(rdram.data(), &ctx);
      ctx.r4 = static_cast<int32_t>(V_STATUS);
      fn_get_status(rdram.data(), &ctx);
      if (pred())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };

  TEST_CHECK(wait_abi([&] {
    return status_i32(offsetof(RaStatusSnapshot, game_loaded)) == 1 &&
           status_i32(offsetof(RaStatusSnapshot, has_offline_cache)) == 1;
  }));
  fn_shutdown(rdram.data(), &ctx);

  // Re-init offline, manually call ra_ext_start_offline_session, earn 9001,
  // then ra_ext_sync_now!
  server.set_simulate_offline(true);
  ctx.r4 = static_cast<int32_t>(V_DIR);
  fn_init(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  ctx.r4 = 0;
  ctx.r5 = 0;
  ctx.r6 = 0;
  ctx.r7 = 1;
  fn_set_options(rdram.data(), &ctx);

  fn_start_offline(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(wait_abi([&] {
    return status_i32(offsetof(RaStatusSnapshot, game_loaded)) == 1 &&
           status_i32(offsetof(RaStatusSnapshot, offline_active)) == 1;
  }));

  for (int f = 0; f < 2; ++f) {
    ctx.r4 = 0;
    fn_tick(rdram.data(), &ctx);
  }
  trigger_ach_9001(rdram);
  TEST_CHECK(wait_abi([&] {
    return status_u32(offsetof(RaStatusSnapshot, pending_sync_count)) == 1;
  }));

  server.reset_counters();
  server.set_simulate_offline(false);
  fn_sync_now(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(wait_abi([&] {
    return status_i32(offsetof(RaStatusSnapshot, offline_active)) == 0 &&
           status_u32(offsetof(RaStatusSnapshot, pending_sync_count)) == 0 &&
           status_i32(offsetof(RaStatusSnapshot, syncing)) == 0;
  }));
  TEST_CHECK(server.award_calls().size() == 1);

  fn_clear_ledger(rdram.data(), &ctx);
  fn_shutdown(rdram.data(), &ctx);

  server.stop();
#if defined(_WIN32)
  FreeLibrary(mod);
#else
  dlclose(mod);
#endif
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 19] Manual offline session & sync via exported MIPS ABI "
              "verified.\n");
}

void test_e2e_transient_boot_glitch_retries_and_stays_online() {
  std::printf("[TEST 20] Transient boot glitch retries and stays online...\n");
  auto dir = make_temp_dir("bk_ra_e2e_boot_retry");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Seed offline cache online
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.has_offline_cache == 1;
    }));
    engine.shutdown();
  }

  // Drop the very first connection at boot, then succeed on retry
  server.reset_counters();
  server.set_fail_next_connections(1);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_boot_retry_config(2, 20);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.logged_in == 1 && st.game_loaded == 1;
    }));
    TEST_CHECK(engine.get_status().offline_active == 0);

    run_baseline_frames(engine, rdram);
    trigger_ach_9001(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return server.award_calls().size() == 1;
    }));
    TEST_CHECK(engine.get_status().pending_sync_count == 0);
    TEST_CHECK(engine.get_status().offline_active == 0);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 20] Transient boot glitch retry verified.\n");
}

void test_e2e_auto_reconnect_and_sync_after_offline_fallback() {
  std::printf("[TEST 21] Auto-reconnect & sync after boot offline fallback "
              "(without manual sync_now)...\n");
  auto dir = make_temp_dir("bk_ra_e2e_autoreconnect");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Seed offline cache online
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.has_offline_cache == 1;
    }));
    engine.shutdown();
  }

  // Boot while offline -> falls back to offline_active_ == 1
  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_boot_retry_config(2, 20);
    engine.set_auto_reconnect_intervals_ms(80, 200);
    engine.set_sync_pace_ms(10);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      auto st = engine.get_status();
      return st.game_loaded == 1 && st.offline_active == 1;
    }));

    // Pump for ~220ms while still offline -> background probes must be silent
    drain_events(engine);
    bool saw_server_error = false;
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
               .count() < 220) {
      engine.tick(rdram.data(), false);
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_SERVER_ERROR) {
          saw_server_error = true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TEST_CHECK(!saw_server_error);
    TEST_CHECK(engine.get_status().offline_active == 1);

    // Earn 9001 while offline
    run_baseline_frames(engine, rdram);
    trigger_ach_9001(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().pending_sync_count == 1;
    }));

    // Restore server WITHOUT calling sync_now() -> auto-reconnects & syncs!
    server.reset_counters();
    server.set_simulate_offline(false);
    bool saw_reconnected = false;
    bool saw_sync_done = false;
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_RECONNECTED)
          saw_reconnected = true;
        if (e.type == RA_EVT_SYNC_COMPLETE)
          saw_sync_done = true;
      }
      auto st = engine.get_status();
      return saw_reconnected && saw_sync_done && st.offline_active == 0 &&
             st.pending_sync_count == 0;
    }));

    auto calls = server.award_calls();
    TEST_CHECK(calls.size() == 1 && calls[0].achievement_id == 9001);

    // Next unlock goes straight online
    trigger_ach_9004(rdram);
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return server.award_calls().size() == 2;
    }));
    TEST_CHECK(engine.get_status().pending_sync_count == 0);
    TEST_CHECK(engine.get_status().offline_active == 0);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 21] Auto-reconnect & sync verified.\n");
}

void test_e2e_auto_reconnect_pauses_on_auth_error() {
  std::printf("[TEST 22] Auto-reconnect pauses cleanly on 401 auth error...\n");
  auto dir = make_temp_dir("bk_ra_e2e_autoreconnect_auth");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  OfflineMockRaServer server;
  TEST_CHECK(server.start());

  // Seed offline cache online
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_options(false, false, false, true);
    engine.login_with_password("BanjoTester", "Pass123");
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1;
    }));
    engine.shutdown();
  }

  // Boot offline, then restore server with reject_login=true
  server.set_simulate_offline(true);
  {
    ra::RaEngine engine;
    TEST_CHECK(engine.init(dir, server.base_url(), server.base_url()));
    engine.set_boot_retry_config(2, 20);
    engine.set_auto_reconnect_intervals_ms(60, 120);
    engine.set_options(false, false, false, true);
    TEST_CHECK(engine.try_auto_login());
    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return engine.get_status().game_loaded == 1 &&
             engine.get_status().offline_active == 1;
    }));

    drain_events(engine);
    server.reset_counters();
    server.set_reject_login(true);
    server.set_simulate_offline(false);

    TEST_CHECK(pump_engine_until(engine, rdram.data(), [&] {
      return server.login_requests() >= 1;
    }));

    // Pump another ~250ms; must stop polling after the 401 and emit 0 errors
    bool saw_server_error = false;
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
               .count() < 250) {
      engine.tick(rdram.data(), false);
      for (const auto &e : drain_events(engine)) {
        if (e.type == RA_EVT_SERVER_ERROR) {
          saw_server_error = true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TEST_CHECK(server.login_requests() == 1);
    TEST_CHECK(!saw_server_error);
    TEST_CHECK(engine.get_status().offline_active == 1);
    engine.shutdown();
  }

  server.stop();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::printf("[PASS 22] Auto-reconnect pause on auth error verified.\n");
}

} // namespace

int main() {
  test_unit_sha256_vectors();
  test_unit_store_roundtrip_and_isolation();
  test_unit_ledger_chain_and_tamper_detection();

  test_e2e_full_offline_lifecycle_and_sync();
  test_e2e_offline_disabled_and_auth_error_no_fallback();
  test_e2e_mid_session_disconnect_and_next_launch_sync();
  test_e2e_live_reconnect_and_sync_now();
  test_e2e_dedup_pacing_and_quarantine();
  test_e2e_tampered_ledger_blocks_sync_and_recovers();
  test_e2e_offline_badges_rp_challenges_progress();
  test_e2e_multi_user_isolation();
  test_e2e_manual_offline_via_exported_abi();
  test_e2e_transient_boot_glitch_retries_and_stays_online();
  test_e2e_auto_reconnect_and_sync_after_offline_fallback();
  test_e2e_auto_reconnect_pauses_on_auth_error();

  std::printf("\nALL OFFLINE RETROACHIEVEMENTS TESTS PASSED!\n");
  return 0;
}
