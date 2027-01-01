#include <hermes/hermes.h>
#include <jsi/jsi.h>

#ifdef PUREHERMES_PROXY_TEST_JNI
#include <jni.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace jsi = facebook::jsi;

namespace {

std::string read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Could not open " + path);
    return {std::istreambuf_iterator<char>{file}, {}};
}

std::string verify(const std::string& fixture) {
    try {
        const std::string bytes = read_file(fixture);
        if (bytes.size() < 12) throw std::runtime_error("Incomplete HBC header");
        const auto separator = fixture.find_last_of('/');
        const auto directory = separator == std::string::npos ? std::string{} :
            fixture.substr(0, separator + 1);
        const auto script = [&](const char* name) {
            return std::make_shared<jsi::StringBuffer>(read_file(directory + name));
        };
        auto runtime = facebook::hermes::makeHermesRuntime();
        const auto bytecode = std::make_shared<jsi::StringBuffer>(bytes);
        runtime->evaluateJavaScript(bytecode, fixture);
        auto installer = runtime->evaluateJavaScript(script("proxy_hooks.js"), "proxy_hooks.js");
        runtime->global().setProperty(*runtime, "hookMethod", std::move(installer));
        const auto result = runtime->evaluateJavaScript(script("proxy_test.js"), "proxy_test.js")
                                .asString(*runtime).utf8(*runtime);
        if (!std::equal(bytes.begin(), bytes.end(),
                        reinterpret_cast<const char*>(bytecode->data()))) {
            throw std::runtime_error("HBC buffer changed");
        }
        return "PASS HBC " + std::to_string(static_cast<unsigned char>(bytes[8])) +
            " public Proxy: " + result + ", page_size=" + std::to_string(sysconf(_SC_PAGESIZE));
    } catch (const std::exception& error) {
        return std::string("FAIL ") + error.what();
    }
}

}  // namespace

#ifdef PUREHERMES_PROXY_TEST_JNI
extern "C" JNIEXPORT jstring JNICALL Java_org_purehermes_test_MainActivity_run(
    JNIEnv* env, jclass, jstring path) {
    const char* file = env->GetStringUTFChars(path, nullptr);
    if (!file) return nullptr;
    const auto result = verify(file);
    env->ReleaseStringUTFChars(path, file);
    return env->NewStringUTF(result.c_str());
}
#else
int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: %s fixture.hbc\n", argv[0]);
        return 2;
    }
    const auto result = verify(argv[1]);
    std::puts(result.c_str());
    return result.rfind("PASS ", 0) == 0 ? 0 : 1;
}
#endif
