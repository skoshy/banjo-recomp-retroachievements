#include "ra_engine.hpp"
#include "ra_ipc.h"
#include "recomp_abi.hpp"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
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

// Build a valid uncompressed 4x4 RGBA PNG so stb_image decodes & BadgeCache
// resizes to 64x64.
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

  // IHDR: 4x4, 8-bit RGBA (color type 6)
  std::vector<uint8_t> ihdr;
  write_be32(ihdr, 4);
  write_be32(ihdr, 4);
  ihdr.push_back(8); // bit depth
  ihdr.push_back(6); // RGBA
  ihdr.push_back(0); // compression
  ihdr.push_back(0); // filter
  ihdr.push_back(0); // interlace
  append_chunk(png, "IHDR", ihdr);

  // Raw scanlines: 4 rows * (1 filter byte + 4*4 RGBA bytes) = 68 bytes
  std::vector<uint8_t> raw;
  for (int y = 0; y < 4; ++y) {
    raw.push_back(0); // filter None
    for (int x = 0; x < 4; ++x) {
      raw.push_back(244); // R (gold)
      raw.push_back(196); // G
      raw.push_back(48);  // B
      raw.push_back(255); // A
    }
  }

  // Zlib stored block (no compression)
  std::vector<uint8_t> zlib;
  zlib.push_back(0x78);
  zlib.push_back(0x01);
  zlib.push_back(0x01); // BFINAL=1, BTYPE=00 (stored)
  uint16_t len = static_cast<uint16_t>(raw.size());
  uint16_t nlen = static_cast<uint16_t>(~len);
  zlib.push_back(static_cast<uint8_t>(len & 0xFF));
  zlib.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
  zlib.push_back(static_cast<uint8_t>(nlen & 0xFF));
  zlib.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
  zlib.insert(zlib.end(), raw.begin(), raw.end());

  // Adler-32
  uint32_t s1 = 1, s2 = 0;
  for (uint8_t b : raw) {
    s1 = (s1 + b) % 65521u;
    s2 = (s2 + s1) % 65521u;
  }
  uint32_t adler = (s2 << 16) | s1;
  write_be32(zlib, adler);
  append_chunk(png, "IDAT", zlib);
  append_chunk(png, "IEND", {});
  return png;
}

class MockRaHttpServer {
public:
  MockRaHttpServer() : png_bytes_(make_test_png_4x4()) {}
  ~MockRaHttpServer() { stop(); }

