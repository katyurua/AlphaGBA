#pragma once

#include <archive_entry.h>
#include <cctype>
#include <cerrno>
#include <jni.h>
#include <sys/stat.h>

#include <string>

namespace {

bool isSupportedRomExt(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext == ".gba" || ext == ".gbc" || ext == ".gb";
}

bool mkdirRecursive(const std::string& dirPath) {
    if (dirPath.empty()) return false;
    std::string current;
    current.reserve(dirPath.size());
    for (size_t i = 0; i < dirPath.size(); ++i) {
        const char ch = dirPath[i];
        current.push_back(ch);
        if (ch == '/' && current.size() > 1) {
            if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
                return false;
            }
        }
    }
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

std::string sanitizeRelativePath(const std::string& raw) {
    std::string out;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t slash = raw.find_first_of("/\\", start);
        if (slash == std::string::npos) slash = raw.size();
        const std::string seg = raw.substr(start, slash - start);
        if (!seg.empty() && seg != "." && seg != "..") {
            if (!out.empty()) out.push_back('/');
            out += seg;
        }
        start = slash + 1;
    }
    return out;
}

std::string decodeEntryPath(JNIEnv* env, jclass cls, jmethodID decodeMethod, struct archive_entry* entry) {
    const char* utf8 = archive_entry_pathname_utf8(entry);
    if (utf8 && utf8[0] != '\0') {
        std::string s(utf8);
        // 若 libarchive 未含 U+FFFD 替换符，直接信任 UTF-8
        if (s.find("\xEF\xBF\xBD") == std::string::npos) {
            return s;
        }
    }
    const char* raw = archive_entry_pathname(entry);
    if (!raw || raw[0] == '\0') return "";
    const jsize len = static_cast<jsize>(std::strlen(raw));
    jbyteArray arr = env->NewByteArray(len);
    env->SetByteArrayRegion(arr, 0, len, reinterpret_cast<const jbyte*>(raw));
    auto decodedJ = static_cast<jstring>(env->CallStaticObjectMethod(cls, decodeMethod, arr));
    env->DeleteLocalRef(arr);
    if (!decodedJ) return std::string(raw);
    const char* decodedC = env->GetStringUTFChars(decodedJ, nullptr);
    std::string out(decodedC ? decodedC : raw);
    env->ReleaseStringUTFChars(decodedJ, decodedC);
    env->DeleteLocalRef(decodedJ);
    return out;
}

} // namespace
