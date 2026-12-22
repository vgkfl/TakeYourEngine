#include "EditorProjectPreview.hpp"

#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>

#include <cerrno>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace tye::editor {
namespace {

std::filesystem::path ProjectRoot(const char* layoutPath) {
    if (!layoutPath) return {};
    const std::filesystem::path layout(layoutPath);
    std::error_code error;
    if (!layout.is_absolute() || layout.parent_path().filename() != "User" ||
        layout.parent_path().parent_path().filename() != ".tye" ||
        !std::filesystem::is_regular_file(
            layout.parent_path().parent_path() / "project.json", error) || error)
        return {};
    return layout.parent_path().parent_path().parent_path();
}

bool UnsafePath(const std::filesystem::path& path) {
    std::error_code error;
    const bool symlink = std::filesystem::is_symlink(path, error);
    return symlink || (error && error != std::errc::no_such_file_or_directory);
}

} // namespace

bool ProjectPreviewEnabled(const char* layoutPath) noexcept {
    @autoreleasepool {
        try {
            const auto root = ProjectRoot(layoutPath);
            if (root.empty()) return false;
            const auto settings = root / ".tye/Settings/Preview.json";
            std::error_code error;
            if (!std::filesystem::exists(settings, error)) return !error;
            if (UnsafePath(settings) || std::filesystem::file_size(settings) > 4096)
                return false;
            NSData* data = [NSData dataWithContentsOfFile:
                [NSString stringWithUTF8String:settings.c_str()]];
            id object = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
            if (![object isKindOfClass:[NSDictionary class]]) return false;
            id enabled = object[@"saveOnClose"];
            return !enabled || ([enabled isKindOfClass:[NSNumber class]] && [enabled boolValue]);
        } catch (...) { return false; }
    }
}

bool SaveProjectPreview(const char* layoutPath, const std::uint8_t* pixels,
                        std::uint32_t width, std::uint32_t height,
                        std::uint32_t rowBytes) noexcept {
    if (!pixels || !width || !height || width > 1024 || height > 1024 ||
        rowBytes < width * 4u || rowBytes > 1024u * 4u ||
        !ProjectPreviewEnabled(layoutPath)) return false;
    @autoreleasepool {
        try {
            namespace fs = std::filesystem;
            const auto directory = ProjectRoot(layoutPath) / ".tye";
            const auto target = directory / "last-preview.png";
            if (UnsafePath(directory) || UnsafePath(target)) return false;
            std::error_code error;
            fs::create_directories(directory, error);
            if (error) return false;

            CGColorSpaceRef colors = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGDataProviderRef provider = CGDataProviderCreateWithData(nullptr, pixels,
                static_cast<std::size_t>(rowBytes) * height, nullptr);
            CGImageRef image = colors && provider ? CGImageCreate(width, height, 8, 32,
                rowBytes, colors, static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big) |
                    static_cast<CGBitmapInfo>(kCGImageAlphaLast),
                provider, nullptr, false, kCGRenderingIntentDefault) : nullptr;
            NSMutableData* encoded = [NSMutableData data];
            CGImageDestinationRef destination = image
                ? CGImageDestinationCreateWithData((__bridge CFMutableDataRef)encoded,
                    CFSTR("public.png"), 1, nullptr) : nullptr;
            bool ready = false;
            if (destination) {
                CGImageDestinationAddImage(destination, image, nullptr);
                ready = CGImageDestinationFinalize(destination);
                CFRelease(destination);
            }
            if (image) CGImageRelease(image);
            if (provider) CGDataProviderRelease(provider);
            if (colors) CGColorSpaceRelease(colors);
            if (!ready || !encoded.length) return false;

            const auto pattern = (directory / "last-preview.XXXXXX").string();
            std::vector<char> temporary(pattern.begin(), pattern.end());
            temporary.push_back('\0');
            const int descriptor = mkstemp(temporary.data());
            if (descriptor < 0) return false;
            std::size_t written = 0;
            while (written < encoded.length) {
                const auto count = write(descriptor,
                    static_cast<const std::uint8_t*>(encoded.bytes) + written,
                    encoded.length - written);
                if (count < 0 && errno == EINTR) continue;
                if (count <= 0) break;
                written += static_cast<std::size_t>(count);
            }
            const bool closed = close(descriptor) == 0;
            if (written == encoded.length && closed && !UnsafePath(target))
                fs::rename(temporary.data(), target, error);
            else error = std::make_error_code(std::errc::io_error);
            const bool published = !error;
            fs::remove(temporary.data(), error);
            return published;
        } catch (...) { return false; }
    }
}

} // namespace tye::editor
