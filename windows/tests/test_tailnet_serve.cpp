#include "Tailnet.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace tv;

static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static ServeRouteState evalJson(std::string_view json, std::string_view authority = "new-pc.tail12345.ts.net:7443") {
    auto doc = JsonDoc::parse(json);
    CHECK(static_cast<bool>(doc));
    return evaluateServeConfig(doc.root(), authority);
}

static void testCurrentAndStaleOwnMappings() {
    CHECK(evalJson("{}") == ServeRouteState::NeedsConfigure);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "new-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "new-pc.tail12345.ts.net:443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:8080" } }
            }
        }
    })") == ServeRouteState::AlreadyConfigured);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "new-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://localhost:17581" } }
            }
        }
    })") == ServeRouteState::AlreadyConfigured);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
        }
    })") == ServeRouteState::NeedsConfigure);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "new-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
        }
    })") == ServeRouteState::AlreadyConfigured);
}

static void testConflictsAndPublicFunnel() {
    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:8080" } }
            }
        }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": {
                    "/": { "Proxy": "http://127.0.0.1:17581" },
                    "/api": { "Proxy": "http://127.0.0.1:9000" }
                }
            }
        }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/app": { "Proxy": "http://127.0.0.1:17581" } }
            }
        }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Path": "C:/inetpub" } }
            }
        }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "TCPForward": "127.0.0.1:17581" } }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {}
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "new-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "other-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:9000" } }
            }
        }
    })") == ServeRouteState::Conflict);

    CHECK(evalJson(R"({
        "AllowFunnel": { "new-pc.tail12345.ts.net:7443": true }
    })") == ServeRouteState::PublicFunnel);

    CHECK(evalJson(R"({
        "AllowFunnel": { "old-pc.tail12345.ts.net:7443": true }
    })") == ServeRouteState::PublicFunnel);

    CHECK(evalJson(R"({
        "AllowFunnel": { "old-pc.tail12345.ts.net:7443": true },
        "TCP": { "7443": { "HTTPS": true } },
        "Web": {
            "old-pc.tail12345.ts.net:7443": {
                "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
        }
    })") == ServeRouteState::PublicFunnel);
}

static void testTailscaleCliFromServiceBinaryPath() {
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"("C:\Users\Jane Doe\scoop\apps\tailscale\current\tailscaled.exe" --flag)") ==
          LR"(C:\Users\Jane Doe\scoop\apps\tailscale\current\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"("C:\Program Files\Tailscale\tailscaled.exe")") ==
          LR"(C:\Program Files\Tailscale\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(C:\Users\Jane Doe\scoop\apps\tailscale\current\tailscaled.exe --flag)") ==
          LR"(C:\Users\Jane Doe\scoop\apps\tailscale\current\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(C:\scoop\apps\tailscale\current\tailscaled.exe)") ==
          LR"(C:\scoop\apps\tailscale\current\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(C:\scoop\apps\tailscale\current\Tailscaled.EXE --tun=userspace)") ==
          LR"(C:\scoop\apps\tailscale\current\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(C:\tailscaled.exe)") ==
          LR"(C:\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(C:/scoop/tailscaled.exe --flag)") ==
          LR"(C:/scoop/tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(  	"C:\scoop\tailscaled.exe" --flag)") ==
          LR"(C:\scoop\tailscale.exe)");
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(  	C:\scoop\tailscaled.exe --flag)") ==
          LR"(C:\scoop\tailscale.exe)");

    // Reject malformed, relative, UNC, device, or non-tailscaled paths.
    CHECK(tailscaleCliFromServiceBinaryPath(L"").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(L"   \t ").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"("C:\scoop\tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"("")").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"("C:\scoop\tailscaled.exe"extra)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(..\tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(\\server\share\tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(\\?\C:\scoop\tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(C:\Program Files\Other\other.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(LR"(C:\scoop\a"b\tailscaled.exe)").empty());
    CHECK(tailscaleCliFromServiceBinaryPath(
              LR"(C:\Program Files\Other\other.exe --arg C:\scoop\tailscaled.exe)").empty());
}

int main() {
    testCurrentAndStaleOwnMappings();
    testConflictsAndPublicFunnel();
    testTailscaleCliFromServiceBinaryPath();
    std::printf("test_tailnet_serve: %d checks passed\n", g_checks);
    return 0;
}
