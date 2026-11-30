#include "library/http.h"
bool http_get(const std::string&, std::vector<unsigned char>& body, int* status) {
    body.clear();
    if (status) *status = 0;
    return false;
}
