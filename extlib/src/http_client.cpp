#include "http_client.hpp"

#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif

namespace ra::net {

namespace {

#if defined(_WIN32)
std::wstring utf8_to_wide(const std::string &s) {
  if (s.empty()) {
    return {};
  }
  int len = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                static_cast<int>(s.size()), nullptr, 0);
  if (len <= 0) {
    return {};
  }
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), len);
  return out;
}
#else
struct CurlGlobalInit {
  CurlGlobalInit() { curl_global_init(CURL_GLOBAL_DEFAULT); }
  ~CurlGlobalInit() { curl_global_cleanup(); }
};

size_t curl_write_cb(void *contents, size_t size, size_t nmemb, void *userp) {
  size_t total = size * nmemb;
  auto *buf = static_cast<std::string *>(userp);
  buf->append(static_cast<const char *>(contents), total);
  return total;
}
#endif

#if defined(_WIN32)
class WorkerHttpSession {
public:
  WorkerHttpSession() = default;
  ~WorkerHttpSession() { close_session(); }

  WorkerHttpSession(const WorkerHttpSession &) = delete;
  WorkerHttpSession &operator=(const WorkerHttpSession &) = delete;

  HttpResponse perform(const std::string &url, const std::string &post_data,
                       const std::string &content_type,
                       const std::string &user_agent) {
    HttpResponse out;
    std::wstring wurl = utf8_to_wide(url);
    std::wstring wua = utf8_to_wide(user_agent);
    if (wua.empty()) {
      wua = L"BanjoRecompRA/0.3.0";
    }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host_buf[256] = {};
    wchar_t path_buf[2048] = {};
    uc.lpszHostName = host_buf;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path_buf;
    uc.dwUrlPathLength = 2048;

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0,
                         &uc)) {
      out.status_code = -1;
      return out;
    }

    if (!session_ || session_ua_ != wua) {
      close_session();
      session_ = WinHttpOpen(wua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
      if (!session_) {
        out.status_code = -2;
        return out;
      }
      WinHttpSetTimeouts(session_, 10000, 10000, 15000, 20000);
      session_ua_ = wua;
    }

    HINTERNET hConnect = WinHttpConnect(session_, host_buf, uc.nPort, 0);
    if (!hConnect) {
      out.status_code = -2;
      return out;
    }

    const bool is_post = !post_data.empty();
    const wchar_t *verb = is_post ? L"POST" : L"GET";
    DWORD flags =
        (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, verb, path_buf, nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
      WinHttpCloseHandle(hConnect);
      out.status_code = -2;
      return out;
    }

    std::wstring headers;
    if (is_post && !content_type.empty()) {
      headers = L"Content-Type: " + utf8_to_wide(content_type) + L"\r\n";
    }

    BOOL sent = WinHttpSendRequest(
        hRequest,
        headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
        headers.empty() ? 0 : static_cast<DWORD>(headers.size()),
        is_post ? const_cast<char *>(post_data.data())
                : WINHTTP_NO_REQUEST_DATA,
        is_post ? static_cast<DWORD>(post_data.size()) : 0,
        is_post ? static_cast<DWORD>(post_data.size()) : 0, 0);

    if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      out.status_code = -2;
      return out;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    WinHttpQueryHeaders(hRequest,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status_code,
                        &status_size, WINHTTP_NO_HEADER_INDEX);
    out.status_code = static_cast<int>(status_code);

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
      std::string chunk(avail, '\0');
      DWORD read_bytes = 0;
      if (!WinHttpReadData(hRequest, chunk.data(), avail, &read_bytes)) {
        break;
      }
      out.body.append(chunk.data(), read_bytes);
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    return out;
  }

private:
  void close_session() {
    if (session_) {
      WinHttpCloseHandle(session_);
      session_ = nullptr;
    }
    session_ua_.clear();
  }

  HINTERNET session_ = nullptr;
  std::wstring session_ua_;
};
#else
class WorkerHttpSession {
public:
  WorkerHttpSession() : curl_(curl_easy_init()) {}
  ~WorkerHttpSession() {
    if (curl_) {
      curl_easy_cleanup(curl_);
      curl_ = nullptr;
    }
  }

  WorkerHttpSession(const WorkerHttpSession &) = delete;
  WorkerHttpSession &operator=(const WorkerHttpSession &) = delete;

  HttpResponse perform(const std::string &url, const std::string &post_data,
                       const std::string &content_type,
                       const std::string &user_agent) {
    HttpResponse out;
    if (!curl_) {
      curl_ = curl_easy_init();
      if (!curl_) {
        out.status_code = -1;
        return out;
      }
    }

    curl_easy_reset(curl_);
    struct curl_slist *header_list = nullptr;
    curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl_, CURLOPT_USERAGENT, user_agent.c_str());
    curl_easy_setopt(curl_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl_, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &out.body);

