#pragma once

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#ifdef USE_SPIRV_TOOLS_LIB
#include "spirv-tools/libspirv.hpp"
#endif

namespace BWSL::ToolCommon {

struct CommandResult {
    bool launched = false;
    int exitCode = -1;
    std::string output;
};

inline CommandResult RunCommandWithStatus(const std::string& cmd) {
    CommandResult commandResult;
    FILE* pipe = nullptr;
#if defined(_WIN32)
    pipe = _popen(cmd.c_str(), "r");
#else
    pipe = popen(cmd.c_str(), "r");
#endif
    if (!pipe) return commandResult;

    commandResult.launched = true;

    char buffer[512];
    while (fgets(buffer, sizeof(buffer), pipe)) {
        commandResult.output += buffer;
    }

#if defined(_WIN32)
    commandResult.exitCode = _pclose(pipe);
#else
    int status = pclose(pipe);
    if (status == -1) {
        commandResult.exitCode = -1;
    } else if (WIFEXITED(status)) {
        commandResult.exitCode = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        commandResult.exitCode = 128 + WTERMSIG(status);
    } else {
        commandResult.exitCode = status;
    }
#endif
    return commandResult;
}

inline std::string ShellQuote(const std::filesystem::path& path) {
    std::string text = path.string();
#if defined(_WIN32)
    std::string out = "\"";
    for (char ch : text) {
        if (ch == '"') out += "\\\"";
        else out += ch;
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char ch : text) {
        if (ch == '\'') out += "'\\''";
        else out += ch;
    }
    out += "'";
    return out;
#endif
}

// External tools need a path. Create the file exclusively, even across
// processes using the same temporary directory and clock tick.
class TemporarySpirv {
    std::filesystem::path path_;
public:
    TemporarySpirv() = default;
    TemporarySpirv(const TemporarySpirv&) = delete;
    TemporarySpirv& operator=(const TemporarySpirv&) = delete;

    ~TemporarySpirv() {
        if (path_.empty()) return;
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    const std::filesystem::path& Path() const { return path_; }

    bool Write(const std::vector<uint32_t>& words) {
        if (!path_.empty()) return false;
        std::error_code ec;
        auto dir = std::filesystem::temp_directory_path(ec);
        if (ec || dir.empty()) dir = ".";
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            auto path = dir / ("bwslc_temp_" + std::to_string(now) + "_" +
                               std::to_string(attempt) + ".spv");
#ifdef _WIN32
            FILE* file = _wfopen(path.c_str(), L"wbx");
#else
            FILE* file = std::fopen(path.c_str(), "wbx");
#endif
            if (!file) {
                if (errno == EEXIST) continue;
                return false;
            }
            path_ = std::move(path);
            const bool ok = words.empty() ||
                std::fwrite(words.data(), sizeof(uint32_t), words.size(), file) == words.size();
            return std::fclose(file) == 0 && ok;
        }
        return false;
    }
};

#ifdef USE_SPIRV_TOOLS_LIB
inline std::string FormatSpirvToolsMessageLevel(spv_message_level_t level) {
    switch (level) {
        case SPV_MSG_FATAL:
        case SPV_MSG_INTERNAL_ERROR:
        case SPV_MSG_ERROR:
            return "error";
        case SPV_MSG_WARNING:
            return "warning";
        case SPV_MSG_INFO:
            return "info";
        case SPV_MSG_DEBUG:
            return "debug";
    }
    return "message";
}

inline std::string FormatSpirvToolsMessage(spv_message_level_t level,
                                    const spv_position_t& position,
                                    const char* message) {
    std::ostringstream out;
    out << FormatSpirvToolsMessageLevel(level) << ": " << position.index << ": ";
    out << (message ? message : "");
    return out.str();
}

inline std::string ValidateSpirvInMemory(const std::vector<uint32_t>& spirv) {
    spvtools::SpirvTools tools(SPV_ENV_UNIVERSAL_1_6);
    std::string diagnostics;
    tools.SetMessageConsumer([&diagnostics](spv_message_level_t level,
                                            const char*,
                                            const spv_position_t& position,
                                            const char* message) {
        if (!diagnostics.empty()) {
            diagnostics += "\n";
        }
        diagnostics += FormatSpirvToolsMessage(level, position, message);
    });

    if (tools.Validate(spirv.data(), spirv.size())) {
        return {};
    }
    return diagnostics.empty() ? "SPIR-V validation failed" : diagnostics;
}
#endif

} // namespace BWSL::ToolCommon
