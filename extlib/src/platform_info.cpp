#include "platform_info.hpp"
#include "ra_ipc.h"

#include <rc_client.h>

#include <cstdio>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef LONG(WINAPI* RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/utsname.h>
#else
#include <fstream>
#include <sys/utsname.h>
#endif

namespace ra::platform {

std::string get_os_descriptor() {
#if defined(_WIN32)
    RTL_OSVERSIONINFOW rovi{};
    rovi.dwOSVersionInfoSize = sizeof(rovi);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto rtl_get_version = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(ntdll, "RtlGetVersion"));
        if (rtl_get_version && rtl_get_version(&rovi) == 0) {
            if (rovi.dwMajorVersion >= 10) {
                if (rovi.dwBuildNumber >= 22000) {
                    return "Windows 11";
                }
                return "Windows 10";
            }
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Windows %lu.%lu",
                          static_cast<unsigned long>(rovi.dwMajorVersion),
                          static_cast<unsigned long>(rovi.dwMinorVersion));
            return buf;
        }
    }
    return "Windows";
#elif defined(__APPLE__)
    char ver[64] = {};
    size_t size = sizeof(ver) - 1;
    if (sysctlbyname("kern.osproductversion", ver, &size, nullptr, 0) == 0 && ver[0] != '\0') {
        return std::string("macOS ") + ver;
    }
    struct utsname u {};
    if (uname(&u) == 0 && u.release[0] != '\0') {
        return std::string("macOS ") + u.release;
    }
    return "macOS";
#else
    // Try /etc/os-release PRETTY_NAME or NAME
    std::ifstream os_release("/etc/os-release");
    std::string line;
    std::string distro_name;
    while (std::getline(os_release, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            distro_name = line.substr(12);
            break;
        }
    }
    if (!distro_name.empty()) {
        if (distro_name.size() >= 2 && distro_name.front() == '"' && distro_name.back() == '"') {
            distro_name = distro_name.substr(1, distro_name.size() - 2);
        }
        // Keep concise for User-Agent
        if (distro_name.size() > 40) {
            distro_name.resize(40);
        }
        return std::string("Linux; ") + distro_name;
    }
    struct utsname u {};
    if (uname(&u) == 0 && u.release[0] != '\0') {
        return std::string("Linux ") + u.release;
    }
    return "Linux";
#endif
}

std::string build_user_agent(rc_client_t* client) {
    char rc_clause[64] = {};
    if (client) {
        rc_client_get_user_agent_clause(client, rc_clause, sizeof(rc_clause));
    }
    std::string ua = std::string("BanjoRecompRA/") + RA_MOD_VERSION_STR + " (" + get_os_descriptor() + ")";
    if (rc_clause[0] != '\0') {
        ua += " ";
        ua += rc_clause;
    }
    return ua;
}

} // namespace ra::platform
