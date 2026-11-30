#include "library/http.h"
#include <curl/curl.h>
#include <mutex>

static size_t on_data(char* p, size_t sz, size_t n, void* user) {
    auto* body = static_cast<std::vector<unsigned char>*>(user);
    body->insert(body->end(), p, p + sz * n);
    return sz * n;
}

bool http_get(const std::string& url, std::vector<unsigned char>& body, int* status) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    body.clear();
    CURL* c = curl_easy_init();
    if (!c) return false;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "ps2emu/0.1");
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (status) *status = (int)code;
    return rc == CURLE_OK && code == 200;
}
