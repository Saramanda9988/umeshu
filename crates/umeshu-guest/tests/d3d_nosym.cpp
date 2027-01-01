// Test host calls without Wine's layout query in separate launch environments.
#include "d3d_test.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

namespace {

template <typename Fn>
void runChild(const char* name, Fn&& fn) {
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        fn();
        _exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "FAIL: %s (status=%d)\n", name, status);
        std::exit(1);
    }
}

Ping makePing() {
    Ping p{};
    p.hdr.abi_version = test_version;
    p.hdr.opcode = OP(PING_INFO);
    p.hdr.struct_size = sizeof(p);
    return p;
}

} // namespace

int main() {
    runChild("nosym_window_fails_closed", []() {
        setenv(TEST_BACKEND, "mock", 1);
        setenv("UMESHU_GUEST32_MODE", "window", 1);
        unsetenv("UMESHU_SHARED_DATA_MODE");
        auto p = makePing();
        wine_ntstatus_t nt = __wine_unix_call_wow64_funcs[0](&p);
        assert(nt == umeshu::guest::kNtStatusProcedureNotFound);
        assert(p.hdr.hresult == E_FAIL);
    });

    runChild("nosym_relocated_fails_closed", []() {
        setenv(TEST_BACKEND, "mock", 1);
        unsetenv("UMESHU_GUEST32_MODE");
        setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1);
        auto p = makePing();
        wine_ntstatus_t nt = __wine_unix_call_funcs[0](&p);
        assert(nt == umeshu::guest::kNtStatusProcedureNotFound);
        assert(p.hdr.hresult == E_FAIL);
    });

    runChild("nosym_unset_legacy_fallback_succeeds", []() {
        setenv(TEST_BACKEND, "mock", 1);
        unsetenv("UMESHU_GUEST32_MODE");
        unsetenv("UMESHU_SHARED_DATA_MODE");
        auto p1 = makePing();
        assert(__wine_unix_call_wow64_funcs[0](&p1) == WINE_STATUS_SUCCESS);
        assert(p1.hdr.hresult == S_OK);
        auto p2 = makePing();
        assert(__wine_unix_call_funcs[0](&p2) == WINE_STATUS_SUCCESS);
        assert(p2.hdr.hresult == S_OK);
    });

    runChild("nosym_identity_fixed_legacy_fallback_succeeds", []() {
        setenv(TEST_BACKEND, "mock", 1);
        setenv("UMESHU_GUEST32_MODE", "identity", 1);
        setenv("UMESHU_SHARED_DATA_MODE", "fixed", 1);
        auto p = makePing();
        assert(__wine_unix_call_wow64_funcs[0](&p) == WINE_STATUS_SUCCESS);
        assert(p.hdr.hresult == S_OK);
    });

    std::printf("test_guest_bridge_nosym: OK\n");
    return 0;
}
