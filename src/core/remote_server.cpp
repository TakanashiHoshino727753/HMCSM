#include "core/remote_server.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/kernel.h"
#include "core/tls_manager.h"
#include "hmcsm/version.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

constexpr size_t kMaxRequestBytes = 64 * 1024;
constexpr size_t kMaxBodyBytes = 4 * 1024 * 1024;
constexpr int kMaxConnections = 32;

std::string lower_copy(const std::string& text) {
  std::string out = text;
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return out;
}

std::string trim_copy(const std::string& text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

bool starts_with(const std::string& text, const std::string& prefix) {
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

bool constant_time_equal(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    diff = static_cast<unsigned char>(diff |
                                      (static_cast<unsigned char>(a[i]) ^
                                       static_cast<unsigned char>(b[i])));
  }
  return diff == 0;
}

std::string percent_decode(const std::string& text, bool plus_as_space) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch == '%' && i + 2 < text.size()) {
      const auto hex = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
      };
      const int high = hex(text[i + 1]);
      const int low = hex(text[i + 2]);
      if (high >= 0 && low >= 0) {
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    out.push_back(plus_as_space && ch == '+' ? ' ' : ch);
  }
  return out;
}

std::vector<std::string> split_path(const std::string& path) {
  std::vector<std::string> segments;
  size_t pos = 0;
  while (pos < path.size()) {
    while (pos < path.size() && path[pos] == '/') ++pos;
    if (pos >= path.size()) break;
    const auto next = path.find('/', pos);
    std::string segment =
        path.substr(pos, next == std::string::npos ? std::string::npos
                                                   : next - pos);
    segments.push_back(percent_decode(segment, false));
    pos = next == std::string::npos ? path.size() : next + 1;
  }
  return segments;
}

std::map<std::string, std::string> parse_query(const std::string& query) {
  std::map<std::string, std::string> out;
  size_t pos = 0;
  while (pos <= query.size()) {
    const auto amp = query.find('&', pos);
    const std::string pair =
        query.substr(pos, amp == std::string::npos ? std::string::npos
                                                   : amp - pos);
    if (!pair.empty()) {
      const auto eq = pair.find('=');
      const std::string key =
          percent_decode(pair.substr(0, eq), true);
      const std::string value =
          eq == std::string::npos
              ? std::string()
              : percent_decode(pair.substr(eq + 1), true);
      out[key] = value;
    }
    pos = amp == std::string::npos ? query.size() + 1 : amp + 1;
  }
  return out;
}

long query_int(const std::map<std::string, std::string>& query,
               const std::string& key, long def) {
  const auto found = query.find(key);
  if (found == query.end() || found->second.empty()) return def;
  try {
    return std::stol(found->second);
  } catch (const std::exception&) {
    return def;
  }
}

const char* status_text(int status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "OK";
  }
}

int http_status_for_error(int code) {
  switch (code) {
    case kErrInvalidArgument: return 400;
    case kErrNotFound: return 404;
    case kErrConflict: return 409;
    case kErrProcess: return 500;
    case kErrStorage: return 500;
    case kErrNetwork: return 502;
    default: return 500;
  }
}

void send_all(Channel& ch, const std::string& data) { ch.write_all(data); }

void send_plain(int fd, const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
    const ssize_t written =
        send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (written <= 0) {
      if (errno == EINTR) continue;
      return;
    }
    sent += static_cast<size_t>(written);
  }
}

bool read_request(Channel& ch, std::string* method, std::string* target,
                  std::map<std::string, std::string>* headers,
                  std::string* body, int* error_status) {
  std::string data;
  char buffer[4096];
  size_t header_end = std::string::npos;
  while (header_end == std::string::npos) {
    if (data.size() > kMaxRequestBytes) {
      *error_status = 413;
      return false;
    }
    const ssize_t received = ch.read(buffer, sizeof(buffer));
    if (received <= 0) return false;
    data.append(buffer, static_cast<size_t>(received));
    header_end = data.find("\r\n\r\n");
  }
  if (header_end > kMaxRequestBytes) {
    *error_status = 413;
    return false;
  }
  const std::string head = data.substr(0, header_end);
  std::istringstream stream(head);
  std::string version;
  std::getline(stream, *method, ' ');
  std::getline(stream, *target, ' ');
  std::getline(stream, version);
  while (version.size() > 0 && (version.back() == '\r' || version.back() == '\n')) {
    version.pop_back();
  }
  if (method->empty() || target->empty()) return false;

  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    (*headers)[lower_copy(trim_copy(line.substr(0, colon)))] =
        trim_copy(line.substr(colon + 1));
  }

  size_t body_length = 0;
  const auto length = headers->find("content-length");
  if (length != headers->end()) {
    try {
      const long value = std::stol(length->second);
      if (value < 0) return false;
      body_length = static_cast<size_t>(value);
    } catch (const std::exception&) {
      return false;
    }
  }
  if (body_length > kMaxBodyBytes) {
    *error_status = 413;
    return false;
  }
  const size_t body_start = header_end + 4;
  while (data.size() - body_start < body_length) {
    const ssize_t received = ch.read(buffer, sizeof(buffer));
    if (received <= 0) return false;
    data.append(buffer, static_cast<size_t>(received));
  }
  *body = data.substr(body_start, body_length);
  return true;
}