    if (!post_data.empty()) {
      curl_easy_setopt(curl_, CURLOPT_POST, 1L);
      curl_easy_setopt(curl_, CURLOPT_POSTFIELDS, post_data.c_str());
      curl_easy_setopt(curl_, CURLOPT_POSTFIELDSIZE,
                       static_cast<long>(post_data.size()));
      if (!content_type.empty()) {
        std::string ct = "Content-Type: " + content_type;
        header_list = curl_slist_append(header_list, ct.c_str());
        curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, header_list);
      }
    }

    CURLcode res = curl_easy_perform(curl_);
    if (res != CURLE_OK) {
      out.status_code = -2; // Retryable network error
    } else {
      long http_code = 0;
      curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &http_code);
      out.status_code = static_cast<int>(http_code);
    }

    if (header_list) {
      curl_slist_free_all(header_list);
    }
    return out;
  }

private:
  CURL *curl_ = nullptr;
};
#endif

} // namespace

HttpClient::HttpClient() = default;

HttpClient::~HttpClient() { stop(); }

void HttpClient::start(std::string user_agent) {
#if !defined(_WIN32)
  static CurlGlobalInit s_curl_init;
#endif
  {
    std::lock_guard<std::mutex> lk(ua_mutex_);
    user_agent_ = std::move(user_agent);
  }
  std::lock_guard<std::mutex> lk(req_mutex_);
  if (running_) {
    return;
  }
  stopping_ = false;
  running_ = true;
  workers_.reserve(3);
  for (int i = 0; i < 3; ++i) {
    workers_.emplace_back(&HttpClient::worker_loop, this);
  }
}

void HttpClient::stop() {
  {
    std::lock_guard<std::mutex> lk(req_mutex_);
    if (!running_) {
      return;
    }
    stopping_ = true;
    req_queue_.clear();
  }
  req_cv_.notify_all();
  for (auto &t : workers_) {
    if (t.joinable()) {
      t.join();
    }
  }
  workers_.clear();
  {
    std::lock_guard<std::mutex> lk(req_mutex_);
    running_ = false;
  }
  {
    std::lock_guard<std::mutex> lk(done_mutex_);
    done_queue_.clear();
  }
}

void HttpClient::set_user_agent(std::string user_agent) {
  std::lock_guard<std::mutex> lk(ua_mutex_);
  user_agent_ = std::move(user_agent);
}

std::string HttpClient::get_user_agent() const {
  std::lock_guard<std::mutex> lk(ua_mutex_);
  return user_agent_;
}

void HttpClient::enqueue(std::string url, std::string post_data,
                         std::string content_type, HttpCallback callback) {
  {
    std::lock_guard<std::mutex> lk(req_mutex_);
    if (!running_ || stopping_) {
      return;
    }
    req_queue_.push_back(PendingRequest{std::move(url),
                                        std::move(post_data),
                                        std::move(content_type),
                                        std::move(callback),
                                        {}});
  }
  req_cv_.notify_one();
}

void HttpClient::enqueue_worker_task(WorkerTask task) {
  if (!task) {
    return;
  }
  {
    std::lock_guard<std::mutex> lk(req_mutex_);
    if (!running_ || stopping_) {
      return;
    }
    PendingRequest req;
    req.task = std::move(task);
    req_queue_.push_back(std::move(req));
  }
  req_cv_.notify_one();
}

void HttpClient::enqueue_local(HttpResponse response, HttpCallback callback) {
  {
    std::lock_guard<std::mutex> lk(req_mutex_);
    if (!running_ || stopping_) {
      return;
    }
  }
  {
    std::lock_guard<std::mutex> lk(done_mutex_);
    done_queue_.push_back(
        CompletedRequest{std::move(response), std::move(callback)});
  }
}

void HttpClient::drain_completions() {
  std::deque<CompletedRequest> local;
  {
    std::lock_guard<std::mutex> lk(done_mutex_);
    if (done_queue_.empty()) {
      return;
    }
    local.swap(done_queue_);
  }
  for (auto &item : local) {
    if (item.callback) {
      item.callback(item.response);
    }
  }
}

void HttpClient::worker_loop() {
  WorkerHttpSession session;
  WorkerFetchFn fetch_fn = [this, &session](const std::string &url,
                                            const std::string &post_data,
                                            const std::string &content_type) {
    return session.perform(url, post_data, content_type, get_user_agent());
  };

  while (true) {
    PendingRequest req;
    {
      std::unique_lock<std::mutex> lk(req_mutex_);
      req_cv_.wait(lk, [this] { return stopping_ || !req_queue_.empty(); });
      if (stopping_) {
        return;
      }
      req = std::move(req_queue_.front());
      req_queue_.pop_front();
    }

    if (req.task) {
      req.task(fetch_fn);
      continue;
    }

    std::string ua = get_user_agent();
    HttpResponse resp =
        session.perform(req.url, req.post_data, req.content_type, ua);

    {
      std::lock_guard<std::mutex> lk(done_mutex_);
      done_queue_.push_back(
          CompletedRequest{std::move(resp), std::move(req.callback)});
    }
  }
}

HttpResponse HttpClient::perform_sync(const std::string &url,
                                      const std::string &post_data,
                                      const std::string &content_type,
                                      const std::string &user_agent) {
  WorkerHttpSession session;
  return session.perform(url, post_data, content_type, user_agent);
}

} // namespace ra::net
