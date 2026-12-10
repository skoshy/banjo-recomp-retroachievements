#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ra::net {

struct HttpResponse {
    int status_code = 0; // < 0 for transport/client error
    std::string body;
};

using HttpCallback = std::function<void(const HttpResponse&)>;
using WorkerFetchFn = std::function<HttpResponse(
    const std::string& url,
    const std::string& post_data,
    const std::string& content_type)>;
using WorkerTask = std::function<void(const WorkerFetchFn&)>;

class HttpClient {
public:
    HttpClient();
    ~HttpClient();

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    void start(std::string user_agent);
    void stop();

    void set_user_agent(std::string user_agent);
    std::string get_user_agent() const;

    void enqueue(std::string url,
                 std::string post_data,
                 std::string content_type,
                 HttpCallback callback);

    // Delivers a locally synthesized/cached response asynchronously during drain_completions().
    void enqueue_local(HttpResponse response, HttpCallback callback);

    // Executes a task directly on an HTTP worker thread with a reusable fetch session.
    void enqueue_worker_task(WorkerTask task);

    // Executes completed HTTP callbacks on the caller (game) thread.
    void drain_completions();

    // Synchronous helper exposed for unit testing / direct execution on worker.
    static HttpResponse perform_sync(const std::string& url,
                                     const std::string& post_data,
                                     const std::string& content_type,
                                     const std::string& user_agent);

private:
    struct PendingRequest {
        std::string url;
        std::string post_data;
        std::string content_type;
        HttpCallback callback;
        WorkerTask task;
    };

    struct CompletedRequest {
        HttpResponse response;
        HttpCallback callback;
    };

    void worker_loop();

    mutable std::mutex ua_mutex_;
    std::string user_agent_;

    std::mutex req_mutex_;
    std::condition_variable req_cv_;
    std::deque<PendingRequest> req_queue_;
    bool stopping_ = false;
    bool running_ = false;

    std::mutex done_mutex_;
    std::deque<CompletedRequest> done_queue_;

    std::vector<std::thread> workers_;
};

} // namespace ra::net
