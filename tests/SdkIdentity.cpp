#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <pixie_capi.h>
#include <pixie/runtime/World.hpp>

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::string JsonString(const std::string& value) {
    std::string result = "\"";
    for (const unsigned char character : value) {
        if (character == '\\' || character == '"') result += '\\';
        if (character < 32) throw std::runtime_error("Unexpected path control character");
        result += static_cast<char>(character);
    }
    return result + '"';
}

std::string RuntimePath() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&pixie_sdk_identity), &module)) {
        throw std::runtime_error("Cannot locate the actual native provider");
    }
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) throw std::runtime_error("Cannot read provider path");
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
                                       static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::runtime_error("Cannot encode provider path");
    std::string result(size, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
                            static_cast<int>(length), result.data(), size, nullptr, nullptr)) {
        throw std::runtime_error("Cannot encode provider path");
    }
    return result;
}
}

int main() {
    try {
        const int capacity = pixie_sdk_identity(nullptr, 0);
        if (capacity <= 0 || capacity > 65535) throw std::runtime_error("Invalid native identity size");
        std::vector<char> identity(capacity + 1);
        if (pixie_sdk_identity(identity.data(), static_cast<int>(identity.size())) != capacity) {
            throw std::runtime_error("Cannot read native identity");
        }
        pixie::World world(42);
        const auto entity = world.Create("baseline-consumer");
        if (!entity.IsAlive()) throw std::runtime_error("Created entity is not alive");
        world.Destroy(entity);
        if (entity.IsAlive()) throw std::runtime_error("Destroyed entity remains alive");
        std::cout << "{\"headerSdkId\":" << JsonString(PIXIE_SDK_ID)
                  << ",\"headerBuildId\":" << JsonString(PIXIE_SDK_BUILD_ID)
                  << ",\"apiVersion\":" << pixie_api_version()
                  << ",\"entityLifecycle\":\"passed\",\"runtimePath\":" << JsonString(RuntimePath())
                  << ",\"sdk\":" << identity.data() << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