  bool start() {
#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      return false;
    }
#endif
    listen_sock_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_sock_ == INVALID_SOCK) {
      return false;
    }

    int opt = 1;
    setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char *>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // Ephemeral port

    if (::bind(listen_sock_, reinterpret_cast<sockaddr *>(&addr),
               sizeof(addr)) != 0) {
      close_sock(listen_sock_);
      listen_sock_ = INVALID_SOCK;
      return false;
    }
    if (::listen(listen_sock_, 16) != 0) {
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
    thread_ = std::thread(&MockRaHttpServer::serve_loop, this);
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

  uint16_t port() const { return port_; }
  std::string base_url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }

  int total_requests() const { return total_requests_.load(); }
  int award_requests() const { return award_requests_.load(); }
  int invalid_ua_count() const { return invalid_ua_count_.load(); }
  int hardcore_flag_count() const { return hardcore_flag_count_.load(); }
  int badge_requests() const { return badge_requests_.load(); }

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
      if (!running_) {
        break;
      }
      if (sel <= 0) {
        continue;
      }
      sockaddr_in cli{};
      socklen_t clilen = sizeof(cli);
      sock_t client =
          ::accept(listen_sock_, reinterpret_cast<sockaddr *>(&cli), &clilen);
      if (client == INVALID_SOCK) {
        break;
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
      if (n <= 0) {
        break;
      }
      req.append(buf, static_cast<size_t>(n));
      if (header_end == std::string::npos) {
        header_end = req.find("\r\n\r\n");
        if (header_end != std::string::npos) {
          std::string headers = req.substr(0, header_end);
          size_t cl_pos = headers.find("Content-Length:");
          if (cl_pos == std::string::npos) {
            cl_pos = headers.find("content-length:");
          }
          if (cl_pos != std::string::npos) {
            content_len = static_cast<size_t>(
                std::strtoul(headers.c_str() + cl_pos + 15, nullptr, 10));
          }
        }
      }
      if (header_end != std::string::npos &&
          req.size() >= header_end + 4 + content_len) {
        break;
      }
    }

    if (header_end == std::string::npos) {
      return;
    }

    std::string head = req.substr(0, header_end);
    std::string body = req.substr(header_end + 4, content_len);
    total_requests_++;

    // Extract User-Agent header
    std::string ua;
    size_t ua_pos = head.find("User-Agent:");
    if (ua_pos == std::string::npos) {
      ua_pos = head.find("user-agent:");
    }
    if (ua_pos != std::string::npos) {
      size_t line_end = head.find("\r\n", ua_pos);
      ua = head.substr(ua_pos + 11, line_end == std::string::npos
                                        ? std::string::npos
                                        : (line_end - (ua_pos + 11)));
      while (!ua.empty() && ua.front() == ' ') {
        ua.erase(ua.begin());
      }
    }
    if (ua.rfind("BanjoRecompRA/" RA_MOD_VERSION_STR " (", 0) != 0 ||
        ua.find("rcheevos/") == std::string::npos) {
      invalid_ua_count_++;
    }

    // Parse request line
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
      std::string resp_hdr = "HTTP/1.1 200 OK\r\n"
                             "Content-Type: image/png\r\n"
                             "Connection: close\r\n"
                             "Content-Length: " +
                             std::to_string(png_bytes_.size()) + "\r\n\r\n";
      ::send(client, resp_hdr.data(), static_cast<int>(resp_hdr.size()), 0);
      ::send(client, reinterpret_cast<const char *>(png_bytes_.data()),
             static_cast<int>(png_bytes_.size()), 0);
      return;
    }

    std::string resp_json =
        "{\"Success\":false,\"Error\":\"Unhandled mock endpoint\"}";
    if (params.find("r=login2") != std::string::npos) {
      resp_json =
          "{\"Success\":true,\"User\":\"BanjoTester\",\"Token\":\"TokMock999\","
          "\"Score\":500,\"SoftcoreScore\":320,\"Messages\":0,"
          "\"Permissions\":1,\"AccountType\":\"Registered\"}";
    } else if (params.find("r=achievementsets") != std::string::npos) {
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
          "100 notes in one hit\","
          "\"Flags\":3,\"Points\":25,\"Type\":\"missable\",\"Rarity\":14.25,"
          "\"MemAddr\":\"1=1_M:0xH000104=100\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90002\","
          "\"Created\":1500000000,\"Modified\":1600000000},"
          "{\"ID\":9003,\"Title\":\"Challenge Master\",\"Description\":\"Win "
          "without taking damage\","
          "\"Flags\":3,\"Points\":15,\"Type\":\"\",\"Rarity\":22.0,"
          "\"MemAddr\":\"0xH000108=1_T:0xH00010C=1\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90003\","
          "\"Created\":1500000000,\"Modified\":1600000000},"
          "{\"ID\":9004,\"Title\":\"Word Check\",\"Description\":\"32-bit N64 "
          "RDRAM value check\","
          "\"Flags\":3,\"Points\":5,\"Type\":\"\",\"Rarity\":50.0,"
          "\"MemAddr\":\"0xX000110=305419896\",\"Author\":\"Dev\","
          "\"BadgeName\":\"90004\","
          "\"Created\":1500000000,\"Modified\":1600000000}"
          "],"
          "\"Leaderboards\":[]"
          "}]}";
    } else if (params.find("r=startsession") != std::string::npos) {
      resp_json = "{\"Success\":true,\"Unlocks\":[],\"HardcoreUnlocks\":[],"
                  "\"ServerNow\":1733000000}";
    } else if (params.find("r=ping") != std::string::npos) {
      resp_json = "{\"Success\":true}";
    } else if (params.find("r=awardachievement") != std::string::npos) {
      award_requests_++;
      resp_json = "{\"Success\":true,\"Score\":500,\"SoftcoreScore\":330,"
                  "\"AchievementID\":9001,\"AchievementsRemaining\":2}";
    }

    std::string http_resp = "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json\r\n"
                            "Connection: close\r\n"
                            "Content-Length: " +
                            std::to_string(resp_json.size()) + "\r\n\r\n" +
                            resp_json;
    ::send(client, http_resp.data(), static_cast<int>(http_resp.size()), 0);
  }

  sock_t listen_sock_ = INVALID_SOCK;
  uint16_t port_ = 0;
  std::atomic<bool> running_{false};
  std::thread thread_;
  std::vector<uint8_t> png_bytes_;

  std::atomic<int> total_requests_{0};
  std::atomic<int> award_requests_{0};
  std::atomic<int> invalid_ua_count_{0};
  std::atomic<int> hardcore_flag_count_{0};
  std::atomic<int> badge_requests_{0};
};

