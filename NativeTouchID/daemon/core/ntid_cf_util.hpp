//
// ntid_cf_util.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NTID_CF_UTIL_HPP
#define NTID_CF_UTIL_HPP

#include <CoreFoundation/CoreFoundation.h>
#include <initializer_list>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

template <typename T> class CFRef {
public:
    CFRef() = default;
    explicit CFRef(T ptr) : ptr_(ptr) {}
    ~CFRef() { reset(); }

    CFRef(const CFRef &) = delete;
    CFRef &operator=(const CFRef &) = delete;

    CFRef(CFRef &&other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    CFRef &operator=(CFRef &&other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void reset(T ptr = nullptr) {
        if (ptr_)
            CFRelease(ptr_);
        ptr_ = ptr;
    }

    T get() const { return ptr_; }
    T release() {
        T out = ptr_;
        ptr_ = nullptr;
        return out;
    }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T ptr_ {nullptr};
};

inline CFRef<CFStringRef> cfString(const char *str) {
    return CFRef<CFStringRef>(CFStringCreateWithCString(kCFAllocatorDefault, str ? str : "", kCFStringEncodingUTF8));
}

inline CFRef<CFStringRef> cfString(const std::string &str) { return cfString(str.c_str()); }

inline CFRef<CFDataRef> cfData(const void *bytes, size_t len) {
    return CFRef<CFDataRef>(
        CFDataCreate(kCFAllocatorDefault, static_cast<const UInt8 *>(bytes), static_cast<CFIndex>(len)));
}

inline CFRef<CFDataRef> cfData(const std::vector<uint8_t> &vec) {
    return cfData(vec.empty() ? nullptr : vec.data(), vec.size());
}

inline CFRef<CFNumberRef> cfInt32(int32_t value) {
    return CFRef<CFNumberRef>(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value));
}

inline CFRef<CFNumberRef> cfInt64(int64_t value) {
    return CFRef<CFNumberRef>(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value));
}

inline CFRef<CFMutableDictionaryRef> cfMutableDict(CFIndex capacity = 0) {
    return CFRef<CFMutableDictionaryRef>(CFDictionaryCreateMutable(
        kCFAllocatorDefault, capacity, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
}

inline CFRef<CFMutableArrayRef> cfMutableArray(CFIndex capacity = 0) {
    return CFRef<CFMutableArrayRef>(CFArrayCreateMutable(kCFAllocatorDefault, capacity, &kCFTypeArrayCallBacks));
}

inline bool cfDictSetInt32(CFMutableDictionaryRef dict, CFStringRef key, int32_t value) {
    CFRef<CFNumberRef> num = cfInt32(value);
    if (!dict || !key || !num)
        return false;
    CFDictionarySetValue(dict, key, num.get());
    return true;
}

inline CFRef<CFArrayRef> cfArray(std::initializer_list<CFTypeRef> items) {
    std::vector<const void *> vals;
    vals.reserve(items.size());
    for (CFTypeRef item : items) {
        if (!item)
            return {};
        vals.push_back(item);
    }
    return CFRef<CFArrayRef>(CFArrayCreate(kCFAllocatorDefault,
                                           vals.empty() ? nullptr : vals.data(),
                                           static_cast<CFIndex>(vals.size()),
                                           &kCFTypeArrayCallBacks));
}

inline bool cfGetBool(CFTypeRef obj, bool &out) {
    if (!obj)
        return false;
    if (CFGetTypeID(obj) == CFBooleanGetTypeID()) {
        out = CFBooleanGetValue(static_cast<CFBooleanRef>(obj));
        return true;
    }
    if (CFGetTypeID(obj) == CFNumberGetTypeID()) {
        int64_t val = 0;
        if (CFNumberGetValue(static_cast<CFNumberRef>(obj), kCFNumberSInt64Type, &val)) {
            out = (val != 0);
            return true;
        }
    }
    return false;
}

inline bool cfGetInt64(CFTypeRef obj, int64_t &out) {
    if (!obj || CFGetTypeID(obj) != CFNumberGetTypeID())
        return false;
    return CFNumberGetValue(static_cast<CFNumberRef>(obj), kCFNumberSInt64Type, &out);
}

inline bool cfGetString(CFTypeRef obj, std::string &out) {
    if (!obj || CFGetTypeID(obj) != CFStringGetTypeID())
        return false;
    auto str = static_cast<CFStringRef>(obj);
    if (const char *direct = CFStringGetCStringPtr(str, kCFStringEncodingUTF8)) {
        out = direct;
        return true;
    }
    CFIndex maxLen = CFStringGetMaximumSizeForEncoding(CFStringGetLength(str), kCFStringEncodingUTF8) + 1;
    if (maxLen <= 1) {
        out.clear();
        return true;
    }
    std::string buf(static_cast<size_t>(maxLen), '\0');
    if (!CFStringGetCString(str, &buf[0], maxLen, kCFStringEncodingUTF8))
        return false;
    buf.resize(strlen(buf.c_str()));
    out = std::move(buf);
    return true;
}

inline bool cfEncodeBinaryPlist(CFPropertyListRef plist, std::vector<uint8_t> &out) {
    if (!plist)
        return false;
    CFRef<CFDataRef> data(
        CFPropertyListCreateData(kCFAllocatorDefault, plist, kCFPropertyListBinaryFormat_v1_0, 0, nullptr));
    if (!data)
        return false;
    const UInt8 *ptr = CFDataGetBytePtr(data.get());
    const CFIndex len = CFDataGetLength(data.get());
    if (len < 0)
        return false;
    out.assign(ptr, ptr + len);
    return true;
}

inline CFRef<CFPropertyListRef> cfDecodePlist(const uint8_t *bytes, size_t len) {
    if (!bytes || len == 0)
        return {};
    CFRef<CFDataRef> data(
        CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes, static_cast<CFIndex>(len), kCFAllocatorNull));
    if (!data)
        return {};
    return CFRef<CFPropertyListRef>(
        CFPropertyListCreateWithData(kCFAllocatorDefault, data.get(), kCFPropertyListImmutable, nullptr, nullptr));
}

#endif
