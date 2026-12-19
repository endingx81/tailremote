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

static void testConfigureServeBoundary() {
    Tailnet net;
    net.authority = "new-pc.tail12345.ts.net:7443";
    net.certDomains = {"new-pc.tail12345.ts.net"};

    auto runWithStatus = [&](std::string statusOut, bool statusOk,
                             std::vector<std::wstring>& calls,
                             std::string& err, TailnetErrKind* kindOut,
                             const Tailnet& targetNet) {
        return configureServeWith(
            targetNet, err, kindOut,
            [&](std::wstring args, std::string& out, std::string& runErr, TailnetErrKind* runKind) {
                calls.push_back(args);
                if (args == L"serve status --json") {
                    if (!statusOk) {
                        if (runKind) *runKind = TailnetErrKind::Transient;
                        runErr = "Tailscale command failed";
                        return false;
                    }
                    out = statusOut;
                    return true;
                }
                return true;
            });
    };

    // Empty, whitespace, malformed, and non-object JSON must fail closed without invoking serve --bg.
    const char* invalidOutputs[] = {
        "",
        "   \r\n\t ",
        "{bad",
        "{",
        "{} trailing",
        "null",
        "[]",
        "\"string\"",
        "123",
        "true",
    };
    for (const char* invalid : invalidOutputs) {
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::None;
        CHECK(!runWithStatus(invalid, true, calls, err, &kind, net));
        CHECK(!err.empty());
        CHECK(kind == TailnetErrKind::Transient);
        CHECK(calls.size() == 1);
        CHECK(calls[0] == L"serve status --json");
    }

    // Null kindOut must be safe on invalid Serve status output.
    {
        std::vector<std::wstring> calls;
        std::string err;
        CHECK(!runWithStatus("{bad", true, calls, err, nullptr, net));
        CHECK(!err.empty());
        CHECK(calls.size() == 1);
    }

    // Valid empty JSON object still configures port 7443.
    for (const char* validEmpty : {"{}", "  {}\r\n"}) {
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::Fatal;
        CHECK(runWithStatus(validEmpty, true, calls, err, &kind, net));
        CHECK(kind == TailnetErrKind::None);
        CHECK(calls.size() == 2);
        CHECK(calls[0] == L"serve status --json");
        CHECK(calls[1] == L"serve --bg --https=7443 http://127.0.0.1:17581");
    }

    // Valid empty JSON without certDomains fails Fatal and does not invoke serve --bg.
    {
        Tailnet noCertNet = net;
        noCertNet.certDomains.clear();
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::None;
        CHECK(!runWithStatus("{}", true, calls, err, &kind, noCertNet));
        CHECK(!err.empty());
        CHECK(kind == TailnetErrKind::Fatal);
        CHECK(calls.size() == 1);
    }

    // Existing conflict and public Funnel configs remain fatal and never invoke serve --bg.
    const char* fatalConfigs[] = {
        R"({"TCP":{"7443":{"HTTPS":true}},"Web":{"old-pc.tail12345.ts.net:7443":{"Handlers":{"/":{"Proxy":"http://127.0.0.1:8080"}}}}})",
        R"({"AllowFunnel":{"new-pc.tail12345.ts.net:7443":true}})",
    };
    for (const char* cfg : fatalConfigs) {
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::None;
        CHECK(!runWithStatus(cfg, true, calls, err, &kind, net));
        CHECK(!err.empty());
        CHECK(kind == TailnetErrKind::Fatal);
        CHECK(calls.size() == 1);
    }

    // Already configured succeeds without invoking serve --bg.
    {
        const char* ownCfg = R"({"TCP":{"7443":{"HTTPS":true}},"Web":{"new-pc.tail12345.ts.net:7443":{"Handlers":{"/":{"Proxy":"http://127.0.0.1:17581"}}}}})";
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::Fatal;
        CHECK(runWithStatus(ownCfg, true, calls, err, &kind, net));
        CHECK(kind == TailnetErrKind::None);
        CHECK(calls.size() == 1);
    }

    // Status command failure propagates error/kind and does not invoke serve --bg.
    {
        std::vector<std::wstring> calls;
        std::string err;
        TailnetErrKind kind = TailnetErrKind::None;
        CHECK(!runWithStatus("{}", false, calls, err, &kind, net));
        CHECK(err == "Tailscale command failed");
        CHECK(kind == TailnetErrKind::Transient);
        CHECK(calls.size() == 1);
    }
}