// Write a string into simulated MIPS RDRAM using N64Recomp MEM_B byte-swapping
// (^ 3)
void write_test_mips_str(uint8_t *rdram, uint32_t vaddr, const char *s) {
  ra::abi::write_mips_string(rdram, vaddr, std::strlen(s) + 1, s);
}

using RecompFunc = void (*)(uint8_t *rdram, recomp_context *ctx);

void test_abi_and_dlopen() {
  std::printf("[TEST] Dynamic library ABI & symbol table verification...\n");
  const std::string lib_path = RA_TEST_EXTLIB_PATH;
  const char *expected_exports[] = {"ra_ext_init",
                                    "ra_ext_shutdown",
                                    "ra_ext_set_options",
                                    "ra_ext_tick",
                                    "ra_ext_login_password",
                                    "ra_ext_auto_login",
                                    "ra_ext_has_saved_session",
                                    "ra_ext_get_saved_username",
                                    "ra_ext_logout",
                                    "ra_ext_reload_game",
                                    "ra_ext_get_status",
                                    "ra_ext_poll_event",
                                    "ra_ext_get_achievement_count",
                                    "ra_ext_get_achievement",
                                    "ra_ext_get_challenge",
                                    "ra_ext_get_progress",
                                    "ra_ext_fetch_badge_rgba32",
                                    "ra_ext_sync_now",
                                    "ra_ext_start_offline_session",
                                    "ra_ext_clear_offline_ledger",
                                    "ra_ext_consume_enter_press"};

#if defined(_WIN32)
  HMODULE mod = LoadLibraryA(lib_path.c_str());
  TEST_CHECK(mod != nullptr);
  auto *api_ver =
      reinterpret_cast<uint32_t *>(GetProcAddress(mod, "recomp_api_version"));
  TEST_CHECK(api_ver != nullptr && *api_ver == 1);
  for (const char *sym : expected_exports) {
    TEST_CHECK(GetProcAddress(mod, sym) != nullptr);
  }
  FreeLibrary(mod);
#else
  void *mod = dlopen(lib_path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!mod) {
    std::fprintf(stderr, "dlopen failed: %s\n", dlerror());
  }
  TEST_CHECK(mod != nullptr);
  auto *api_ver =
      reinterpret_cast<uint32_t *>(dlsym(mod, "recomp_api_version"));
  TEST_CHECK(api_ver != nullptr && *api_ver == 1);
  for (const char *sym : expected_exports) {
    TEST_CHECK(dlsym(mod, sym) != nullptr);
  }
  dlclose(mod);
#endif
  std::printf(
      "[PASS] Dynamic library exports and recomp_api_version == 1 verified.\n");
}

