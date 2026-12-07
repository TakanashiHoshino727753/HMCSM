#include "core/http.h"

#include <curl/curl.h>

#include <cstdio>
#include <memory>
#include <mutex>

#include "core/common.h"

namespace hmcsm {
namespace {

std::once_flag g_curl_init;
std::string g_curl_init_error;

void ensure_curl_initialized() {
  std::call_once(g_curl_init, [] {
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
      g_curl_init_error = "failed to initialize libcurl";
    }
  });
  if (!g_curl_init_error.empty()) {
    throw Error(kErrNetwork, g_curl_init_error);
  }
}

size_t write_to_string(char* data, size_t size, size_t count, void* user_data) {
  auto* body = static_cast<std::string*>(user_data);
  body->append(data, size * count);
  return size * count;
}

size_t write_to_file(char* data, size_t size, size_t count, void* user_data) {
  auto* file = static_cast<std::FILE*>(user_data);
  return std::fwrite(data, size, count, file);
}

struct ProgressState {
  const std::function<bool(int64_t, int64_t)>* callback = nullptr;
  bool aborted = false;
};

int xferinfo_trampoline(void* user_data, curl_off_t dltotal, curl_off_t dlnow,
                        curl_off_t, curl_off_t) {
  auto* state = static_cast<ProgressState*>(user_data);
  if (state->callback != nullptr && *state->callback != nullptr) {
    if (!(*state->callback)(static_cast<int64_t>(dlnow),
                            static_cast<int64_t>(dltotal))) {
      state->aborted = true;
      return 1;
    }
  }
  return 0;
}

std::string curl_error_message(CURLcode code) {
  return std::string("http request failed: ") + curl_easy_strerror(code);
}

struct EasyDeleter {
  void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
};

void apply_common_options(CURL* handle, const std::string& url,
                          int timeout_seconds) {
  curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
  curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 10L);
  curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(handle, CURLOPT_USERAGENT, "HMCSM/0.1");
  curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");
  if (timeout_seconds > 0) {
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, static_cast<long>(timeout_seconds));
  }
}

}  // namespace

HttpResponse HttpClient::get(const std::string& url,
                             const std::vector<std::string>& headers,
                             int timeout_seconds) {
  HttpResponse response = request("GET", url, {}, headers, timeout_seconds);
  if (response.status >= 400) {
    throw Error(kErrNetwork, "http status " + std::to_string(response.status) +
                                 " for " + url);
  }
  return response;
}

HttpResponse HttpClient::request(const std::string& method,
                                 const std::string& url,
                                 const std::string& body,
                                 const std::vector<std::string>& headers,
                                 int timeout_seconds) {
  ensure_curl_initialized();
  std::unique_ptr<CURL, EasyDeleter> handle(curl_easy_init());
  if (!handle) throw Error(kErrNetwork, "failed to create curl handle");

  HttpResponse response;
  struct curl_slist* header_list = nullptr;
  for (const auto& header : headers) {
    header_list = curl_slist_append(header_list, header.c_str());
  }
  if (header_list != nullptr) {
    curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, header_list);
  }

  apply_common_options(handle.get(), url, timeout_seconds);
  curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, write_to_string);
  curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &response.body);
  curl_easy_setopt(handle.get(), CURLOPT_FAILONERROR, 0L);
  if (method != "GET") {
    curl_easy_setopt(handle.get(), CURLOPT_CUSTOMREQUEST, method.c_str());
  }
  if (!body.empty()) {
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(body.size()));
  }

  const CURLcode code = curl_easy_perform(handle.get());
  if (header_list != nullptr) curl_slist_free_all(header_list);
  if (code != CURLE_OK) throw Error(kErrNetwork, curl_error_message(code));

  curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &response.status);
  char* effective = nullptr;
  curl_easy_getinfo(handle.get(), CURLINFO_EFFECTIVE_URL, &effective);
  if (effective != nullptr) response.effective_url = effective;
  return response;
}

void HttpClient::download(
    const std::string& url, const std::string& file_path,
    const std::function<bool(int64_t, int64_t)>& on_progress,
    int timeout_seconds) {
  ensure_curl_initialized();
  std::unique_ptr<CURL, EasyDeleter> handle(curl_easy_init());
  if (!handle) throw Error(kErrNetwork, "failed to create curl handle");

  std::FILE* file = std::fopen(file_path.c_str(), "wb");
  if (file == nullptr) {
    throw Error(kErrStorage, "failed to open download file: " + file_path);
  }

  ProgressState progress;
  progress.callback = &on_progress;

  apply_common_options(handle.get(), url, timeout_seconds);
  curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, write_to_file);
  curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, file);
  curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION, xferinfo_trampoline);
  curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, &progress);

  const CURLcode code = curl_easy_perform(handle.get());
  const bool write_failed = std::ferror(file) != 0;
  std::fclose(file);

  if (progress.aborted) {
    throw Canceled();
  }
  if (code != CURLE_OK) {
    throw Error(kErrNetwork, curl_error_message(code));
  }
  if (write_failed) {
    throw Error(kErrStorage, "failed to write download file: " + file_path);
  }

  long status = 0;
  curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
  if (status >= 400) {
    throw Error(kErrNetwork, "http status " + std::to_string(status) + " for " +
                                 url);
  }
}

}  // namespace hmcsm