std::string content_type_for(const fs::path& path) {
  const std::string ext = lower_copy(path.extension().string());
  if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
  if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
  if (ext == ".css") return "text/css; charset=utf-8";
  if (ext == ".json") return "application/json; charset=utf-8";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".ico") return "image/x-icon";
  if (ext == ".woff2") return "font/woff2";
  if (ext == ".map") return "application/json; charset=utf-8";
  if (ext == ".txt" || ext == ".md") return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

json::Value parse_body(const std::string& body) {
  if (trim_copy(body).empty()) return json::Value::object();
  const json::Value value = json::Value::parse(body);
  if (!value.is_object()) {
    throw_error(kErrInvalidArgument, "request body must be a JSON object");
  }
  return value;
}

}  // namespace

RemoteServer::RemoteServer(Kernel& kernel, RemoteOptions options)
    : kernel_(kernel), options_(std::move(options)) {}

RemoteServer::~RemoteServer() { stop(); }

std::string RemoteServer::resolve_token() {
  std::string stored_token;
  const fs::path config_path = fs::path(options_.data_dir) / "remote.json";
  std::error_code ec;
  if (!options_.data_dir.empty() && fs::exists(config_path, ec) && !ec) {
    try {
      const json::Value value =
          json::Value::parse(read_file_contents(config_path.string()));
      stored_token = value.get_string("token");
    } catch (const std::exception& error) {
      kernel_.logger().log(LogLevel::Warn, "remote",
                           "failed to read remote config; regenerating", [&] {
                             json::Value fields = json::Value::object();
                             fields.set("error", json::Value(error.what()));
                             return fields;
                           }());
    }
  }
  if (options_.token.empty()) options_.token = stored_token;
  if (options_.token.empty()) options_.token = generate_id("tok");

  if (!options_.data_dir.empty()) {
    json::Value config = json::Value::object();
    config.set("listen", json::Value(options_.listen));
    config.set("token", json::Value(options_.token));
    config.set("updated_at", json::Value(now_ms()));
    try {
      write_file_atomic(config_path.string(), config.dump());
      chmod(config_path.string().c_str(), S_IRUSR | S_IWUSR);
    } catch (const std::exception& error) {
      kernel_.logger().log(LogLevel::Warn, "remote",
                           "failed to persist remote config", [&] {
                             json::Value fields = json::Value::object();
                             fields.set("error", json::Value(error.what()));
                             return fields;
                           }());
    }
  }
  return options_.token;
}