void test_mips_memory_and_casual_guards() {
  std::printf("[TEST] MIPS byte-swap & Casual Mode parameter guard tests...\n");
  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);

  // Test string roundtrip using MEM_B (^ 3)
  const uint32_t str_vaddr = 0x81000100u;
  write_test_mips_str(rdram.data(), str_vaddr, "Banjo-Kazooie");
  std::string decoded = ra::abi::read_mips_string(rdram.data(), str_vaddr);
  TEST_CHECK(decoded == "Banjo-Kazooie");

  // Verify physical byte 0 at 0x81000100 actually resides at phys^3
  TEST_CHECK(rdram[0x01000100u ^ 3u] == 'B');

  // Test Casual Mode param detection
  TEST_CHECK(ra::RaEngine::contains_hardcore_param(
      "https://retroachievements.org/dorequest.php?h=1", nullptr));
  TEST_CHECK(ra::RaEngine::contains_hardcore_param(
      "https://example.com", "r=awardachievement&a=5&h=1&t=abc"));
  TEST_CHECK(!ra::RaEngine::contains_hardcore_param(
      "https://example.com", "r=awardachievement&a=5&h=0&t=abc"));
  TEST_CHECK(!ra::RaEngine::contains_hardcore_param("https://example.com",
                                                    "r=login2&u=user&path=1"));

  std::printf(
      "[PASS] MIPS byte-swap & Casual Mode parameter guards verified.\n");
}

