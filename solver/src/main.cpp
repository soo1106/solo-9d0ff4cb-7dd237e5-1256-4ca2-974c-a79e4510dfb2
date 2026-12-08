// heat_solver CLI
//
// Usage:
//   heat_solver [config.json] [result.json]
//     - no config argument or "-" : read JSON config from stdin
//     - config.json               : read config from file
//     - optional result.json      : write result JSON to file (else stdout)
//   heat_solver --selftest       : run built-in numerical checks
//
// The process emits a single JSON envelope on stdout for normal runs:
//   {"ok": true, "tiers": [...], ...} or {"ok": false, "error": "..."}.
// Domain validation failures still print the envelope and exit with code 1.
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "heat.hpp"

namespace {

std::string readAllStdin() {
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    return ss.str();
}

std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open config file: " + path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void writeOutput(const std::string& text, const std::string& out_path) {
    if (out_path.empty() || out_path == "-") {
        std::cout << text;
        return;
    }
    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot open output file: " + out_path);
    f << text;
}

std::string errorEnvelope(const std::string& msg) {
    // Hand-rolled envelope; the message is always a short UTF-8/ASCII string.
    std::string escaped;
    escaped.reserve(msg.size() + 16);
    for (unsigned char c : msg) {
        if (c == '"' || c == '\\') { escaped.push_back('\\'); escaped.push_back(static_cast<char>(c)); }
        else if (c == '\n') escaped += "\\n";
        else if (c == '\r') escaped += "\\r";
        else if (c == '\t') escaped += "\\t";
        else escaped.push_back(static_cast<char>(c));
    }
    return "{\"ok\":false,\"error\":\"" + escaped + "\"}\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::string arg1 = argc > 1 ? argv[1] : "";
        if (arg1 == "--selftest" || arg1 == "-t") {
            return heat::runBuiltinSelfTest();
        }

        std::string config_text;
        if (arg1.empty() || arg1 == "-") {
            config_text = readAllStdin();
        } else {
            config_text = readFile(arg1);
        }
        std::string out_path = argc > 2 ? argv[2] : "";

        std::string parse_err;
        heat::SolveConfig cfg = heat::configFromJson(config_text, parse_err);
        if (!parse_err.empty()) {
            writeOutput(errorEnvelope(parse_err), out_path);
            return 1;
        }

        heat::SolveResult result = heat::solve(cfg);
        std::string json = heat::resultToJson(result, true);
        writeOutput(json, out_path);
        return result.ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::string env = errorEnvelope(std::string("solver 异常: ") + e.what());
        try {
            std::string out_path = argc > 2 ? argv[2] : "";
            writeOutput(env, out_path);
        } catch (...) {
            std::cout << env;
        }
        return 2;
    }
}