json::Value RemoteServer::start() {
  if (running_.load()) {
    json::Value value = status();
    value.set("token", json::Value(token_));
    return value;
  }
  if (options_.listen.empty()) options_.listen = "127.0.0.1:8765";
  token_ = resolve_token();

  if (options_.tls) {
    if (options_.cert_path.empty() || options_.key_path.empty()) {
      throw_error(kErrInvalidArgument, "tls requires cert_path and key_path");
    }
    ssl_ctx_ = TlsManager::make_server_ctx(
        TlsCertPaths{options_.cert_path, options_.key_path});
  }

  const auto colon = options_.listen.find_last_of(':');
  if (colon == std::string::npos) {
    throw_error(kErrInvalidArgument, "listen address must be host:port");
  }
  const std::string host = options_.listen.substr(0, colon);
  int port = 0;
  try {
    port = std::stoi(options_.listen.substr(colon + 1));
  } catch (const std::exception&) {
    throw_error(kErrInvalidArgument, "invalid listen port");
  }

  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  struct addrinfo* result = nullptr;
  const std::string port_text = std::to_string(port);
  const int rc = getaddrinfo(host.empty() ? nullptr : host.c_str(),
                             port_text.c_str(), &hints, &result);
  if (rc != 0) {
    throw Error(kErrNetwork,
                "failed to resolve listen address: " + std::string(gai_strerror(rc)));
  }

  int fd = -1;
  for (auto* candidate = result; candidate != nullptr;
       candidate = candidate->ai_next) {
    fd = socket(candidate->ai_family, candidate->ai_socktype,
                candidate->ai_protocol);
    if (fd < 0) continue;
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    if (bind(fd, candidate->ai_addr, candidate->ai_addrlen) == 0 &&
        listen(fd, 64) == 0) {
      break;
    }
    close(fd);
    fd = -1;
  }
  freeaddrinfo(result);
  if (fd < 0) {
    throw Error(kErrNetwork,
                "failed to bind remote API at " + options_.listen +
                    ": " + std::strerror(errno));
  }

  struct sockaddr_storage address {};
  socklen_t address_length = sizeof(address);
  if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&address),
                  &address_length) == 0) {
    if (address.ss_family == AF_INET) {
      port = ntohs(reinterpret_cast<struct sockaddr_in*>(&address)->sin_port);
    } else if (address.ss_family == AF_INET6) {
      port = ntohs(reinterpret_cast<struct sockaddr_in6*>(&address)->sin6_port);
    }
  }
  port_ = port;
  listen_fd_ = fd;
  bound_listen_ = (host.empty() ? std::string("127.0.0.1") : host) + ":" +
                  std::to_string(port);
  event_sub_ = kernel_.events().subscribe(
      [this](const Event& event) { broadcast_event(event); });
  stopping_.store(false);
  running_.store(true);
  accept_thread_ = std::thread([this] { accept_loop(); });

  if (!options_.data_dir.empty()) {
    json::Value config = json::Value::object();
    config.set("listen", json::Value(bound_listen_));
    config.set("token", json::Value(token_));
    config.set("tls", json::Value(options_.tls));
    config.set("updated_at", json::Value(now_ms()));
    try {
      const fs::path path = fs::path(options_.data_dir) / "remote.json";
      write_file_atomic(path.string(), config.dump());
      chmod(path.string().c_str(), S_IRUSR | S_IWUSR);
    } catch (const std::exception&) {
    }
  }

  json::Value value = json::Value::object();
  value.set("listen", json::Value(bound_listen_));
  value.set("port", json::Value(port));
  value.set("token", json::Value(token_));
  value.set("webui_dir", json::Value(options_.webui_dir));
  value.set("static", json::Value(options_.serve_static));
  value.set("tls", json::Value(options_.tls));
  kernel_.logger().log(LogLevel::Info, "remote", "remote API listening", [&] {
    json::Value fields = json::Value::object();
    fields.set("listen", json::Value(bound_listen_));
    return fields;
  }());
  return value;
}

void RemoteServer::stop() {
  if (event_sub_ != 0) {
    kernel_.events().unsubscribe(event_sub_);
    event_sub_ = 0;
  }
  if (!running_.exchange(false) && listen_fd_ < 0) return;
  stopping_.store(true);
  if (listen_fd_ >= 0) {
    shutdown(listen_fd_, SHUT_RDWR);
    close(listen_fd_);
    listen_fd_ = -1;
  }
  {
    std::lock_guard<std::mutex> lock(fds_mu_);
    for (int fd : connection_fds_) shutdown(fd, SHUT_RDWR);
  }
  if (accept_thread_.joinable()) accept_thread_.join();
  std::unique_lock<std::mutex> lock(workers_mu_);
  workers_cv_.wait(lock, [this] { return active_.load() <= 0; });
}

json::Value RemoteServer::status() const {
  json::Value value = json::Value::object();
  value.set("running", json::Value(running_.load()));
  value.set("listen", json::Value(bound_listen_.empty() ? options_.listen
                                                         : bound_listen_));
  value.set("port", json::Value(port_));
  value.set("webui_dir", json::Value(options_.webui_dir));
  value.set("static", json::Value(options_.serve_static));
  value.set("auth", json::Value("bearer-token"));
  value.set("tls", json::Value(options_.tls));
  value.set("wss", json::Value(true));
  return value;
}

void RemoteServer::track(int fd) {
  std::lock_guard<std::mutex> lock(fds_mu_);
  connection_fds_.insert(fd);
}

void RemoteServer::untrack(int fd) {
  std::lock_guard<std::mutex> lock(fds_mu_);
  connection_fds_.erase(fd);
}

