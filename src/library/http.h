#pragma once
#include <string>
#include <vector>

// Platform-provided HTTP GET. Implemented with libcurl on desktop and sceHttp on PS4.
// Returns true only on a 200 response; body receives the payload.
bool http_get(const std::string& url, std::vector<unsigned char>& body, int* status = nullptr);