void test_end_to_end_via_recomp_abi() {
  std::printf("[TEST] End-to-end Casual Mode flow through exported "
              "recomp_func_t ABI...\n");

  MockRaHttpServer server;
  TEST_CHECK(server.start());
  std::string url = server.base_url();
  set_env_var("BANJO_RA_TEST_API_HOST", url.c_str());
  set_env_var("BANJO_RA_TEST_MEDIA_HOST", url.c_str());

  std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / "banjo_ra_test_data";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  // Load the shared library directly so we exercise the exact recomp_func_t
  // exports!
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
  auto fn_login_password = sym("ra_ext_login_password");
  auto fn_auto_login = sym("ra_ext_auto_login");
  auto fn_has_session = sym("ra_ext_has_saved_session");
  auto fn_logout = sym("ra_ext_logout");
  auto fn_get_status = sym("ra_ext_get_status");
  auto fn_poll_event = sym("ra_ext_poll_event");
  auto fn_get_ach_count = sym("ra_ext_get_achievement_count");
  auto fn_get_ach = sym("ra_ext_get_achievement");
  auto fn_get_challenge = sym("ra_ext_get_challenge");
  auto fn_get_progress = sym("ra_ext_get_progress");
  auto fn_fetch_badge = sym("ra_ext_fetch_badge_rgba32");
  auto fn_consume_enter = sym("ra_ext_consume_enter_press");

  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);
  // MIPS virtual scratch regions
  const uint32_t V_DIR = 0x81001000u;
  const uint32_t V_USER = 0x81002000u;
  const uint32_t V_PASS = 0x81002200u;
  const uint32_t V_STATUS = 0x81003000u;
  const uint32_t V_EVENT = 0x81004000u;
  const uint32_t V_ACH = 0x81005000u;
  const uint32_t V_CHAL = 0x81006000u;
  const uint32_t V_PROG = 0x81007000u;
  const uint32_t V_KEY = 0x81008000u;
  const uint32_t V_RGBA = 0x81010000u;

  auto read_status_field_i32 = [&](size_t off) -> int32_t {
    return static_cast<int32_t>(ra::abi::read_mips_u32(
        rdram.data(), V_STATUS + static_cast<uint32_t>(off)));
  };
  auto read_status_field_u32 = [&](size_t off) -> uint32_t {
    return ra::abi::read_mips_u32(rdram.data(),
                                  V_STATUS + static_cast<uint32_t>(off));
  };

  std::string dir_str = tmp_dir.string();
  write_test_mips_str(rdram.data(), V_DIR, dir_str.c_str());

  recomp_context ctx{};
  ctx.r4 = static_cast<int32_t>(V_DIR);
  fn_init(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);

  ctx.r4 = 0; // encore
  ctx.r5 = 0; // unofficial
  ctx.r6 = 0; // debug
  ctx.r7 = 1; // offline_enabled
  fn_set_options(rdram.data(), &ctx);

  // Headless keyboard helper must safely return 0 when armed or disarmed.
  ctx.r4 = 0;
  fn_consume_enter(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 0);
  ctx.r4 = 1;
  fn_consume_enter(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 0);

  // Login with password -> verifies token saved and password NOT saved on disk
  write_test_mips_str(rdram.data(), V_USER, "BanjoTester");
  write_test_mips_str(rdram.data(), V_PASS, "SecretJiggyPass!");
  ctx.r4 = static_cast<int32_t>(V_USER);
  ctx.r5 = static_cast<int32_t>(V_PASS);
  fn_login_password(rdram.data(), &ctx);

  auto wait_until = [&](auto pred, int timeout_ms = 5000) -> bool {
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
               .count() < timeout_ms) {
      ctx.r4 = 0;
      fn_tick(rdram.data(), &ctx);
      if (pred()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return false;
  };

  TEST_CHECK(wait_until([&] {
    ctx.r4 = static_cast<int32_t>(V_STATUS);
    fn_get_status(rdram.data(), &ctx);
    return read_status_field_i32(offsetof(RaStatusSnapshot, logged_in)) == 1 &&
           read_status_field_i32(offsetof(RaStatusSnapshot, game_loaded)) == 1;
  }));

  // Verify Casual Mode strictly enforced & token persisted without password
  TEST_CHECK(
      read_status_field_i32(offsetof(RaStatusSnapshot, hardcore_enabled)) == 0);
  TEST_CHECK(read_status_field_u32(offsetof(RaStatusSnapshot, game_id)) ==
             RA_BK_GAME_ID);
  TEST_CHECK(read_status_field_u32(offsetof(RaStatusSnapshot, num_core)) == 4);

  std::filesystem::path sess_path =
      tmp_dir / "retroachievements" / "ra_session.json";
  TEST_CHECK(std::filesystem::exists(sess_path));
  {
    std::ifstream sf(sess_path);
    std::string content((std::istreambuf_iterator<char>(sf)),
                        std::istreambuf_iterator<char>());
    TEST_CHECK(content.find("TokMock999") != std::string::npos);
    TEST_CHECK(content.find("SecretJiggyPass!") == std::string::npos);
  }

  // Drain initial events (LOGIN_OK, GAME_LOADED)
  bool saw_login_ok = false, saw_game_loaded = false;
  while (true) {
    ctx.r4 = static_cast<int32_t>(V_EVENT);
    fn_poll_event(rdram.data(), &ctx);
    if (static_cast<int32_t>(ctx.r2) == 0)
      break;
    int32_t etype = static_cast<int32_t>(ra::abi::read_mips_u32(
        rdram.data(), V_EVENT + offsetof(RaUiEvent, type)));
    if (etype == RA_EVT_LOGIN_OK)
      saw_login_ok = true;
    if (etype == RA_EVT_GAME_LOADED)
      saw_game_loaded = true;
  }
  TEST_CHECK(saw_login_ok && saw_game_loaded);

  // Test simulated N64 RDRAM mutations:
  // rcheevos reads raw word-swapped RDRAM directly (identical to
  // Mupen64Plus/RetroArch). First run 2 baseline frames with 0 values so
  // measured_value baseline is 0.
  rdram[0x000108u] = 0;
  rdram[0x00010Cu] = 0;
  rdram[0x000104u] = 0;
  rdram[0x000100u] = 0;
  for (int f = 0; f < 2; ++f) {
    ctx.r4 = 0;
    fn_tick(rdram.data(), &ctx);
  }

  // 1. Challenge indicator active (0x000108 == 1, trigger 0x00010C == 0) and
  // measured progress (0x000104: 0 -> 42)
  rdram[0x000108u] = 1;  // Prime condition TRUE -> challenge indicator shows
  rdram[0x00010Cu] = 0;  // Trigger condition FALSE
  rdram[0x000104u] = 42; // Measured 42/100

  for (int f = 0; f < 3; ++f) {
    ctx.r4 = 0;
    fn_tick(rdram.data(), &ctx);
  }

  ctx.r4 = static_cast<int32_t>(V_STATUS);
  fn_get_status(rdram.data(), &ctx);
  TEST_CHECK(read_status_field_i32(
                 offsetof(RaStatusSnapshot, active_challenge_count)) == 1);
  TEST_CHECK(
      read_status_field_i32(offsetof(RaStatusSnapshot, progress_active)) == 1);

  ctx.r4 = 0;
  ctx.r5 = static_cast<int32_t>(V_CHAL);
  fn_get_challenge(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(ra::abi::read_mips_u32(rdram.data(),
                                    V_CHAL + offsetof(RaChallengeEntry, id)) ==
             9003);

  ctx.r4 = static_cast<int32_t>(V_PROG);
  fn_get_progress(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(ra::abi::read_mips_string(
                 rdram.data(),
                 V_PROG + offsetof(RaProgressInfo, progress_text)) == "42/100");

  // 2. Trigger Achievement 9001 ("First Jiggy") at 0x000100 = 1 AND 32-bit word
  // 9004 at 0x000110 = 0x12345678
  rdram[0x000100u] = 1;
  ra::abi::write_mips_u32(rdram.data(), 0x80000110u, 0x12345678u);
  bool saw_unlock_9001 = false;
  bool saw_unlock_9004 = false;
  TEST_CHECK(wait_until([&] {
    while (true) {
      ctx.r4 = static_cast<int32_t>(V_EVENT);
      fn_poll_event(rdram.data(), &ctx);
      if (static_cast<int32_t>(ctx.r2) == 0)
        break;
      int32_t etype = static_cast<int32_t>(ra::abi::read_mips_u32(
          rdram.data(), V_EVENT + offsetof(RaUiEvent, type)));
      uint32_t eid = ra::abi::read_mips_u32(rdram.data(),
                                            V_EVENT + offsetof(RaUiEvent, id));
      if (etype == RA_EVT_ACHIEVEMENT_UNLOCKED && eid == 9001) {
        saw_unlock_9001 = true;
      }
      if (etype == RA_EVT_ACHIEVEMENT_UNLOCKED && eid == 9004) {
        saw_unlock_9004 = true;
      }
    }
    return saw_unlock_9001 && saw_unlock_9004 && server.award_requests() == 2;
  }));

  // Verify Rich Presence updated with 1 Jiggy
  for (int f = 0; f < 65; ++f) {
    ctx.r4 = 0;
    fn_tick(rdram.data(), &ctx);
  }
  ctx.r4 = static_cast<int32_t>(V_STATUS);
  fn_get_status(rdram.data(), &ctx);
  std::string rp = ra::abi::read_mips_string(
      rdram.data(), V_STATUS + offsetof(RaStatusSnapshot, rich_presence));
  TEST_CHECK(rp == "Spiral Mountain (1 Jiggies)");

  // Verify filtering (Unlocked == 2, Missable == 1, Progression == 1)
  ctx.r4 = RA_FILTER_UNLOCKED;
  fn_get_ach_count(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 2);

  ctx.r4 = RA_FILTER_MISSABLE;
  fn_get_ach_count(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);

  ctx.r4 = RA_FILTER_UNLOCKED;
  ctx.r5 = 0;
  ctx.r6 = static_cast<int32_t>(V_ACH);
  fn_get_ach(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(ra::abi::read_mips_string(
                 rdram.data(), V_ACH + offsetof(RaAchievementEntry, title)) ==
             "First Jiggy");

  // Verify 64x64 RGBA32 badge download & MIPS byte-swapped transfer
  write_test_mips_str(rdram.data(), V_KEY, "a_90001");
  TEST_CHECK(wait_until([&] {
    ctx.r4 = static_cast<int32_t>(V_KEY);
    ctx.r5 = static_cast<int32_t>(V_RGBA);
    fn_fetch_badge(rdram.data(), &ctx);
    return static_cast<int32_t>(ctx.r2) == RA_BADGE_FETCH_READY;
  }));
  // Check gold pixel R,G,B,A via MIPS MEM_B order (phys ^ 3)
  uint32_t rgba_phys = V_RGBA - 0x80000000u;
  TEST_CHECK(rdram[(rgba_phys + 0) ^ 3u] == 244);
  TEST_CHECK(rdram[(rgba_phys + 1) ^ 3u] == 196);
  TEST_CHECK(rdram[(rgba_phys + 2) ^ 3u] == 48);
  TEST_CHECK(rdram[(rgba_phys + 3) ^ 3u] == 255);
  TEST_CHECK(server.badge_requests() >= 1);

  // Test token-based auto-login after restart
  ctx.r4 = 0;
  fn_shutdown(rdram.data(), &ctx);
  ctx.r4 = static_cast<int32_t>(V_DIR);
  fn_init(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  fn_has_session(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);

  write_test_mips_str(rdram.data(), V_USER, "");
  ctx.r4 = static_cast<int32_t>(V_USER);
  fn_auto_login(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 1);
  TEST_CHECK(wait_until([&] {
    ctx.r4 = static_cast<int32_t>(V_STATUS);
    fn_get_status(rdram.data(), &ctx);
    return read_status_field_i32(offsetof(RaStatusSnapshot, logged_in)) == 1 &&
           read_status_field_i32(offsetof(RaStatusSnapshot, game_loaded)) == 1;
  }));

  // Logout clears saved session
  fn_logout(rdram.data(), &ctx);
  fn_has_session(rdram.data(), &ctx);
  TEST_CHECK(static_cast<int32_t>(ctx.r2) == 0);
  fn_shutdown(rdram.data(), &ctx);

  // Final compliance assertions on mock server traffic:
  TEST_CHECK(server.total_requests() >= 6);
  TEST_CHECK(server.invalid_ua_count() == 0);
  TEST_CHECK(server.hardcore_flag_count() == 0);

  server.stop();
#if defined(_WIN32)
  FreeLibrary(mod);
#else
  dlclose(mod);
#endif
  std::filesystem::remove_all(tmp_dir, ec);

  std::printf("[PASS] End-to-end Casual Mode flow, User-Agent (%d reqs), RDRAM "
              "eval, and badges verified.\n",
              server.total_requests());
}

void test_badge_async_disk_and_generation_guard() {
  std::printf("[TEST] Async disk badge cache & generation guard...\n");
  std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / "banjo_ra_badge_async_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  const auto png = make_test_png_4x4();
  {
    std::ofstream out(tmp_dir / "a_90001.img", std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(png.data()),
              static_cast<std::streamsize>(png.size()));
  }

  ra::net::HttpClient http;
  http.start("BanjoRecompRA/" RA_MOD_VERSION_STR " (Test) rcheevos/12.5.0");

  ra::media::BadgeCache cache;
  cache.configure(tmp_dir, &http);

  // Request with an unreachable URL: must resolve asynchronously from disk with 0 HTTP.
  cache.request_badge("a_90001", "http://127.0.0.1:1/unreachable.png");

  std::array<uint8_t, RA_BADGE_RGBA_BYTES> rgba{};
  RaBadgeFetchResult res = RA_BADGE_FETCH_PENDING;
  auto start = std::chrono::steady_clock::now();
  while (std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
             .count() < 3000) {
    res = cache.try_copy_rgba32("a_90001", rgba.data());
    if (res != RA_BADGE_FETCH_PENDING) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  TEST_CHECK(res == RA_BADGE_FETCH_READY);
  TEST_CHECK(rgba[0] == 244 && rgba[1] == 196 && rgba[2] == 48 &&
             rgba[3] == 255);

  // Clear memory and request again from disk to confirm generation bump works.
  cache.clear_memory();
  TEST_CHECK(cache.try_copy_rgba32("a_90001", rgba.data()) ==
             RA_BADGE_FETCH_FAILED);
  cache.request_badge("a_90001", "http://127.0.0.1:1/unreachable.png");
  start = std::chrono::steady_clock::now();
  while (std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
             .count() < 3000) {
    res = cache.try_copy_rgba32("a_90001", rgba.data());
    if (res != RA_BADGE_FETCH_PENDING) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  TEST_CHECK(res == RA_BADGE_FETCH_READY);

  // Generation guard: clearing memory immediately after a request must drop stale entry.
  cache.request_badge("a_missing", "http://127.0.0.1:1/missing.png");
  cache.clear_memory();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  TEST_CHECK(cache.try_copy_rgba32("a_missing", rgba.data()) ==
             RA_BADGE_FETCH_FAILED);

  http.stop();
  std::filesystem::remove_all(tmp_dir, ec);
  std::printf("[PASS] Async disk badge cache & generation guard verified.\n");
}

void test_filtered_cache_summary_and_http_reuse() {
  std::printf("[TEST] Filtered achievement cache, summary cache, & HTTP handle reuse...\n");
  MockRaHttpServer server;
  TEST_CHECK(server.start());
  std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / "banjo_ra_cache_reuse_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  std::vector<uint8_t> rdram(32u * 1024u * 1024u, 0);
  ra::RaEngine engine;
  TEST_CHECK(engine.init(tmp_dir, server.base_url(), server.base_url()));
  engine.set_options(false, false, false, true);

  auto wait_until = [&](auto pred, bool paused = false, int timeout_ms = 5000) -> bool {
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
               .count() < timeout_ms) {
      engine.tick(rdram.data(), paused);
      if (pred()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };

  engine.login_with_password("BanjoTester", "Pass123");
  TEST_CHECK(wait_until([&] {
    auto st = engine.get_status();
    return st.logged_in == 1 && st.game_loaded == 1;
  }));

  auto st0 = engine.get_status();
  TEST_CHECK(st0.num_core == 4 && st0.num_unlocked == 0);
  TEST_CHECK(st0.points_core == 55 && st0.points_unlocked == 0);

  // Repeated queries while paused hit the filtered list cache cleanly.
  for (int pass = 0; pass < 3; ++pass) {
    engine.tick(rdram.data(), true);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_ALL) == 4);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_LOCKED) == 4);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_UNLOCKED) == 0);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_ACTIVE) == 4);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_MISSABLE) == 1);
    TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_PROGRESSION) == 1);
    TEST_CHECK(engine.get_filtered_achievement_count(-1) == 4);
    TEST_CHECK(engine.get_filtered_achievement_count(99) == 4);
    RaAchievementEntry e{};
    TEST_CHECK(engine.get_filtered_achievement(RA_FILTER_ALL, 0, e));
    TEST_CHECK(e.id == 9001 && e.unlocked == 0);
  }

  // Baseline + trigger achievement 9001 (10 pts) -> invalidates filtered & summary caches.
  for (int f = 0; f < 2; ++f) {
    engine.tick(rdram.data(), false);
  }
  rdram[0x000100u] = 1;
  TEST_CHECK(wait_until([&] {
    return server.award_requests() == 1 && engine.get_status().num_unlocked == 1;
  }));

  auto st1 = engine.get_status();
  TEST_CHECK(st1.num_unlocked == 1 && st1.points_unlocked == 10);
  TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_UNLOCKED) == 1);
  TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_LOCKED) == 3);
  TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_ACTIVE) == 3);
  TEST_CHECK(engine.get_filtered_achievement_count(RA_FILTER_ALL) == 4);
  RaAchievementEntry unlocked_entry{};
  TEST_CHECK(engine.get_filtered_achievement(RA_FILTER_UNLOCKED, 0, unlocked_entry));
  TEST_CHECK(unlocked_entry.id == 9001 && unlocked_entry.unlocked == 1);

  // Logout resets summary, then re-login reuses the same HTTP worker sessions.
  engine.logout();
  auto st_out = engine.get_status();
  TEST_CHECK(st_out.logged_in == 0 && st_out.num_unlocked == 0 &&
             st_out.points_unlocked == 0);

  engine.login_with_password("BanjoTester", "Pass123");
  TEST_CHECK(wait_until([&] {
    auto st = engine.get_status();
    return st.logged_in == 1 && st.game_loaded == 1;
  }));

  TEST_CHECK(server.invalid_ua_count() == 0);
  TEST_CHECK(server.hardcore_flag_count() == 0);

  engine.shutdown();
  server.stop();
  std::filesystem::remove_all(tmp_dir, ec);
  std::printf("[PASS] Filtered cache, summary cache, & HTTP handle reuse verified.\n");
}

} // namespace

int main() {
  test_abi_and_dlopen();
  test_mips_memory_and_casual_guards();
  test_end_to_end_via_recomp_abi();
  test_badge_async_disk_and_generation_guard();
  test_filtered_cache_summary_and_http_reuse();
  std::printf("\nALL RETROACHIEVEMENTS EXTLIB TESTS PASSED!\n");
  return 0;
}
