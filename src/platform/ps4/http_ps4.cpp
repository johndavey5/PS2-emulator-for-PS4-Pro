// Cover-art / title-database downloads on PS4 via the system HTTP(S) stack.
#include "library/http.h"
#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>
#include <orbis/_types/sysmodule.h>
#include <mutex>


static int g_http_ctx = -1;
static int g_template = -1;

static bool http_init() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
        sceNetInit();
        int net_pool = sceNetPoolCreate("ps2emu_net", 64 * 1024, 0);
        int ssl_ctx = sceSslInit(256 * 1024);
        if (net_pool < 0 || ssl_ctx < 0) return;
        g_http_ctx = sceHttpInit(net_pool, ssl_ctx, 256 * 1024);
        if (g_http_ctx < 0) return;
        g_template = sceHttpCreateTemplate(g_http_ctx, "ps2emu/0.1", 2 /* HTTP/1.1 */, 1);
        ok = g_template >= 0;
    });
    return ok;
}

bool http_get(const std::string& url, std::vector<unsigned char>& body, int* status) {
    body.clear();
    if (status) *status = 0;
    if (!http_init()) return false;
    int conn = sceHttpCreateConnectionWithURL(g_template, url.c_str(), true);
    if (conn < 0) return false;
    int req = sceHttpCreateRequestWithURL(conn, 0 /* GET */, url.c_str(), 0);
    if (req < 0) { sceHttpDeleteConnection(conn); return false; }
    bool ok = false;
    if (sceHttpSendRequest(req, nullptr, 0) >= 0) {
        int code = 0;
        sceHttpGetStatusCode(req, &code);
        if (status) *status = code;
        unsigned char buf[16384];
        for (;;) {
            int n = sceHttpReadData(req, buf, sizeof(buf));
            if (n <= 0) break;
            body.insert(body.end(), buf, buf + n);
        }
        ok = code == 200;
    }
    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);
    return ok;
}
