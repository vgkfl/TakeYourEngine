#include "FileIconPreferences.hpp"
#import <Foundation/Foundation.h>
#include <ImageIO/ImageIO.h>
#include <CoreGraphics/CoreGraphics.h>
#include <cstdio>
#include <algorithm>
#include <span>
#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>

namespace tye::editor {
namespace {
NSString* String(std::string_view text) {
    return [[[NSString alloc] initWithBytes:text.data() length:text.size()
        encoding:NSUTF8StringEncoding] autorelease];
}
bool Read(const std::filesystem::path& path, std::string& bytes, bool& exists,
          std::string& error) {
    std::error_code code;
    exists = std::filesystem::exists(path, code);
    if (code) { error = "Cannot inspect icon settings: " + code.message(); return false; }
    bytes.clear();
    if (!exists) return true;
    const auto size = std::filesystem::file_size(path, code);
    if (code || size > 65536) { error = "Icon settings must be a readable JSON file under 64 KB."; return false; }
    auto* data = [NSData dataWithContentsOfFile:String(path.string())];
    if (!data) { error = "Cannot read icon settings."; return false; }
    bytes.assign(static_cast<const char*>(data.bytes), data.length); return true;
}
}

bool FileIconPreferences::Load(const std::filesystem::path& path, std::string& error) {
    @autoreleasepool {
        _path = path;
        std::string bytes; bool exists = false;
        if (!Read(path, bytes, exists, error)) return false;
        _observed = bytes; _observedExists = exists;
        if (!exists) { _rules = DefaultFileIconRules(); error.clear(); return true; }
        auto bounded = CheckJsonInputLimits(bytes, path.string(), {65536, 8, 4096, 1024, 128});
        if (!bounded) { error = "Icon settings exceed the supported JSON limits."; return false; }
        auto* data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        id document = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
        if (![document isKindOfClass:[NSDictionary class]] ||
            ![document[@"version"] isKindOfClass:[NSNumber class]] ||
            CFGetTypeID((CFTypeRef)document[@"version"]) == CFBooleanGetTypeID() ||
            [document[@"version"] doubleValue] != 1 ||
            ![document[@"rules"] isKindOfClass:[NSArray class]] ||
            [document[@"rules"] count] > 64) {
            error = "Invalid file-icons.json. Existing icons remain active."; return false;
        }
        std::vector<FileIconRule> rules;
        for (id item in document[@"rules"]) {
            if (![item isKindOfClass:[NSDictionary class]] ||
                ![item[@"suffixes"] isKindOfClass:[NSString class]] ||
                ![item[@"icon"] isKindOfClass:[NSString class]] ||
                ![item[@"image"] isKindOfClass:[NSString class]]) {
                error = "Every icon rule needs suffixes, icon and image strings."; return false;
            }
            ProjectIconKind kind = ProjectIconKind::Count;
            const std::string name([item[@"icon"] UTF8String]);
            for (std::size_t i = 0; i < ProjectIconCount; ++i)
                if (FileIconName(static_cast<ProjectIconKind>(i)) == name)
                    kind = static_cast<ProjectIconKind>(i);
            rules.push_back({[item[@"suffixes"] UTF8String], kind, [item[@"image"] UTF8String]});
        }
        if (!NormalizeFileIconRules(rules, error)) return false;
        _rules = std::move(rules); error.clear(); return true;
    }
}

bool FileIconPreferences::Save(std::vector<FileIconRule> rules, std::string& error) {
    @autoreleasepool {
        if (_path.empty()) { error = "Icon settings path is unavailable."; return false; }
        if (!NormalizeFileIconRules(rules, error)) return false;
        std::string bytes; bool exists = false;
        if (!Read(_path, bytes, exists, error)) return false;
        if (exists != _observedExists || bytes != _observed) {
            error = "Settings changed on disk. Reload before saving."; return false;
        }
        auto* array = [NSMutableArray array];
        for (const auto& rule : rules)
            [array addObject:@{@"suffixes":String(rule.Suffixes),
                @"icon":String(FileIconName(rule.Icon)), @"image":String(rule.Image)}];
        auto* data = [NSJSONSerialization dataWithJSONObject:@{@"version":@1, @"rules":array}
            options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:nil];
        std::error_code code;
        std::filesystem::create_directories(_path.parent_path(), code);
        if (!data || code || ![data writeToFile:String(_path.string()) options:NSDataWritingAtomic error:nil]) {
            error = "Cannot save icon settings. Active icons were kept."; return false;
        }
        _observed.assign(static_cast<const char*>(data.bytes), data.length);
        _observedExists = true; _rules = std::move(rules); error.clear(); return true;
    }
}

bool FileIconPreferences::ImportImage(const std::filesystem::path& source,
                                     std::string& image, std::string& error) const {
    @autoreleasepool {
        std::error_code code;
        const auto size = std::filesystem::file_size(source, code);
        if (code || !size || size > 8*1024*1024) {
            error = "Choose an image smaller than 8 MB."; return false;
        }
        auto* data = [NSData dataWithContentsOfFile:String(source.string())];
        auto* input = data ? CGImageSourceCreateWithData((CFDataRef)data, nullptr) : nullptr;
        auto* thumbnail = input ? CGImageSourceCreateThumbnailAtIndex(input, 0,
            (CFDictionaryRef)@{(NSString*)kCGImageSourceCreateThumbnailFromImageAlways:@YES,
                (NSString*)kCGImageSourceThumbnailMaxPixelSize:@128,
                (NSString*)kCGImageSourceCreateThumbnailWithTransform:@YES}) : nullptr;
        if (input) CFRelease(input);
        if (!thumbnail) { error = "Image could not be decoded."; return false; }
        auto* space = CGColorSpaceCreateDeviceRGB();
        auto* bitmap = CGBitmapContextCreate(nullptr, 128, 128, 8, 512, space,
            static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) |
                static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big));
        if (space) CGColorSpaceRelease(space);
        auto* output = [NSMutableData data];
        bool written = false;
        if (bitmap) {
            const auto width = CGImageGetWidth(thumbnail), height = CGImageGetHeight(thumbnail);
            const double scale = 128.0 / std::max(width, height);
            CGContextSetInterpolationQuality(bitmap, kCGInterpolationHigh);
            CGContextClearRect(bitmap, CGRectMake(0, 0, 128, 128));
            CGContextDrawImage(bitmap, CGRectMake((128-width*scale)/2, (128-height*scale)/2,
                width*scale, height*scale), thumbnail);
            auto* result = CGBitmapContextCreateImage(bitmap);
            auto* destination = CGImageDestinationCreateWithData((CFMutableDataRef)output,
                CFSTR("public.png"), 1, nullptr);
            if (destination && result) {
                CGImageDestinationAddImage(destination, result, nullptr);
                written = CGImageDestinationFinalize(destination);
            }
            if (destination) CFRelease(destination);
            if (result) CGImageRelease(result);
            CGContextRelease(bitmap);
        }
        CGImageRelease(thumbnail);
        if (!written) { error = "Could not prepare a transparent icon canvas."; return false; }
        std::uint64_t hash = 14695981039346656037ull;
        for (const unsigned char c : std::span<const unsigned char>(
                static_cast<const unsigned char*>(output.bytes), static_cast<std::size_t>(output.length)))
            hash = (hash ^ c) * 1099511628211ull;
        char name[64]; std::snprintf(name, sizeof(name), "icons/%016llx.png",
            static_cast<unsigned long long>(hash));
        const auto target = _path.parent_path() / name;
        std::filesystem::create_directories(target.parent_path(), code);
        if (code || ![output writeToFile:String(target.string()) options:NSDataWritingAtomic error:nil]) {
            error = "Could not copy the icon into this project's settings."; return false;
        }
        image = name; error.clear(); return true;
    }
}
} // namespace tye::editor