void RemoteServer::accept_loop() {
  while (!stopping_.load()) {
    struct sockaddr_storage address {};
    socklen_t length = sizeof(address);
    const int fd = accept(listen_fd_,
                          reinterpret_cast<struct sockaddr*>(&address), &length);
    if (fd < 0) {
      if (stopping_.load() || errno == EBADF || errno == EINVAL) return;
      if (errno == EINTR) continue;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    if (stopping_.load()) {
      close(fd);
      return;
    }
    if (active_.load() >= kMaxConnections) {
      const std::string response =
          "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n"
          "Connection: close\r\n\r\n";
      send_plain(fd, response);
      close(fd);
      continue;
    }
    active_.fetch_add(1);
    track(fd);
    std::thread([this, fd] {
      // 超时需在 TLS 握手前设置。
      struct timeval timeout {};
      timeout.tv_sec = 15;
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
      auto ch = make_channel(fd);
      if (ch->tls() && !ch->tls_ok()) {
        ch->close();
        untrack(fd);
        std::lock_guard<std::mutex> lock(workers_mu_);
        active_.fetch_sub(1);
        workers_cv_.notify_all();
        return;
      }
      serve_connection(ch);
      ch->close();
      untrack(fd);
      {
        std::lock_guard<std::mutex> lock(workers_mu_);
        active_.fetch_sub(1);
        workers_cv_.notify_all();
      }
    }).detach();
  }
}

std::shared_ptr<Channel> RemoteServer::make_channel(int fd) {
  return std::make_shared<Channel>(fd, ssl_ctx_);
}

void RemoteServer::serve_connection(std::shared_ptr<Channel> ch) {
  Request request;
  int error_status = 400;
  if (!read_request(*ch, &request.method, &request.path, &request.headers,
                    &request.body, &error_status)) {
    Response response;
    response.status = error_status;
    response.content_type = "application/json";
    response.body = "{\"error\":\"invalid HTTP request\"}";
    std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                       status_text(response.status) +
                       "\r\nContent-Type: application/json\r\n"
                       "Content-Length: " +
                       std::to_string(response.body.size()) +
                       "\r\nConnection: close\r\n\r\n";
    send_all(*ch, head + response.body);
    return;
  }

  // 同端口复用：Upgrade: websocket → WSS（或 WS）。
  if (ws_is_upgrade(request.headers)) {
    const auto qpos = request.path.find('?');
    const std::string path = request.path.substr(0, qpos);
    const auto segments = split_path(path);
    const bool is_ws = segments.size() >= 3 && segments[0] == "api" &&
                       segments[1] == "v1" && segments[2] == "ws";
    const bool authed = authorized(request);
    auto key_it = request.headers.find("sec-websocket-key");
    if (!is_ws || !authed || key_it == request.headers.end() ||
        key_it->second.empty()) {
      Response response;
      response.status = is_ws ? (authed ? 400 : 401) : 404;
      response.content_type = "application/json";
      response.body = "{\"error\":\"websocket upgrade rejected\"}";
      std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                         status_text(response.status) +
                         "\r\nContent-Type: application/json\r\n"
                         "Content-Length: " +
                         std::to_string(response.body.size()) +
                         "\r\nConnection: close\r\n\r\n";
      send_all(*ch, head + response.body);
      return;
    }
    if (!ch->write_all(ws_handshake_response(key_it->second))) return;
    serve_websocket(ch, request);
    return;
  }

  Response response;
  try {
    response = dispatch(request);
  } catch (const std::exception& error) {
    response.status = 500;
    response.content_type = "application/json";
    json::Value body = json::Value::object();
    body.set("error", json::Value(error.what()));
    response.body = body.dump();
  }

  std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                     status_text(response.status) + "\r\n";
  head += "Content-Type: " + response.content_type + "\r\n";
  head += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
  head += "Connection: close\r\n";
  head += "Access-Control-Allow-Origin: *\r\n";
  head += "Access-Control-Allow-Headers: Authorization, Content-Type, "
          "X-API-Token\r\n";
  head += "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n";
  head += "X-Content-Type-Options: nosniff\r\n";
  for (const auto& [key, value] : response.headers) {
    head += key + ": " + value + "\r\n";
  }
  head += "\r\n";
  send_all(*ch, head + response.body);
  kernel_.logger().log(LogLevel::Debug, "remote", "request handled", [&] {
    json::Value fields = json::Value::object();
    fields.set("method", json::Value(request.method));
    fields.set("path", json::Value(request.path));
    fields.set("status", json::Value(response.status));
    return fields;
  }());
}

bool RemoteServer::authorized(const Request& request) {
  std::string token;
  auto found = request.headers.find("authorization");
  if (found != request.headers.end()) {
    const std::string& value = found->second;
    if (starts_with(value, "Bearer ")) token = trim_copy(value.substr(7));
  }
  if (token.empty()) {
    found = request.headers.find("x-api-token");
    if (found != request.headers.end()) token = trim_copy(found->second);
  }
  if (token.empty()) {
    const auto qpos = request.path.find('?');
    if (qpos != std::string::npos) {
      const auto query = parse_query(request.path.substr(qpos + 1));
      const auto it = query.find("token");
      if (it != query.end()) token = it->second;
    }
  }
  if (token.empty()) return false;
  if (!token_.empty() && constant_time_equal(token, token_)) return true;
  return !kernel_.verify_device_token(token).empty();
}

RemoteServer::Response RemoteServer::dispatch(const Request& request) {
  const auto question = request.path.find('?');
  const std::string path = request.path.substr(0, question);
  const std::string query =
      question == std::string::npos ? std::string() : request.path.substr(question + 1);

  if (request.method == "OPTIONS") {
    Response response;
    response.status = 204;
    response.content_type = "text/plain";
    return response;
  }

  const std::vector<std::string> segments = split_path(path);
  if (segments.size() >= 2 && segments[0] == "api" && segments[1] == "v1") {
    const bool health = segments.size() == 3 && segments[2] == "health";
    if (!health && !authorized(request)) {
      Response response;
      response.status = 401;
      response.content_type = "application/json";
      response.body = "{\"error\":\"unauthorized\",\"code\":1}";
      response.headers.push_back({"WWW-Authenticate", "Bearer"});
      return response;
    }
    try {
      Request copy = request;
      copy.path = path;
      copy.query = query;
      return handle_api(copy, segments);
    } catch (const Error& error) {
      Response response;
      response.status = http_status_for_error(error.code());
      response.content_type = "application/json";
      json::Value body = json::Value::object();
      body.set("error", json::Value(error.what()));
      body.set("code", json::Value(error.code()));
      response.body = body.dump();
      return response;
    } catch (const json::ParseError& error) {
      return [&] {
        Response response;
        response.status = 400;
        response.content_type = "application/json";
        json::Value body = json::Value::object();
        body.set("error", json::Value(error.what()));
        body.set("code", json::Value(kErrInvalidArgument));
        response.body = body.dump();
        return response;
      }();
    } catch (const json::TypeError& error) {
      return [&] {
        Response response;
        response.status = 400;
        response.content_type = "application/json";
        json::Value body = json::Value::object();
        body.set("error", json::Value(error.what()));
        body.set("code", json::Value(kErrInvalidArgument));
        response.body = body.dump();
        return response;
      }();
    }
  }

  if (request.method != "GET") {
    Response response;
    response.status = 405;
    response.content_type = "application/json";
    response.body = "{\"error\":\"method not allowed\"}";
    return response;
  }
  if (!options_.serve_static) {
    Response response;
    response.status = 404;
    response.content_type = "application/json";
    response.body = "{\"error\":\"not found\"}";
    return response;
  }
  return handle_static(path);
}

RemoteServer::Response RemoteServer::handle_api(
    const Request& request, const std::vector<std::string>& segments) {
  Response response;
  response.content_type = "application/json";
  const std::string& method = request.method;
  const auto& query = parse_query(request.query);

  const auto ok = [&](json::Value value, int status = 200) {
    Response out;
    out.status = status;
    out.content_type = "application/json";
    out.body = value.dump();
    return out;
  };
  const auto method_not_allowed = [] {
    Response out;
    out.status = 405;
    out.content_type = "application/json";
    out.body = "{\"error\":\"method not allowed\"}";
    return out;
  };

  if (segments.size() == 3 && segments[2] == "health") {
    if (method != "GET") return method_not_allowed();
    json::Value value = json::Value::object();
    value.set("status", json::Value("ok"));
    value.set("version", json::Value(HMCSM_VERSION_STRING));
    value.set("abi", json::Value(1));
    value.set("time_ms", json::Value(now_ms()));
    return ok(value);
  }

  if (segments.size() == 3 && segments[2] == "events") {
    if (method != "GET") return method_not_allowed();
    const long since = query_int(query, "since", 0);
    long limit = query_int(query, "limit", 100);
    if (limit < 1) limit = 1;
    if (limit > 512) limit = 512;
    json::Value list = json::Value::array();
    for (const auto& event :
         kernel_.events().recent(static_cast<uint64_t>(std::max(0L, since)),
                                 static_cast<size_t>(limit))) {
      list.push_back(json::Value::parse(event.dump_json()));
    }
    return ok(std::move(list));
  }

  if (segments.size() == 3 && segments[2] == "jobs") {
    if (method != "GET") return method_not_allowed();
    return ok(kernel_.job_list());
  }
  if (segments.size() == 4 && segments[2] == "jobs") {
    const std::string& id = segments[3];
    if (method == "GET") return ok(kernel_.job_get(id));
    return method_not_allowed();
  }
  if (segments.size() == 5 && segments[2] == "jobs" &&
      segments[4] == "cancel") {
    if (method != "POST") return method_not_allowed();
    kernel_.job_cancel(segments[3]);
    return ok(kernel_.job_get(segments[3]));
  }

  if (segments.size() == 4 && segments[2] == "system") {
    if (method != "GET") return method_not_allowed();
    if (segments[3] == "metrics") return ok(kernel_.system_metrics());
    if (segments[3] == "remote") return ok(status());
  }

  if (segments.size() == 3 && segments[2] == "watchdog") {
    if (method == "GET") return ok(kernel_.watchdog_status());
    if (method == "PUT" || method == "POST") {
      return ok(kernel_.watchdog_set(parse_body(request.body)));
    }
    return method_not_allowed();
  }

  if (segments.size() == 3 && segments[2] == "instances") {
    if (method == "GET") {
      json::Value list = json::Value::array();
      for (auto& item : kernel_.list_instances()) list.push_back(std::move(item));
      return ok(std::move(list));
    }
    if (method == "POST") {
      return ok(kernel_.create_instance(parse_body(request.body)), 201);
    }
    return method_not_allowed();
  }

  if (segments.size() >= 4 && segments[2] == "instances") {
    const std::string& id = segments[3];
    if (segments.size() == 4) {
      if (method == "GET") return ok(kernel_.get_instance(id));
      if (method == "DELETE") {
        kernel_.delete_instance(id);
        json::Value value = json::Value::object();
        value.set("deleted", json::Value(true));
        value.set("id", json::Value(id));
        return ok(value);
      }
      return method_not_allowed();
    }
    const std::string& action = segments[4];
    if (segments.size() == 5) {
      if (action == "start" && method == "POST") {
        kernel_.start_instance(id);
        return ok(kernel_.instance_status(id));
      }
      if (action == "stop" && method == "POST") {
        json::Value body = parse_body(request.body);
        kernel_.stop_instance(id, body.get_bool("force", false));
        return ok(kernel_.instance_status(id));
      }
      if (action == "restart" && method == "POST") {
        json::Value body = parse_body(request.body);
        kernel_.restart_instance(id, body.get_bool("force", false));
        return ok(kernel_.instance_status(id));
      }
      if (action == "console" && method == "POST") {
        json::Value body = parse_body(request.body);
        const std::string line = body.get_string("line");
        if (line.empty()) {
          throw_error(kErrInvalidArgument, "console line is required");
        }
        kernel_.send_console(id, line);
        json::Value value = json::Value::object();
        value.set("sent", json::Value(true));
        return ok(value);
      }
      if (action == "logs" && method == "GET") {
        long lines = query_int(query, "lines", 200);
        if (lines < 1) lines = 1;
        if (lines > 5000) lines = 5000;
        json::Value value = json::Value::object();
        value.set("logs",
                  json::Value(kernel_.instance_logs(id, static_cast<int>(lines))));
        return ok(std::move(value));
      }
      if (action == "properties") {
        if (method == "GET") return ok(kernel_.settings_get(id));
        if (method == "POST" || method == "PUT") {
          return ok(kernel_.settings_set(id, parse_body(request.body)));
        }
        return method_not_allowed();
      }
      if (action == "mods" && method == "GET") return ok(kernel_.mod_list(id));
      if (action == "mods" && method == "POST") {
        return ok(kernel_.mod_install(id, parse_body(request.body)), 202);
      }
      if (action == "metrics" && method == "GET") {
        return ok(kernel_.instance_metrics(id));
      }
      if (action == "doctor" && method == "GET") {
        return ok(kernel_.instance_doctor(id));
      }
      if (action == "players") {
        if (method == "GET") {
          json::Value value = json::Value::object();
          const char* cats[] = {"whitelist", "ops", "banned_players",
                                "banned_ips", "usercache"};
          for (const char* cat : cats) {
            value.set(cat, kernel_.player_list(id, cat));
          }
          return ok(value);
        }
        if (method == "POST" || method == "PUT") {
          return ok(kernel_.player_update(id, parse_body(request.body)));
        }
        return method_not_allowed();
      }
      return method_not_allowed();
    }
    if (segments.size() == 6 && action == "players") {
      if (method != "GET") return method_not_allowed();
      return ok(kernel_.player_list(id, segments[5]));
    }
    if (segments.size() == 6 && action == "doctor" && segments[5] == "fix") {
      if (method != "POST" && method != "PUT") return method_not_allowed();
      json::Value body = parse_body(request.body);
      return ok(kernel_.instance_doctor_fix(id, body.get_string("rule")));
    }
    if (segments.size() == 6 && action == "metrics" &&
        segments[5] == "history") {
      if (method != "GET") return method_not_allowed();
      long limit = query_int(query, "limit", 120);
      if (limit < 1) limit = 1;
      if (limit > 300) limit = 300;
      return ok(kernel_.instance_metrics_history(id,
                                                 static_cast<size_t>(limit)));
    }
    if (segments.size() == 6 && action == "mods") {
      const std::string& file_name = segments[5];
      if (method == "DELETE") {
        kernel_.mod_delete(id, file_name);
        json::Value value = json::Value::object();
        value.set("deleted", json::Value(true));
        value.set("file_name", json::Value(file_name));
        return ok(value);
      }
      return method_not_allowed();
    }
    if (segments.size() == 7 && action == "mods" &&
        segments[6] == "toggle") {
      if (method != "POST" && method != "PUT") return method_not_allowed();
      json::Value body = parse_body(request.body);
      const bool enabled = body.get_bool("enabled", true);
      return ok(kernel_.mod_toggle(id, segments[5], enabled));
    }
  }

  response.status = 404;
  response.body = "{\"error\":\"not found\"}";
  return response;
}

RemoteServer::Response RemoteServer::handle_static(const std::string& path) {
  Response response;
  const std::string decoded = percent_decode(path, false);
  if (options_.webui_dir.empty()) {
    response.status = 404;
    response.content_type = "text/plain; charset=utf-8";
    response.body = "webui is not configured";
    return response;
  }
  const fs::path root = fs::weakly_canonical(options_.webui_dir);
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    response.status = 404;
    response.content_type = "text/plain; charset=utf-8";
    response.body = "webui is not available";
    return response;
  }
  std::string relative = decoded;
  if (!relative.empty() && relative[0] == '/') relative.erase(0, 1);
  for (const auto& part : fs::path(relative)) {
    if (part == "..") {
      response.status = 400;
      response.content_type = "text/plain; charset=utf-8";
      response.body = "invalid path";
      return response;
    }
  }
  if (relative.empty() || relative.back() == '/') {
    relative += "index.html";
  }
  fs::path target = fs::weakly_canonical(root / relative, ec);
  if (ec) target = root / relative;
  const fs::path relative_to_root = target.lexically_relative(root);
  bool inside = !relative_to_root.empty();
  for (const auto& part : relative_to_root) {
    if (part == "..") inside = false;
  }
  if (!inside) {
    response.status = 400;
    response.content_type = "text/plain; charset=utf-8";
    response.body = "invalid path";
    return response;
  }
  if (!fs::is_regular_file(target, ec) && target.extension().empty()) {
    target = root / "index.html";
  }
  if (!fs::is_regular_file(target, ec)) {
    response.status = 404;
    response.content_type = "text/plain; charset=utf-8";
    response.body = "not found";
    return response;
  }
  try {
    std::ifstream in(target, std::ios::binary);
    if (!in.is_open()) throw std::runtime_error("open failed");
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    response.status = 200;
    response.content_type = content_type_for(target);
    response.body = std::move(content);
    response.headers.push_back({"Cache-Control", "no-cache"});
  } catch (const std::exception&) {
    response.status = 500;
    response.content_type = "text/plain; charset=utf-8";
    response.body = "failed to read asset";
  }
  return response;
}

