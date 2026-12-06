#pragma once
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "esp_err.h"

enum httpd_method_t { HTTP_GET, HTTP_POST };
enum httpd_err_code_t { HTTPD_404_NOT_FOUND = 404 };
constexpr int HTTPD_SOCK_ERR_TIMEOUT = -3;
using httpd_handle_t = void*;
struct httpd_req_t {
    const char* uri = "/";
    httpd_method_t method = HTTP_GET;
    size_t content_len = 0;
    std::map<std::string, std::string> headers;
    std::map<std::string, std::string> responseHeaders;
    std::string body, response, status = "200 OK", contentType;
    size_t bytesRead = 0;
    bool timeout = false;
};
struct httpd_uri_t {
    const char* uri = nullptr;
    httpd_method_t method = HTTP_GET;
    esp_err_t (*handler)(httpd_req_t*) = nullptr;
};
struct httpd_config_t {
    unsigned stack_size = 0, max_uri_handlers = 0, max_open_sockets = 0, max_resp_headers = 0;
    unsigned recv_wait_timeout = 0, send_wait_timeout = 0;
    bool lru_purge_enable = false;
};
#define HTTPD_DEFAULT_CONFIG() httpd_config_t{}
namespace fake_http {
inline std::vector<httpd_uri_t> routes;
inline esp_err_t (*notFound)(httpd_req_t*, httpd_err_code_t) = nullptr;
}
inline esp_err_t httpd_start(httpd_handle_t* handle, const httpd_config_t*) { *handle = reinterpret_cast<void*>(1); return ESP_OK; }
inline esp_err_t httpd_stop(httpd_handle_t) { return ESP_OK; }
inline esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t* route) {
    fake_http::routes.push_back(*route); return ESP_OK;
}
inline esp_err_t httpd_register_err_handler(httpd_handle_t, httpd_err_code_t,
                                           esp_err_t (*callback)(httpd_req_t*, httpd_err_code_t)) {
    fake_http::notFound = callback; return ESP_OK;
}
inline size_t httpd_req_get_hdr_value_len(httpd_req_t* request, const char* name) {
    const auto it = request->headers.find(name);
    return it == request->headers.end() ? 0 : it->second.size();
}
inline esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* request, const char* name, char* dest, size_t size) {
    const auto it = request->headers.find(name);
    if (it == request->headers.end() || size <= it->second.size()) return ESP_FAIL;
    std::memcpy(dest, it->second.c_str(), it->second.size() + 1);
    return ESP_OK;
}
inline esp_err_t httpd_resp_set_hdr(httpd_req_t* request, const char* name, const char* value) {
    request->responseHeaders[name] = value; return ESP_OK;
}
inline esp_err_t httpd_resp_set_type(httpd_req_t* request, const char* value) { request->contentType = value; return ESP_OK; }
inline esp_err_t httpd_resp_set_status(httpd_req_t* request, const char* value) { request->status = value; return ESP_OK; }
inline esp_err_t httpd_resp_send(httpd_req_t* request, const char* data, size_t length) {
    request->response.assign(data, length); return ESP_OK;
}
inline esp_err_t httpd_resp_sendstr(httpd_req_t* request, const char* data) { request->response = data; return ESP_OK; }
inline int httpd_req_recv(httpd_req_t* request, char* destination, size_t length) {
    if (request->timeout) return HTTPD_SOCK_ERR_TIMEOUT;
    const size_t count = std::min(length, request->body.size() - request->bytesRead);
    std::memcpy(destination, request->body.data() + request->bytesRead, count);
    request->bytesRead += count;
    return static_cast<int>(count);
}