static void testPeerDisplayName() {
    CHECK(sanitizeTailscaleHostname("").empty());
    CHECK(sanitizeTailscaleHostname(" ").empty());
    CHECK(sanitizeTailscaleHostname("OBERON") == "oberon");
    CHECK(sanitizeTailscaleHostname("Lewis's MacBook Pro") == "lewiss-macbook-pro");
    CHECK(sanitizeTailscaleHostname("Lewis\xE2\x80\x99s MacBook Pro") == "lewiss-macbook-pro");
    CHECK(sanitizeTailscaleHostname("Avery's iPhone 4(SE)") == "averys-iphone-4se");
    CHECK(sanitizeTailscaleHostname("mon.ipn.dev") == "mon-ipn-dev");
    CHECK(sanitizeTailscaleHostname("admin@example.com") == "admin-example-com");
    CHECK(sanitizeTailscaleHostname(".bound.ary.") == "bound-ary");
    CHECK(sanitizeTailscaleHostname("-a-") == "a");
    CHECK(sanitizeTailscaleHostname("computer.local") == "computer");
    CHECK(sanitizeTailscaleHostname("computer.localdomain") == "computer");
    CHECK(sanitizeTailscaleHostname("computer.lan") == "computer");
    CHECK(sanitizeTailscaleHostname("\xE6\xB5\x8B\xE8\xAF\x95\xE7\x94\xB5\xE8\x84\x91").empty());
    CHECK(sanitizeTailscaleHostname("Lewis\xE7\x9A\x84MacBook") == "lewismacbook");
    std::string overlong;
    for (int i = 0; i < 20; ++i) overlong += "test.";
    CHECK(sanitizeTailscaleHostname(overlong) ==
          "test-test-test-test-test-test-test-test-test-test-test-test-tes");

    // Default unmodified hostname & punctuation/apostrophe
    CHECK(resolvePeerDisplayName("HotPixel-Alpha", "hotpixel-alpha.tailnet.ts.net.") == "HotPixel-Alpha");
    CHECK(resolvePeerDisplayName("Lewis's MacBook Pro", "lewiss-macbook-pro.tailnet.ts.net.") == "Lewis's MacBook Pro");
    CHECK(resolvePeerDisplayName("Lewis\xE2\x80\x99s MacBook Pro", "lewiss-macbook-pro.tailnet.ts.net.") ==
          "Lewis\xE2\x80\x99s MacBook Pro");
    CHECK(resolvePeerDisplayName("mac-mini.local", "mac-mini.tailnet.ts.net.") == "mac-mini.local");
    CHECK(resolvePeerDisplayName("Lewis's Studio", "mac-studio.tailnet.ts.net.", "Mac-Studio") == "Lewis's Studio");

    // Duplicate collision numeric suffix (-1 / -2)
    CHECK(resolvePeerDisplayName("Lewis's MacBook Pro", "lewiss-macbook-pro-1.tailnet.ts.net.") == "Lewis's MacBook Pro");
    CHECK(resolvePeerDisplayName("Lewis's MacBook Pro", "lewiss-macbook-pro-2.tailnet.ts.net.") == "Lewis's MacBook Pro");

    // Explicitly renamed Tailscale machine
    CHECK(resolvePeerDisplayName("DESKTOP-9F8A7B", "work-pc.tailnet.ts.net.") == "work-pc");
    CHECK(resolvePeerDisplayName("Lewis's MacBook Pro", "studio-mac.tailnet.ts.net.") == "studio-mac");
    CHECK(resolvePeerDisplayName("server", "server-prod.tailnet.ts.net.") == "server-prod");
    CHECK(resolvePeerDisplayName("server-1", "server-2.tailnet.ts.net.") == "server-2");

    // Non-ASCII and unusable hostnames
    CHECK(resolvePeerDisplayName("\xE6\xB5\x8B\xE8\xAF\x95\xE7\x94\xB5\xE8\x84\x91", "my-mac.tailnet.ts.net.") == "my-mac");
    CHECK(resolvePeerDisplayName("Lewis\xE7\x9A\x84MacBook", "lewismacbook.tailnet.ts.net.") == "Lewis\xE7\x9A\x84MacBook");
    CHECK(resolvePeerDisplayName("Lewis\xE7\x9A\x84MacBook", "office-mac.tailnet.ts.net.") == "office-mac");
    CHECK(resolvePeerDisplayName("", "work-mac.tailnet.ts.net.") == "work-mac");
    CHECK(resolvePeerDisplayName("   ", "work-mac.tailnet.ts.net.") == "work-mac");
    CHECK(resolvePeerDisplayName("bad\nname", "badname.tailnet.ts.net.") == "badname");
    CHECK(resolvePeerDisplayName("MyPC", "") == "MyPC");
}

int main() {
    testCurrentAndStaleOwnMappings();
    testConflictsAndPublicFunnel();
    testTailscaleCliFromServiceBinaryPath();
    testConfigureServeBoundary();
    testPeerDisplayName();
    std::printf("test_tailnet_serve: %d checks passed\n", g_checks);
    return 0;
}