void RemoteServer::broadcast_event(const Event& event) {
  json::Value wrapper = json::Value::object();
  wrapper.set("type", json::Value("event"));
  try {
    wrapper.set("event", json::Value::parse(event.dump_json()));
  } catch (...) {
    return;
  }
  const std::string frame = ws_build_frame(0x1, wrapper.dump());
  std::vector<std::shared_ptr<WsClient>> clients;
  {
    std::lock_guard<std::mutex> lock(ws_clients_mu_);
    clients.reserve(ws_clients_.size());
    for (const auto& [_, client] : ws_clients_) clients.push_back(client);
  }
  for (const auto& client : clients) {
    std::lock_guard<std::mutex> lock(client->outbox_mu);
    if (client->outbox.size() >= 256) client->outbox.pop_front();
    client->outbox.push_back(frame);
  }
}

void RemoteServer::serve_websocket(std::shared_ptr<Channel> ch,
                                   const Request& request) {
  (void)request;
  auto client = std::make_shared<WsClient>();
  client->channel = ch;
  const uint64_t cid = ws_next_id_.fetch_add(1);
  {
    std::lock_guard<std::mutex> lock(ws_clients_mu_);
    ws_clients_[cid] = client;
  }

  json::Value hello = json::Value::object();
  hello.set("type", json::Value("hello"));
  hello.set("version", json::Value(HMCSM_VERSION_STRING));
  if (!ch->write_all(ws_build_frame(0x1, hello.dump()))) {
    std::lock_guard<std::mutex> lock(ws_clients_mu_);
    ws_clients_.erase(cid);
    return;
  }

  while (!stopping_.load()) {
    {
      bool drain_ok = true;
      std::lock_guard<std::mutex> lock(client->outbox_mu);
      while (!client->outbox.empty()) {
        if (!ch->write_all(client->outbox.front())) {
          drain_ok = false;
          break;
        }
        client->outbox.pop_front();
      }
      if (!drain_ok) break;
    }
    struct pollfd pfd {};
    pfd.fd = ch->fd();
    pfd.events = POLLIN;
    const int ready = poll(&pfd, 1, 500);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (ready == 0) continue;
    WsFrame frame;
    if (!ws_read_frame(*ch, &frame)) break;
    if (frame.opcode == 0x8) {  // close
      ch->write_all(ws_build_frame(0x8, std::string()));
      break;
    }
    if (frame.opcode == 0x9) {  // ping → pong
      ch->write_all(ws_build_frame(0xA, frame.payload));
      continue;
    }
    if (frame.opcode == 0xA) continue;  // pong
    if (frame.opcode != 0x1) continue;  // 仅处理文本请求帧

    std::string req_id;
    int resp_status = 200;
    std::string resp_body = "{}";
    try {
      const json::Value msg = json::Value::parse(frame.payload);
      if (msg.contains("id")) {
        const json::Value* id = msg.find("id");
        if (id->is_string()) req_id = id->as_string();
        else if (id->is_number()) req_id = std::to_string(id->as_int());
      }
      const std::string raw_path = msg.get_string("path");
      std::string method = msg.get_string("method");
      if (method.empty()) method = "GET";
      const std::string body = msg.get_string("body");
      const auto qpos = raw_path.find('?');
      Request req;
      req.method = method;
      req.path = raw_path.substr(0, qpos);
      req.query = qpos == std::string::npos ? std::string()
                                            : raw_path.substr(qpos + 1);
      req.body = body;
      Response response;
      try {
        response = handle_api(req, split_path(req.path));
      } catch (const Error& e) {
        response.status = http_status_for_error(e.code());
        json::Value b = json::Value::object();
        b.set("error", json::Value(e.what()));
        b.set("code", json::Value(e.code()));
        response.body = b.dump();
      } catch (const json::ParseError& e) {
        response.status = 400;
        json::Value b = json::Value::object();
        b.set("error", json::Value(e.what()));
        response.body = b.dump();
      } catch (const json::TypeError& e) {
        response.status = 400;
        json::Value b = json::Value::object();
        b.set("error", json::Value(e.what()));
        response.body = b.dump();
      }
      resp_status = response.status;
      resp_body = response.body;
    } catch (const std::exception&) {
      resp_status = 400;
      resp_body = "{\"error\":\"invalid websocket request\"}";
    }

    json::Value out = json::Value::object();
    if (!req_id.empty()) out.set("id", json::Value(req_id));
    out.set("status", json::Value(resp_status));
    try {
      out.set("body", json::Value::parse(resp_body));
    } catch (...) {
      out.set("body", json::Value(resp_body));
    }
    if (!ch->write_all(ws_build_frame(0x1, out.dump()))) break;
  }

  std::lock_guard<std::mutex> lock(ws_clients_mu_);
  ws_clients_.erase(cid);
}

}  // namespace hmcsm
